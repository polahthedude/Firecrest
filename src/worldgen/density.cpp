// Density-function evaluation: the point path (memoised, lazy) and the volume path (corner grids + column passes).
//
// All float arithmetic is written exactly as the game's samplers do it (no fused multiply-add, Java Math.min/max,
// lerp = a + t * (b - a), ...); this file must be compiled with -ffp-contract=off.
//
// Volume path, in the spirit of the game's DensityVolume sampling (spec section 6):
//   1. every `interpolated` node evaluates its input at the cell corners of the volume (five-by-forty-nine-by-five
//      corners for a chunk), with the point evaluator: lazy, and memoised per (x, z) for everything that does not
//      depend on y (climate noises, splines ...).
//   2. the volume is then processed one (x, z) column at a time: each `interpolated` node fills its column (z-lerp,
//      x-lerp, then y by repeated addition of a step), and the nodes above them combine columns elementwise. A column
//      is 384 floats, so all the temporaries stay in the L1 cache.

#include "falcon/worldgen/java_math.hpp"
#include "falcon/util/thread_local.hpp"
#include "density_internal.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>

namespace falcon::worldgen {

using namespace detail;

// ---------------------------------------------------------------------------------------------------------------
// Splines (util.CubicSpline.Multipoint.sample). `coord(node)` returns a coordinate function's value.
namespace {

template <class CoordFn>
float splineSample(const GraphData& g, int multiIndex, CoordFn& coord) {
    const SplineMulti& m = g.multis[static_cast<std::size_t>(multiIndex)];
    const SplinePoint* pts = &g.points[static_cast<std::size_t>(m.firstPoint)];
    const int n = m.count;
    const float x = coord(m.coordNode);
    // CubicSpline.Multipoint.sample: beyond the ends first, then the first location above x (a data pack's need not be in order).
    const int last = n - 1;
    const auto value = [&](const SplinePoint& p) { return p.sub >= 0 ? splineSample(g, p.sub, coord) : p.constant; };
    int i = -1;
    if (x > pts[0].location) {
        if (x >= pts[last].location) {
            i = last;
        } else {
            for (i = 0; i + 1 < last && !(x < pts[i + 1].location); ++i) {}
        }
    }
    if (i < 0) {
        const float y = value(pts[0]);
        const float d = pts[0].derivative;
        return d == 0.0f ? y : y + d * (x - pts[0].location);
    }
    if (i == last) {
        const float y = value(pts[last]);
        const float d = pts[last].derivative;
        return d == 0.0f ? y : y + d * (x - pts[last].location);
    }
    const float x0 = pts[i].location;
    const float x1 = pts[i + 1].location;
    const float t = (x - x0) / (x1 - x0);
    const float y0 = value(pts[i]);
    const float y1 = value(pts[i + 1]);
    const float d0 = pts[i].derivative;
    const float d1 = pts[i + 1].derivative;
    const float a = d0 * (x1 - x0) - (y1 - y0);
    const float b = (-d1) * (x1 - x0) + (y1 - y0);
    return lerpf(t, y0, y1) + (t * (1.0f - t)) * lerpf(t, a, b);
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Point evaluation
DensityEvaluator::DensityEvaluator(const DensityGraph& graph)
    : g_(&graph.data()), graphId_(graph.data().id), val_(graph.data().nodes.size(), 0.0f), stamp_(graph.data().nodes.size(), 0u) {}

void DensityEvaluator::bumpAll() {
    if (++stampAll_ == 0) {
        std::fill(stamp_.begin(), stamp_.end(), 0u);
        stampAll_ = 1;
    }
}
void DensityEvaluator::bumpXZ() {
    if (++stampXZ_ == 0) {
        std::fill(stamp_.begin(), stamp_.end(), 0u);
        stampXZ_ = 1;
    }
}

void DensityEvaluator::setPosition(int x, int y, int z) {
    x_ = x;
    y_ = y;
    z_ = z;
    if (!keyValid_ || x != keyX_ || z != keyZ_) {
        bumpXZ();
        keyX_ = x;
        keyZ_ = z;
        keyValid_ = true;
    }
    bumpAll();
}

float DensityEvaluator::value(const DensityFunction& f) { return eval(f.node_); }

float DensityEvaluator::value(const DensityFunction& f, int x, int y, int z) {
    setPosition(x, y, z);
    return eval(f.node_);
}

float DensityEvaluator::eval(int id) {
    const Node& n = g_->nodes[static_cast<std::size_t>(id)];
    if (n.op == Op::Constant) return n.f0;
    if (!n.memo) return compute(n);
    const bool yDep = (n.axes & kAxisY) != 0;
    const auto idx = static_cast<std::size_t>(id);
    if (stamp_[idx] == (yDep ? stampAll_ : stampXZ_)) return val_[idx];
    const float v = compute(n);
    stamp_[idx] = yDep ? stampAll_ : stampXZ_;  // re-read: nested re-positioning (find_top_surface, interpolated) bumps the stamps
    val_[idx] = v;
    return v;
}

float DensityEvaluator::evalAt(int id, int x, int y, int z) {
    const int sx = x_, sy = y_, sz = z_;
    setPosition(x, y, z);
    const float v = eval(id);
    setPosition(sx, sy, sz);
    return v;
}

float DensityEvaluator::compute(const Node& n) {
    switch (n.op) {
        case Op::Constant: return n.f0;
        case Op::Add: return eval(n.a) + eval(n.b);
        case Op::Sub: return eval(n.a) - eval(n.b);
        case Op::Mul: {
            const float l = eval(n.a);
            if (l == 0.0f) return 0.0f;  // MulSampler: left == 0 -> 0 without evaluating the right side
            return l * eval(n.b);
        }
        case Op::Div: {
            const float l = eval(n.a);
            if (l == 0.0f) return 0.0f;
            return l / eval(n.b);
        }
        case Op::Min: return jmin(eval(n.a), eval(n.b));
        case Op::Max: return jmax(eval(n.a), eval(n.b));
        case Op::AddC: return eval(n.a) + n.f0;
        case Op::SubCL: return n.f0 - eval(n.a);
        case Op::MulC: return eval(n.a) * n.f0;
        case Op::DivCL: return n.f0 / eval(n.a);
        case Op::MinC: return jmin(eval(n.a), n.f0);
        case Op::MaxC: return jmax(eval(n.a), n.f0);
        case Op::Abs: return std::fabs(eval(n.a));
        case Op::Square: {
            const float x = eval(n.a);
            return x * x;
        }
        case Op::Cube: {
            const float x = eval(n.a);
            return x * x * x;
        }
        case Op::HalfNegative: {
            const float x = eval(n.a);
            return x > 0.0f ? x : x * 0.5f;
        }
        case Op::QuarterNegative: {
            const float x = eval(n.a);
            return x > 0.0f ? x : x * 0.25f;
        }
        case Op::Squeeze: {
            const float c = clampf(eval(n.a), -1.0f, 1.0f);
            return c / 2.0f - (c * c * c) / 24.0f;
        }
        case Op::Negate: return -eval(n.a);
        case Op::Sqrt: case Op::Log: case Op::Sign: return unaryValue(n.op, eval(n.a));
        case Op::Pow: {
            const float base = eval(n.a);
            return powValue(base, eval(n.b));
        }
        case Op::Round: {
            const float x = eval(n.a);
            return roundValue(n.i0, x, eval(n.b));
        }
        case Op::Warp: {
            const auto moved = [](int at, float by) { return static_cast<int>(static_cast<std::uint32_t>(at) + static_cast<std::uint32_t>(javaD2I(static_cast<double>(by)))); };
            const int x = moved(x_, eval(n.a)), y = moved(y_, eval(n.b)), z = moved(z_, eval(n.c));
            return evalAt(n.i0, x, y, z);
        }
        case Op::Clamp: return clampf(eval(n.a), n.f0, n.f1);
        case Op::Lerp: {
            const float alpha = eval(n.a);
            if (alpha == 0.0f) return eval(n.b);
            if (alpha == 1.0f) return eval(n.c);
            const float first = eval(n.b);
            const float second = eval(n.c);
            return lerpf(alpha, first, second);
        }
        case Op::RangeChoice: {
            const float v = eval(n.a);
            return (v >= n.f0 && v < n.f1) ? eval(n.b) : eval(n.c);
        }
        case Op::IntervalSelect: {
            const float v = eval(n.a);
            for (int i = 0; i < n.i1; ++i) {
                if (v < g_->thresholds[static_cast<std::size_t>(n.i0 + i)]) return eval(g_->extra[static_cast<std::size_t>(n.i2 + i)]);
            }
            return eval(g_->extra[static_cast<std::size_t>(n.i2 + n.i1)]);
        }
        case Op::Gradient: {
            return gradientAt(n, n.i0 == 0 ? x_ : n.i0 == 1 ? y_ : z_);
        }
        case Op::Noise: {
            const NormalNoise& nz = *g_->noises[static_cast<std::size_t>(n.i0)];
            if (n.i1 == 0) {
                if ((n.axes & kAxisY) == 0) return nz.get(static_cast<double>(x_) * n.d0, static_cast<double>(y_) * n.d1, static_cast<double>(z_) * n.d0);
                if (noiseColumns_.empty()) noiseColumns_.resize(g_->nodes.size());
                NoiseColumn& c = noiseColumns_[static_cast<std::size_t>(&n - g_->nodes.data())];
                if (c.layers.empty() || c.x != x_ || c.z != z_) {
                    c.layers.resize(nz.layerCount());
                    nz.column(static_cast<double>(x_) * n.d0, static_cast<double>(z_) * n.d0, c.layers.data());
                    c.x = x_, c.z = z_;
                }
                if ((y_ & 7) == 0) {
                    const std::size_t count = c.layers.size(), slot = static_cast<std::uint32_t>(y_ >> 3) % NoiseColumn::kHeights;
                    if (c.heightY.empty()) {
                        c.heights.resize(NoiseColumn::kHeights * count);
                        c.heightY.assign(NoiseColumn::kHeights, 1);  // (1: no y that comes here)
                    }
                    PerlinNoise::Height* const h = &c.heights[slot * count];
                    if (c.heightY[slot] != y_) nz.heights(static_cast<double>(y_) * n.d1, h), c.heightY[slot] = y_;
                    return nz.get(c.layers.data(), h);
                }
                return nz.get(c.layers.data(), static_cast<double>(y_) * n.d1);
            }
            const double sx = static_cast<double>(eval(n.a));
            const double sz = static_cast<double>(eval(n.c));
            const double a = static_cast<double>(x_) * n.d0 + sx;
            double b = static_cast<double>(y_) * n.d1;
            if (n.i1 == 2) b = b + static_cast<double>(eval(n.b));
            const double c = static_cast<double>(z_) * n.d0 + sz;
            return nz.get(a, b, c);
        }
        case Op::ShiftA: {
            const NormalNoise& nz = *g_->noises[static_cast<std::size_t>(n.i0)];
            return nz.get(static_cast<double>(x_) * 0.25, static_cast<double>(y_) * 0.0, static_cast<double>(z_) * 0.25) * 4.0f;
        }
        case Op::ShiftB: {
            const NormalNoise& nz = *g_->noises[static_cast<std::size_t>(n.i0)];
            return nz.get(static_cast<double>(z_) * 0.25, static_cast<double>(x_) * 0.25, 0.0) * 4.0f;
        }
        case Op::Shift: {
            const NormalNoise& nz = *g_->noises[static_cast<std::size_t>(n.i0)];
            return nz.get(static_cast<double>(x_) * 0.25, static_cast<double>(y_) * 0.25, static_cast<double>(z_) * 0.25) * 4.0f;
        }
        case Op::BlendedNoise:
            if (blendedMemos_.empty()) blendedMemos_.resize(g_->blended.size());
            return g_->blended[static_cast<std::size_t>(n.i0)]->sample(x_, y_, z_, blendedMemos_[static_cast<std::size_t>(n.i0)]);
        case Op::DistanceToPoint: {
            // DistanceMetric.compute(float, float, float) on the integer differences from the point
            const float dx = static_cast<float>(x_ - static_cast<int>(n.d0)), dy = static_cast<float>(y_ - static_cast<int>(n.d1)), dz = static_cast<float>(z_ - static_cast<int>(n.f0));
            if (n.i0 == 1) return std::fabs(dx) + std::fabs(dy) + std::fabs(dz);
            if (n.i0 == 2) return std::max(std::max(std::fabs(dx), std::fabs(dy)), std::fabs(dz));
            const float lengthSquared = dx * dx + dy * dy + dz * dz;
            if (n.i0 == 3) return lengthSquared;
            return static_cast<float>(std::sqrt(static_cast<double>(lengthSquared)));  // Mth.length: Mth.sqrt(lengthSquared)
        }
        case Op::Slice: {
            const int sx = x_, sy = y_, sz = z_;
            setPosition(n.i0 == 0 ? n.i1 : sx, n.i0 == 1 ? n.i1 : sy, n.i0 == 2 ? n.i1 : sz);
            const float v = eval(n.a);
            setPosition(sx, sy, sz);
            return v;
        }
        case Op::EndOuterIslands: {
            // EndIslandDensityFunction.getHeightValue without the main island (the distance function has it now): the best of the small islands round this spot.
            const SimplexNoise& noise = *g_->simplex[static_cast<std::size_t>(n.i0)];
            const int x = x_ / 8, z = z_ / 8;  // (Java's division: towards zero)
            const int i = x / 2, j = z / 2, k = x % 2, l = z % 2;
            float f = -100.0f;
            for (int m = -12; m <= 12; ++m) {
                for (int q = -12; q <= 12; ++q) {
                    const long long o = static_cast<long long>(i) + m, p = static_cast<long long>(j) + q;
                    if (o * o + p * p > 4096LL && static_cast<float>(noise.getValue(static_cast<double>(o), static_cast<double>(p))) < -0.9f) {
                        const float g = std::fmod(std::fabs(static_cast<float>(o)) * 3439.0f + std::fabs(static_cast<float>(p)) * 147.0f, 13.0f) + 9.0f;
                        const float h = static_cast<float>(k - m * 2), r2 = static_cast<float>(l - q * 2);
                        float r = 100.0f - std::sqrt(h * h + r2 * r2) * g;
                        r = std::clamp(r, -100.0f, 80.0f);
                        f = std::max(f, r);
                    }
                }
            }
            return static_cast<float>((static_cast<double>(f) - 8.0) / 128.0);
        }
        case Op::Spline: {
            auto coord = [this](int node) { return eval(node); };
            return splineSample(*g_, n.i0, coord);
        }
        case Op::FindTopSurface: {
            // YSampler(sampler, 0): independent of y; the input is sampled at y = 0 (bound) and at y = start, start - cell ...
            const int sx = x_, sy = y_, sz = z_;
            const int lower = n.i0;
            const int cell = n.i1;
            setPosition(sx, 0, sz);
            const float up = eval(n.b);
            const int start = static_cast<std::int32_t>(static_cast<std::uint32_t>(javaFloorF(up / static_cast<float>(cell))) * static_cast<std::uint32_t>(cell));
            float result = static_cast<float>(lower);
            if (start > lower) {
                for (int yy = start; yy >= lower; yy -= cell) {
                    setPosition(sx, yy, sz);
                    if (eval(n.a) > 0.0f) {
                        result = static_cast<float>(yy);
                        break;
                    }
                }
            }
            setPosition(sx, sy, sz);
            return result;
        }
        case Op::Interpolated: {
            const int cxz = n.i0, cy = n.i1;
            const int fx = floorMod(x_, cxz), fy = floorMod(y_, cy), fz = floorMod(z_, cxz);
            if (fx == 0 && fy == 0 && fz == 0) return eval(n.a);
            const int sx = x_, sy = y_, sz = z_;
            const int x0 = sx - fx, y0 = sy - fy, z0 = sz - fz;
            float c[8];  // index dx + 2 dy + 4 dz
            if (corners_.empty()) {
                corners_.resize(g_->nodes.size() * 2);
                cornerNext_.assign(g_->nodes.size(), 0);
            }
            const auto self = static_cast<std::size_t>(&n - g_->nodes.data());
            CornerSet* sets = &corners_[self * 2];
            const CornerSet* known = nullptr;
            for (int k = 0; k < 2; ++k) {
                if (sets[k].valid && sets[k].x0 == x0 && sets[k].y0 == y0 && sets[k].z0 == z0) known = &sets[k];
            }
            if (known != nullptr) {
                for (int k = 0; k < 8; ++k) c[k] = known->c[k];
            } else {
                for (int dz = 0; dz < 2; ++dz) {
                    for (int dx = 0; dx < 2; ++dx) {
                        for (int dy = 0; dy < 2; ++dy) {  // (the two heights of one column one after the other: what does not depend on y is worked out once for both)
                            setPosition(x0 + dx * cxz, y0 + dy * cy, z0 + dz * cxz);
                            c[dx + 2 * dy + 4 * dz] = eval(n.a);
                        }
                    }
                }
                setPosition(sx, sy, sz);
                CornerSet& slot = sets[cornerNext_[self]];
                cornerNext_[self] = static_cast<std::uint8_t>(cornerNext_[self] ^ 1u);
                slot.x0 = x0, slot.y0 = y0, slot.z0 = z0, slot.valid = true;
                for (int k = 0; k < 8; ++k) slot.c[k] = c[k];
            }
            const float tx = static_cast<float>(fx) / static_cast<float>(cxz);
            const float ty = static_cast<float>(fy) / static_cast<float>(cy);
            const float tz = static_cast<float>(fz) / static_cast<float>(cxz);
            // PolymorphicUpscaler.upscaleValue: x, then z, then y
            const float low = weigh(tz, weigh(tx, c[0], c[1]), weigh(tx, c[4], c[5]));
            const float high = weigh(tz, weigh(tx, c[2], c[3]), weigh(tx, c[6], c[7]));
            return weigh(ty, low, high);
        }
    }
    return 0.0f;
}

// ---------------------------------------------------------------------------------------------------------------
namespace {

// One evaluator per (thread, graph), so DensityFunction::compute never allocates after its first call on a thread.
DensityEvaluator& threadEvaluator(const DensityGraph& graph) {
    FALCON_THREAD_LOCAL(cache, std::vector<std::unique_ptr<DensityEvaluator>>);
    for (const auto& e : cache) {
        if (e->graphId() == graph.id()) return *e;
    }
    if (cache.size() >= 4) cache.erase(cache.begin());
    cache.push_back(std::make_unique<DensityEvaluator>(graph));
    return *cache.back();
}

struct InterpState {
    enum class Mode { Interpolate, Passthrough, Fallback };
    Mode mode = Mode::Passthrough;
    int cxz = 1, cy = 1;
    int cMinX = 0, cMinY = 0, cMinZ = 0;  // corner grid origin in cells
    int nX = 0, nY = 0, nZ = 0;           // number of cells
    int sizeX = 0, sizeY = 0, sizeZ = 0;  // number of corners
    float invXz = 1.0f, invY = 1.0f;
    std::vector<float> corners;           // index y + sizeY * (x + sizeX * z)
};

struct VolumeScratch {
    std::vector<float> arena;
    std::vector<float> sum;                   // runWide: a noise as far as its layers have been added up
    std::vector<PerlinNoise::Column> layers;  // one noise's, of the column being made
    std::vector<std::vector<PerlinNoise::Height>> heights;  // runWide: by slot, a noise's layers one after the other, for the heights `heightsOf` says
    std::array<std::uint64_t, 5> heightsOf{};
    std::vector<std::uint64_t> open;          // runWide: the blocks of the column whose value is still wanted, a bit each
    std::vector<char> changed;                // runWide: by slot, whether it is to be combined again
    std::vector<char> known;                  // runWide: by slot, what is known of the node's column
    std::vector<InterpState> interps;
};

VolumeScratch& volumeScratch() {
    FALCON_THREAD_LOCAL(s, VolumeScratch);
    return s;
}

// The corner grid of an `interpolated` node over volume v (spec 6.2).
void prepareInterp(DensityEvaluator& ev, const Node& n, const DensityVolume& v, InterpState& st) {
    const int cxz = n.i0, cy = n.i1;
    const bool alignedX = (v.stepX == cxz || v.sizeX == 1) && floorMod(v.minX, cxz) == 0;
    const bool alignedY = (v.stepY == cy || v.sizeY == 1) && floorMod(v.minY, cy) == 0;
    const bool alignedZ = (v.stepZ == cxz || v.sizeZ == 1) && floorMod(v.minZ, cxz) == 0;
    if (alignedX && alignedY && alignedZ) {  // a corner volume itself: the input is sampled as it is
        st.mode = InterpState::Mode::Passthrough;
        return;
    }
    if (v.stepX != 1 || v.stepY != 1 || v.stepZ != 1) {  // not specified by the game's data: fall back to the point path
        st.mode = InterpState::Mode::Fallback;
        return;
    }
    st.mode = InterpState::Mode::Interpolate;
    st.cxz = cxz;
    st.cy = cy;
    st.invXz = n.f0;
    st.invY = n.f1;
    st.cMinX = floorDiv(v.minX, cxz);
    st.cMinY = floorDiv(v.minY, cy);
    st.cMinZ = floorDiv(v.minZ, cxz);
    const int cMaxX = floorDiv(v.maxX(), cxz), cMaxY = floorDiv(v.maxY(), cy), cMaxZ = floorDiv(v.maxZ(), cxz);
    st.nX = cMaxX - st.cMinX + 1;
    st.nY = cMaxY - st.cMinY + 1;
    st.nZ = cMaxZ - st.cMinZ + 1;
    st.sizeX = floorMod(v.maxX(), cxz) == 0 ? st.nX : st.nX + 1;
    st.sizeY = floorMod(v.maxY(), cy) == 0 ? st.nY : st.nY + 1;
    st.sizeZ = floorMod(v.maxZ(), cxz) == 0 ? st.nZ : st.nZ + 1;
    const std::size_t total = static_cast<std::size_t>(st.sizeX) * static_cast<std::size_t>(st.sizeY) * static_cast<std::size_t>(st.sizeZ);
    if (st.corners.size() < total) st.corners.resize(total);
    // Columns outermost: everything that does not depend on y is computed once per corner column.
    float* to = st.corners.data();
    for (int kz = 0; kz < st.sizeZ; ++kz) {
        for (int kx = 0; kx < st.sizeX; ++kx) {
            for (int ky = 0; ky < st.sizeY; ++ky) {
                ev.setPosition((st.cMinX + kx) * cxz, (st.cMinY + ky) * cy, (st.cMinZ + kz) * cxz);
                *to++ = EvaluatorAccess::eval(ev, n.a);
            }
        }
    }
}

// The interpolated values of one (bx, bz) column (26.4's PolymorphicUpscaler: by weights in x, then in z, then up the column by a slope).
void interpColumn(const InterpState& st, const DensityVolume& v, int bx, int bz, float* out) {
    const int cx = floorDiv(bx, st.cxz) - st.cMinX;
    const int cz = floorDiv(bz, st.cxz) - st.cMinZ;
    const float tx = static_cast<float>(floorMod(bx, st.cxz)) * st.invXz;
    const float tz = static_cast<float>(floorMod(bz, st.cxz)) * st.invXz;
    const int cx1 = std::min(cx + 1, st.sizeX - 1);
    const int cz1 = std::min(cz + 1, st.sizeZ - 1);
    const std::size_t sY = static_cast<std::size_t>(st.sizeY);
    const float* c00 = &st.corners[sY * (static_cast<std::size_t>(cx) + static_cast<std::size_t>(st.sizeX) * static_cast<std::size_t>(cz))];
    const float* c10 = &st.corners[sY * (static_cast<std::size_t>(cx1) + static_cast<std::size_t>(st.sizeX) * static_cast<std::size_t>(cz))];
    const float* c01 = &st.corners[sY * (static_cast<std::size_t>(cx) + static_cast<std::size_t>(st.sizeX) * static_cast<std::size_t>(cz1))];
    const float* c11 = &st.corners[sY * (static_cast<std::size_t>(cx1) + static_cast<std::size_t>(st.sizeX) * static_cast<std::size_t>(cz1))];
    for (int cyi = 0; cyi < st.nY; ++cyi) {
        const int cy1 = std::min(cyi + 1, st.sizeY - 1);
        const float p000 = c00[cyi], p100 = c10[cyi], p001 = c01[cyi], p101 = c11[cyi];
        const float p010 = c00[cy1], p110 = c10[cy1], p011 = c01[cy1], p111 = c11[cy1];
        const int y0 = (st.cMinY + cyi) * st.cy - v.minY;
        const int startY = std::max(0, -y0);
        const int endY = std::min(st.cy, v.sizeY - y0) - 1;
        const float a0 = weigh(tx, p000, p100), a1 = weigh(tx, p001, p101);  // the bottom plane at z's two sides, then the top one
        const float b0 = weigh(tx, p010, p110), b1 = weigh(tx, p011, p111);
        if (st.cy == 1) {  // (the game takes z by a slope where the height is not interpolated)
            const float slope = (a1 - a0) * st.invXz;
            out[y0 + startY] = a0 + slope * static_cast<float>(floorMod(bz, st.cxz));
            continue;
        }
        const float low = weigh(tz, a0, a1), high = weigh(tz, b0, b1);
        const float step = (high - low) * st.invY;
        float* o = out + (y0 + startY);
        float at = static_cast<float>(startY);  // (counted along, exact for whole numbers: the Wii has no quick way from an int to a float)
        for (int yy = startY; yy <= endY; ++yy, at += 1.0f) *o++ = low + step * at;
    }
}

struct Opnd {
    const float* p;
    int s;
    [[nodiscard]] float operator[](int i) const { return p[i * s]; }
};

template <class F>
inline void map1(float* o, Opnd a, int n, F f) {
    if (a.s == 1) {
        for (int i = 0; i < n; ++i) o[i] = f(a.p[i]);
        return;
    }
    for (int i = 0; i < n; ++i) o[i] = f(a[i]);
}
template <class F>
inline void map2(float* o, Opnd a, Opnd b, int n, F f) {
    if (a.s == 1 && b.s == 1) {
        for (int i = 0; i < n; ++i) o[i] = f(a.p[i], b.p[i]);
        return;
    }
    for (int i = 0; i < n; ++i) o[i] = f(a[i], b[i]);
}
template <class F>
inline void map3(float* o, Opnd a, Opnd b, Opnd c, int n, F f) {
    for (int i = 0; i < n; ++i) o[i] = f(a[i], b[i], c[i]);
}

// A node's column from its children's; false for one that is not made that way. (`operand` gives a child's column.)
template <class Operands>
bool combine(const GraphData& g, const Node& n, const Operands& operand, float* o, int sy) {
    switch (n.op) {
        case Op::Add: map2(o, operand(n.a), operand(n.b), sy, [](float a, float b) { return a + b; }); break;
        case Op::Sub: map2(o, operand(n.a), operand(n.b), sy, [](float a, float b) { return a - b; }); break;
        case Op::Mul: map2(o, operand(n.a), operand(n.b), sy, [](float a, float b) { return a * b; }); break;
        case Op::Div: map2(o, operand(n.a), operand(n.b), sy, [](float a, float b) { return a / b; }); break;
        case Op::Min: map2(o, operand(n.a), operand(n.b), sy, [](float a, float b) { return jmin(a, b); }); break;
        case Op::Max: map2(o, operand(n.a), operand(n.b), sy, [](float a, float b) { return jmax(a, b); }); break;
        case Op::AddC: { const float c = n.f0; map1(o, operand(n.a), sy, [c](float a) { return a + c; }); break; }
        case Op::SubCL: { const float c = n.f0; map1(o, operand(n.a), sy, [c](float a) { return c - a; }); break; }
        case Op::MulC: { const float c = n.f0; map1(o, operand(n.a), sy, [c](float a) { return a * c; }); break; }
        case Op::DivCL: { const float c = n.f0; map1(o, operand(n.a), sy, [c](float a) { return c / a; }); break; }
        case Op::MinC: { const float c = n.f0; map1(o, operand(n.a), sy, [c](float a) { return jmin(a, c); }); break; }
        case Op::MaxC: { const float c = n.f0; map1(o, operand(n.a), sy, [c](float a) { return jmax(a, c); }); break; }
        case Op::Abs: map1(o, operand(n.a), sy, [](float x) { return std::fabs(x); }); break;
        case Op::Square: map1(o, operand(n.a), sy, [](float x) { return x * x; }); break;
        case Op::Cube: map1(o, operand(n.a), sy, [](float x) { return x * x * x; }); break;
        case Op::HalfNegative: map1(o, operand(n.a), sy, [](float x) { return x > 0.0f ? x : x * 0.5f; }); break;
        case Op::QuarterNegative: map1(o, operand(n.a), sy, [](float x) { return x > 0.0f ? x : x * 0.25f; }); break;
        case Op::Squeeze:
            map1(o, operand(n.a), sy, [](float x) {
                const float c = clampf(x, -1.0f, 1.0f);
                return c / 2.0f - (c * c * c) / 24.0f;
            });
            break;
        case Op::Negate: map1(o, operand(n.a), sy, [](float x) { return -x; }); break;
        case Op::Sqrt: case Op::Log: case Op::Sign: map1(o, operand(n.a), sy, [&n](float x) { return unaryValue(n.op, x); }); break;
        case Op::Pow: map2(o, operand(n.a), operand(n.b), sy, powValue); break;
        case Op::Round: map2(o, operand(n.a), operand(n.b), sy, [&n](float x, float multiple) { return roundValue(n.i0, x, multiple); }); break;
        case Op::Clamp: { const float lo = n.f0, hi = n.f1; map1(o, operand(n.a), sy, [lo, hi](float x) { return clampf(x, lo, hi); }); break; }
        case Op::Lerp:
            map3(o, operand(n.a), operand(n.b), operand(n.c), sy, [](float alpha, float first, float second) {
                if (alpha == 0.0f) return first;
                if (alpha == 1.0f) return second;
                return lerpf(alpha, first, second);
            });
            break;
        case Op::RangeChoice: {
            const float lo = n.f0, hi = n.f1;
            map3(o, operand(n.a), operand(n.b), operand(n.c), sy, [lo, hi](float x, float in, float outside) { return (x >= lo && x < hi) ? in : outside; });
            break;
        }
        case Op::IntervalSelect: {
            const Opnd in = operand(n.a);
            for (int j = 0; j < sy; ++j) {
                const float x = in[j];
                int pick = n.i1;
                for (int t = 0; t < n.i1; ++t) {
                    if (x < g.thresholds[static_cast<std::size_t>(n.i0 + t)]) {
                        pick = t;
                        break;
                    }
                }
                o[j] = operand(g.extra[static_cast<std::size_t>(n.i2 + pick)])[j];
            }
            break;
        }
        case Op::Spline: {
            for (int j = 0; j < sy; ++j) {
                auto coord = [&](int node) { return operand(node)[j]; };
                o[j] = splineSample(g, n.i0, coord);
            }
            break;
        }
        default: return false;
    }
    return true;
}

void runVolume(const GraphData& g, const RootPlan& plan, DensityEvaluator& ev, const DensityVolume& v, float* out) {
    const Node& rootNode = g.nodes[static_cast<std::size_t>(plan.root)];
    if (rootNode.op == Op::Constant) {
        std::fill(out, out + v.size(), rootNode.f0);
        return;
    }
    VolumeScratch& sc = volumeScratch();
    const std::size_t need = static_cast<std::size_t>(plan.slotCount) * static_cast<std::size_t>(v.sizeY);
    if (sc.arena.size() < need) sc.arena.resize(need);
    if (sc.interps.size() < plan.interps.size()) sc.interps.resize(plan.interps.size());
    for (std::size_t q = 0; q < plan.interps.size(); ++q) prepareInterp(ev, g.nodes[static_cast<std::size_t>(plan.interps[q])], v, sc.interps[q]);
    float* const arena = sc.arena.data();
    const int sy = v.sizeY;

    for (int k = 0; k < v.sizeZ; ++k) {
        const int bz = v.blockZ(k);
        for (int i = 0; i < v.sizeX; ++i) {
            const int bx = v.blockX(i);
            float* const colOut = out + v.index(i, 0, k);
            const auto slot = [&](int id) { return id == plan.root ? colOut : arena + static_cast<std::size_t>(plan.slotOf[static_cast<std::size_t>(id)]) * static_cast<std::size_t>(sy); };
            const auto operand = [&](int id) -> Opnd {
                const Node& c = g.nodes[static_cast<std::size_t>(id)];
                if (c.op == Op::Constant) return {&c.f0, 0};
                return {slot(id), 1};
            };
            // A subtree without interpolation, evaluated at each block of the column.
            const auto leaf = [&](int id, float* o) {
                const Node& nd = g.nodes[static_cast<std::size_t>(id)];
                // Only y in it (an ore vein's band, a y gradient): the same column everywhere, and its slot keeps the first one's
                if (nd.axes == kAxisY && o != colOut && (i != 0 || k != 0)) return;
                if ((nd.axes & kAxisY) == 0) {
                    ev.setPosition(bx, v.minY, bz);
                    const float val = EvaluatorAccess::eval(ev, id);
                    std::fill(o, o + sy, val);
                } else {
                    for (int j = 0; j < sy; ++j) {
                        ev.setPosition(bx, v.blockY(j), bz);
                        o[j] = EvaluatorAccess::eval(ev, id);
                    }
                }
            };

            for (const std::int32_t id : plan.region) {
                const Node& n = g.nodes[static_cast<std::size_t>(id)];
                float* const o = slot(id);
                if (n.op == Op::Interpolated) {
                    std::size_t q = 0;
                    while (plan.interps[q] != id) ++q;
                    const InterpState& st = sc.interps[q];
                    if (st.mode == InterpState::Mode::Interpolate) interpColumn(st, v, bx, bz, o);
                    else if (st.mode == InterpState::Mode::Passthrough) leaf(n.a, o);
                    else leaf(id, o);
                    continue;
                }
                if (!isElementwise(n)) {
                    leaf(id, o);
                    continue;
                }
                if (!combine(g, n, operand, o, sy)) leaf(id, o);
            }
        }
    }
}

// A function that asks for several noises at every block (data packs have them; the game's own ask at the corners of cells): noise by noise for a whole column.
// A layer's table stays in a small cache that way, and blocks in one cell of it share what they look up there. After each noise the blocks for which only the
// sign is wanted (DensityWant) and is settled, whatever the noises still to come say, are done with. Each value given is runVolume's to the bit.
void runWide(const GraphData& g, const RootPlan& plan, DensityEvaluator& ev, const DensityVolume& v, const DensityWant& want, float* out) {
    enum Known : char { Exact, Between, Anything };  // its values; the least and the most each can be; only what it can come to anywhere (GraphData::ranges)
    VolumeScratch& sc = volumeScratch();
    const int sy = v.sizeY;
    const std::size_t height = static_cast<std::size_t>(sy), slots = static_cast<std::size_t>(plan.slotCount);
    if (sc.arena.size() < slots * height * 2) sc.arena.resize(slots * height * 2);
    if (sc.interps.size() < plan.interps.size()) sc.interps.resize(plan.interps.size());
    for (std::size_t q = 0; q < plan.interps.size(); ++q) prepareInterp(ev, g.nodes[static_cast<std::size_t>(plan.interps[q])], v, sc.interps[q]);
    sc.known.resize(slots);
    sc.open.resize((height + 63) / 64);
    // (the heights in the noises' cells are the same in every column, and in every chunk)
    if (const std::array<std::uint64_t, 5> now{g.id, static_cast<std::uint64_t>(plan.root), static_cast<std::uint64_t>(static_cast<std::int64_t>(v.minY)), static_cast<std::uint64_t>(v.stepY), height}; sc.heightsOf != now) {
        sc.heights.clear();
        sc.heightsOf = now;
    }
    if (sc.heights.size() < slots) sc.heights.resize(slots);
    int from = 0, count = sy;  // the part of the column somebody still asks about
    const auto node = [&](int id) -> const Node& { return g.nodes[static_cast<std::size_t>(id)]; };
    const auto slotOf = [&](int id) { return static_cast<std::size_t>(plan.slotOf[static_cast<std::size_t>(id)]); };
    const auto low = [&](int id) { return sc.arena.data() + slotOf(id) * 2 * height; };  // (an exact column too)
    const auto high = [&](int id) { return low(id) + height; };
    const auto known = [&](int id) { return node(id).op == Op::Constant ? static_cast<char>(Exact) : sc.known[slotOf(id)]; };
    const auto end = [&](int id, bool upper) -> Opnd {
        if (node(id).op == Op::Constant) return {&node(id).f0, 0};
        const Range& range = g.ranges[static_cast<std::size_t>(id)];
        if (known(id) == Anything) return {upper ? &range.hi : &range.lo, 0};
        return {(upper && known(id) == Between ? high(id) : low(id)) + from, 1};
    };
    const auto lows = [&](int id) { return end(id, false); };
    const auto highs = [&](int id) { return end(id, true); };
    const auto combined = [&](int id) { return isElementwise(node(id)) || splitsWide(node(id)); };
    const auto costly = [&](int id) { return !combined(id) && node(id).op != Op::Interpolated && g.costs[static_cast<std::size_t>(id)] > 0; };
    const auto forOpen = [&](auto&& f) {
        for (int j = from; j < from + count; ++j)
            if ((sc.open[static_cast<std::size_t>(j >> 6)] >> (j & 63) & 1u) != 0) f(j);
    };

    // From what is known of its children.
    const auto refresh = [&](int id) {
        const Node& n = node(id);
        char least = Exact;
        forEachChild(g, n, [&](int c) { least = std::max(least, known(c)); });
        char& is = sc.known[slotOf(id)];
        if (least == Exact) {
            combine(g, n, lows, low(id) + from, count);
            is = Exact;
            return;
        }
        const auto both = [&](const auto& down, const auto& up) { combine(g, n, down, low(id) + from, count), combine(g, n, up, high(id) + from, count); };
        is = Between;
        switch (n.op) {
            case Op::Add: case Op::Min: case Op::Max: case Op::AddC: case Op::MinC: case Op::MaxC: case Op::Clamp: case Op::HalfNegative: case Op::QuarterNegative:
                both(lows, highs);
                break;
            case Op::Squeeze: {
                both(lows, highs);
                float *const lo = low(id) + from, *const hi = high(id) + from;
                for (int j = 0; j < count; ++j) lo[j] -= 1.0e-6f, hi[j] += 1.0e-6f;  // (its two terms' rounding could turn two results round)
                break;
            }
            case Op::MulC:
                if (n.f0 >= 0.0f) both(lows, highs);
                else both(highs, lows);
                break;
            case Op::SubCL: case Op::Negate: both(highs, lows); break;
            case Op::Mul: {
                const Opnd al = lows(n.a), ah = highs(n.a), bl = lows(n.b), bh = highs(n.b);
                float *const lo = low(id) + from, *const hi = high(id) + from;
                for (int j = 0; j < count; ++j) {
                    const float p = al[j] * bl[j], q = al[j] * bh[j], r = ah[j] * bl[j], t = ah[j] * bh[j];
                    lo[j] = jmin(jmin(p, q), jmin(r, t)), hi[j] = jmax(jmax(p, q), jmax(r, t));
                }
                break;
            }
            default: is = Anything; break;
        }
    };

    // `between`: called now and then with the noise as far as its first layers and the bounds of the rest go; false: nobody asks any more.
    const auto noiseColumn = [&](int id, int bx, int bz, auto&& between) {
        const Node& n = node(id);
        const NormalNoise& nz = *g.noises[static_cast<std::size_t>(n.i0)];
        const std::size_t layers = nz.layerCount();
        sc.layers.resize(layers);
        std::vector<PerlinNoise::Height>& heights = sc.heights[slotOf(id)];
        if (heights.empty()) {
            heights.resize(layers * height);
            for (std::size_t l = 0; l < layers; ++l)
                for (int j = 0; j < sy; ++j) heights[l * height + static_cast<std::size_t>(j)] = nz.layerNoise(l).height(static_cast<double>(v.blockY(j)) * n.d1 * nz.layerFrequency(l));
        }
        sc.sum.assign(height, 0.0f);
        nz.column(static_cast<double>(bx) * n.d0, static_cast<double>(bz) * n.d0, sc.layers.data());
        float next = nz.bound() * 0.25f;  // (asking costs about as much as a layer does: only where the layers to come have grown small)
        for (std::size_t l = 0; l < layers; ++l) {
            if (const float rest = l >= 2 && l + 2 <= layers ? nz.bound(l) : kInf; rest <= next) {
                next = rest * 0.25f;
                float *const lo = low(id), *const hi = high(id);
                forOpen([&](int j) { lo[j] = sc.sum[static_cast<std::size_t>(j)] - rest, hi[j] = sc.sum[static_cast<std::size_t>(j)] + rest; });
                sc.known[slotOf(id)] = Between;
                if (!between()) return;
            }
            const PerlinNoise& layer = nz.layerNoise(l);
            for (int j = 0; j < sy; j += 64) if (sc.open[static_cast<std::size_t>(j >> 6)] != 0) layer.addRows(sc.layers[l], &heights[l * height + static_cast<std::size_t>(j)], sc.open[static_cast<std::size_t>(j >> 6)], nz.layerAmplitude(l), sc.sum.data() + j);
        }
        forOpen([&](int j) { low(id)[j] = sc.sum[static_cast<std::size_t>(j)]; });
    };

    for (int k = 0; k < v.sizeZ; ++k) {
        const int bz = v.blockZ(k);
        for (int i = 0; i < v.sizeX; ++i) {
            const int bx = v.blockX(i);
            float* const colOut = out + v.index(i, 0, k);
            for (std::size_t w = 0; w < sc.open.size(); ++w) sc.open[w] = height - w * 64 >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << (height - w * 64)) - 1;
            from = 0, count = sy;
            // What costs next to nothing, then what follows from it.
            for (const std::int32_t id : plan.region) {
                const Node& n = node(id);
                if (combined(id)) {
                    refresh(id);
                    continue;
                }
                sc.known[slotOf(id)] = costly(id) ? Anything : Exact;
                if (costly(id)) continue;
                float* const o = low(id);
                int source = id;
                if (n.op == Op::Interpolated) {
                    std::size_t q = 0;
                    while (plan.interps[q] != id) ++q;
                    if (sc.interps[q].mode == InterpState::Mode::Interpolate) {
                        interpColumn(sc.interps[q], v, bx, bz, o);
                        continue;
                    }
                    if (sc.interps[q].mode == InterpState::Mode::Passthrough) source = n.a;
                }
                if ((node(source).axes & ~static_cast<unsigned>(kAxisY)) == 0 && (i != 0 || k != 0)) continue;  // (the same column everywhere)
                const bool flat = (node(source).axes & kAxisY) == 0;
                for (int j = 0; j < (flat ? 1 : sy); ++j) {
                    ev.setPosition(bx, v.blockY(j), bz);
                    o[j] = EvaluatorAccess::eval(ev, source);
                }
                if (flat) std::fill(o, o + sy, o[0]);
            }
            // The blocks that are settled leave; false once there is none.
            const auto settle = [&] {
                const Opnd lo = lows(plan.root), hi = highs(plan.root);
                const bool exact = known(plan.root) == Exact;
                const int start = from;
                int first = sy, last = -1;
                forOpen([&](int j) {
                    const int y = v.blockY(j);
                    const bool number = y >= want.exactFrom && y <= want.exactTo;
                    if (exact) colOut[j] = lo[j - start];
                    else if (!number && want.solidSigns && lo[j - start] > 0.0f) colOut[j] = 1.0f;
                    else if (!number && y >= want.emptyFrom && hi[j - start] < 0.0f) colOut[j] = -1.0f;
                    else return void((first = std::min(first, j), last = j));
                    sc.open[static_cast<std::size_t>(j >> 6)] &= ~(std::uint64_t{1} << (j & 63));
                });
                from = last < 0 ? 0 : first, count = last < 0 ? 0 : last + 1 - first;
                return last >= 0;
            };
            bool left = settle();
            for (std::size_t at = 0; left && at < plan.region.size(); ++at) {
                const int id = plan.region[at];
                if (!costly(id)) continue;
                // What hangs on it, again, and who is settled by that.
                const auto follow = [&] {
                    sc.changed.assign(slots, 0);
                    sc.changed[slotOf(id)] = 1;
                    for (std::size_t up = at + 1; up < plan.region.size(); ++up) {
                        const int above = plan.region[up];
                        if (!combined(above)) continue;
                        bool hangs = false;
                        forEachChild(g, node(above), [&](int c) { hangs = hangs || (node(c).op != Op::Constant && sc.changed[slotOf(c)] != 0); });
                        if (hangs) refresh(above), sc.changed[slotOf(above)] = 1;
                    }
                    return left = settle();
                };
                if (node(id).op == Op::Noise && node(id).i1 == 0) {
                    noiseColumn(id, bx, bz, follow);
                } else {
                    forOpen([&](int j) {
                        ev.setPosition(bx, v.blockY(j), bz);
                        low(id)[j] = EvaluatorAccess::eval(ev, id);
                    });
                }
                sc.known[slotOf(id)] = Exact;
                if (left) follow();
            }
        }
    }
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
DensityGraph::DensityGraph() = default;
DensityGraph::~DensityGraph() = default;

DensityFunction DensityGraph::function(int rootId) const {
    DensityFunction f;
    if (rootId < 0 || static_cast<std::size_t>(rootId) >= d_->planOfNode.size() || d_->planOfNode[static_cast<std::size_t>(rootId)] < 0) return f;
    f.graph_ = this;
    f.node_ = rootId;
    f.plan_ = d_->planOfNode[static_cast<std::size_t>(rootId)];
    return f;
}

std::size_t DensityGraph::nodeCount() const { return d_->nodes.size(); }
std::uint64_t DensityGraph::id() const { return d_->id; }

unsigned DensityFunction::axes() const { return graph_ ? graph_->data().nodes[static_cast<std::size_t>(node_)].axes : 0u; }

float DensityFunction::compute(int x, int y, int z) const {
    if (!graph_) return 0.0f;
    return threadEvaluator(*graph_).value(*this, x, y, z);
}

void DensityFunction::fillVolume(const DensityVolume& v, float* out, const DensityWant& want) const {
    if (want.cells != nullptr) want.cells->known = false;
    if (!graph_ || v.size() == 0) return;
    const GraphData& g = graph_->data();
    if (!runCells(g, g.plans[static_cast<std::size_t>(plan_)], threadEvaluator(*graph_), v, out, want)) {
        const RootPlan& wide = g.widePlans[static_cast<std::size_t>(plan_)];
        if (wide.root >= 0) runWide(g, wide, threadEvaluator(*graph_), v, want, out);
        else fillVolumePlainly(v, out);
    }
}

void DensityFunction::fillVolumePlainly(const DensityVolume& v, float* out) const {
    if (!graph_ || v.size() == 0) return;
    const GraphData& g = graph_->data();
    runVolume(g, g.plans[static_cast<std::size_t>(plan_)], threadEvaluator(*graph_), v, out);
}

}  // namespace falcon::worldgen
