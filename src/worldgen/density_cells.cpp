// A volume made cell by cell: only the cells the ground's surface, a cave or a vein goes through are worked out.
//
// Most of a chunk is solid rock or open sky, and what is asked of it there is a sign. A cell of interpolation (4 x 8 x 4 blocks) whose corners are all above 0
// is above 0 throughout, so ranges (Range: the least and the most a node can come to) settle most cells from a few of the noises. What is left is worked out with
// the very operations of the plain way (density.cpp, runVolume), in the same order, so every value given is the same to the bit.
//
//   1. Corners: ColumnEvaluator works a node out for many heights of one column at once ("rows", a bit each). One noise at a time for the whole column: its
//      256-byte table is read ~8 times a sample, and going through ~90 noises at every corner threw each out of a 16 KB cache before it was used again.
//   2. It leaves out what cannot matter: prove() finds the rows where a node is above (or below) a threshold from bounds, or from the noises that are cheapest or
//      weigh most. A minimum needs its costlier side only where that is not proven to be the larger one, a choice needs its input only near its limits.
//   3. Cells: a volume's interpolated nodes are asked for one after the other, each only for the cells the ones before left open.
//
// This file must be compiled with -ffp-contract=off, as density.cpp.
#include "falcon/util/thread_local.hpp"
#include "falcon/worldgen/java_math.hpp"
#include "density_internal.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>

namespace falcon::worldgen::detail {

// What lies between corners of these ends. All above 0: so is every step of the fill, each a sum of products of numbers above 0 and off by a few parts in 10^7 (up
// the height low + (high - low) * k / 8 with k <= 7 is at least an eighth of the larger, so what the subtraction loses is small beside it); all below 0 alike.
// With both signs the loss is small beside the largest.
Range interpolatedRange(Range c) {
    constexpr float kLoss = 1.0e-5f;
    const float most = std::max(std::fabs(c.lo), std::fabs(c.hi)) * kLoss;
    if (c.lo > 0.0f) return {c.lo * (1.0f - kLoss), c.hi * (1.0f + kLoss)};
    if (c.hi < 0.0f) return {c.lo * (1.0f + kLoss), c.hi * (1.0f - kLoss)};
    return {c.lo - most, c.hi + most};
}

namespace {

using Rows = std::uint64_t;
constexpr int kRows = 56;  // corners of a column, at most
static_assert(kRows == static_cast<int>(BlendedNoise::kMostRows));
constexpr int kColumns = 36;  // corner columns of a volume, at most
constexpr int kSlices = 4;    // a volume with more rows is made in this many slices, at most
constexpr int kHeightSets = kSlices + 2;  // and two for single columns (sampleColumn)
constexpr Rows bit(int r) { return Rows{1} << r; }

// f(r) for each row, the highest first (no caller minds the order). In two halves, and from the top: the consoles' registers hold 32 bits, and what they
// count is leading zeros.
template <class F>
inline void forRows(Rows rows, F&& f) {
    for (int base = 32; base >= 0; base -= 32) {
        for (auto left = static_cast<std::uint32_t>(rows >> base); left != 0;) {
            const int r = 31 - std::countl_zero(left);
            left ^= std::uint32_t{1} << r;
            f(base + r);
        }
    }
}
// Those of the rows where p(r).
template <class P>
inline Rows where(Rows rows, P&& p) {
    std::uint32_t out[2] = {0, 0};
    for (int base = 32; base >= 0; base -= 32) {
        std::uint32_t found = 0;
        for (auto left = static_cast<std::uint32_t>(rows >> base); left != 0;) {
            const int r = 31 - std::countl_zero(left);
            const std::uint32_t one = std::uint32_t{1} << r;
            left ^= one;
            if (p(base + r)) found |= one;
        }
        out[base >> 5] = found;
    }
    return out[0] | static_cast<Rows>(out[1]) << 32;
}
using RowValues = std::array<float, static_cast<std::size_t>(kRows)>;

// Room for rounding round a threshold: enough for the one or two operations between it and the value it stands for (each off by 6e-8 of what goes in).
inline float room(float a, float b = 0.0f) { return 1.0e-5f * (std::fabs(a) + std::fabs(b) + 1.0f); }

// ---------------------------------------------------------------------------------------------------------------
// The nodes under an `interpolated` one, for the heights bottom + r * step of one column at a time.
class ColumnEvaluator {
public:
    explicit ColumnEvaluator(const GraphData& g) : g_(g), slots_(g.nodes.size()), values_(g.nodes.size()), flatOf_(g.nodes.size(), -1) {
        for (auto& b : blended_) b.resize(g.blended.size());
    }

    // A new volume: what its columns have that does not hang on y is not known yet.
    void volume() { std::fill(flatKnown_.begin(), flatKnown_.end(), Rows{0}); }
    void start(DensityEvaluator& ev, int slice, int bottom, int step) {
        ev_ = &ev;
        const auto at = static_cast<std::size_t>(slice);
        if (bottom != bottoms_[at] || step != steps_[at]) {  // (the heights in the noises' cells are the same in every chunk)
            bottoms_[at] = bottom, steps_[at] = step;
            for (Slot& s : slots_) s.heights[at].clear();
            slice_ = -1;
        }
        if (slice == slice_) return;
        slice_ = slice, bottom_ = bottom, step_ = step;
        for (Slot& s : slots_) s.valid = s.partial = 0, s.touched = s.columnKnown = false;
        touched_.clear();
    }
    void column(int x, int z, int index) {
        x_ = x, z_ = z, index_ = index;
        for (const std::int32_t id : touched_) {
            Slot& s = slots_[static_cast<std::size_t>(id)];
            s.valid = s.partial = 0;
            s.columnKnown = s.touched = false;
        }
        touched_.clear();
        for (auto& b : blended_[static_cast<std::size_t>(slice_)]) b.known.fill(false);
        ev_->setPosition(x, bottom_, z);
    }

    // The node at those rows; the other rows of what is returned are anything.
    const float* exact(int id, Rows rows) {
        Slot& s = slotOf(id);
        float* const v = valuesOf(id);
        const Rows need = rows & ~s.valid;
        if (need == 0) return v;
        const Node& n = node(id);
        if ((n.axes & kAxisY) == 0) {
            const float value = n.op == Op::Constant ? n.f0 : flat(id);
            std::fill_n(v, kRows, value);
            s.valid = ~Rows{0};
            return v;
        }
        compute(n, id, s, v, need);
        s.valid |= need;
        s.partial &= ~need;
        return v;
    }

    // Those of the rows where the node is surely above t[r] (or below it), found out with as little work as will do. Not every row where it is.
    Rows prove(int id, Rows rows, const float* t, bool above) {
        if (rows == 0) return 0;
        Slot& s = slotOf(id);
        const float* const v = valuesOf(id);
        Rows proven = 0;
        const auto compare = [&](Rows which, const float* value) {
            proven |= above ? where(which, [&](int r) { return value[r] > t[r]; }) : where(which, [&](int r) { return value[r] < t[r]; });
        };
        if (cost(id) == 0) {
            compare(rows, exact(id, rows));
            return proven;
        }
        compare(rows & s.valid, v);
        rows &= ~s.valid;
        const Range range = g_.ranges[static_cast<std::size_t>(id)];
        const Rows sure = above ? where(rows, [&](int r) { return range.lo > t[r]; }) : where(rows, [&](int r) { return range.hi < t[r]; });
        const Rows open = above ? where(rows & ~sure, [&](int r) { return range.hi > t[r]; }) : where(rows & ~sure, [&](int r) { return range.lo < t[r]; });
        proven |= sure;
        return open == 0 ? proven : proven | proveOpen(node(id), id, s, open, t, above);
    }
    Rows prove(int id, Rows rows, float t, bool above) {
        RowValues all;
        all.fill(t);
        return prove(id, rows, all.data(), above);
    }

private:
    struct Slot {
        Rows valid = 0, partial = 0;  // rows done; rows of a noise with its first layers summed
        bool touched = false, columnKnown = false;
        std::uint8_t firstLayers = 0;
        std::vector<PerlinNoise::Column> column;  // a noise's: a layer each
        std::array<std::vector<PerlinNoise::Height>, static_cast<std::size_t>(kHeightSets)> heights;  // kRows a layer
    };

    [[nodiscard]] const Node& node(int id) const { return g_.nodes[static_cast<std::size_t>(id)]; }
    [[nodiscard]] int cost(int id) const { return g_.costs[static_cast<std::size_t>(id)]; }
    Slot& slotOf(int id) {
        Slot& s = slots_[static_cast<std::size_t>(id)];
        if (!s.touched) {
            if ((node(id).axes & (kAxisX | kAxisZ)) != 0) touched_.push_back(id);  // (what hangs on y alone stays for every column)
            s.touched = true;
        }
        return s;
    }

    float* valuesOf(int id) {
        auto& v = values_[static_cast<std::size_t>(id)];
        if (v == nullptr) v = std::make_unique<RowValues>();
        return v->data();
    }
    // A node that does not hang on y (often a spline): once a column of the volume, however often and for however many slices the column is asked about.
    float flat(int id) {
        std::int16_t& at = flatOf_[static_cast<std::size_t>(id)];
        if (at < 0) {
            const std::size_t next = flatKnown_.size();
            flat_.resize((next + 1) * static_cast<std::size_t>(kColumns));
            flatKnown_.push_back(0);
            at = static_cast<std::int16_t>(next);  // (last: any of the two may find the console's heap full, and what is here is used again after that)
        }
        float& v = flat_[static_cast<std::size_t>(at) * static_cast<std::size_t>(kColumns) + static_cast<std::size_t>(index_)];
        if (Rows& known = flatKnown_[static_cast<std::size_t>(at)]; (known & bit(index_)) == 0) known |= bit(index_), v = EvaluatorAccess::eval(*ev_, id);
        return v;
    }

    // f(r) for the rows. In one run when nothing between them is known yet: the ones not asked for come to nothing that is used.
    template <class F>
    static void each(const Slot& s, Rows rows, F&& f) {
        const int lo = std::countr_zero(rows), hi = 63 - std::countl_zero(rows);
        const Rows span = (hi == 63 ? ~Rows{0} : bit(hi + 1) - 1) & ~(bit(lo) - 1);
        if ((span & ~rows & (s.valid | s.partial)) == 0) {
            for (int r = lo; r <= hi; ++r) f(r);
        } else {
            forRows(rows, f);
        }
    }

    // A noise that is moved by nothing, or by the same all the way up a column: its rows are done together.
    [[nodiscard]] bool inRows(const Node& n) const { return n.i1 == 0 || (n.i1 == 1 && ((node(n.a).axes | node(n.c).axes) & kAxisY) == 0); }

    // Layers `from` to `to` of a noise added to v (from 0: v begins at 0).
    void layers(const Node& n, Slot& s, float* v, Rows rows, std::size_t from, std::size_t to) {
        const NormalNoise& noise = *g_.noises[static_cast<std::size_t>(n.i0)];
        const std::size_t count = noise.layerCount();
        std::vector<PerlinNoise::Height>& heights = s.heights[static_cast<std::size_t>(slice_)];
        if (heights.empty()) {
            s.column.resize(count);
            heights.resize(count * static_cast<std::size_t>(kRows));
            for (std::size_t l = 0; l < count; ++l) {
                for (int r = 0; r < kRows; ++r) {
                    heights[l * static_cast<std::size_t>(kRows) + static_cast<std::size_t>(r)] = noise.layerNoise(l).height(static_cast<double>(bottom_ + r * step_) * n.d1 * noise.layerFrequency(l));
                }
            }
        }
        if (!s.columnKnown) {
            double x = static_cast<double>(x_) * n.d0, z = static_cast<double>(z_) * n.d0;
            if (n.i1 != 0) x = x + static_cast<double>(exact(n.a, 1)[0]), z = z + static_cast<double>(exact(n.c, 1)[0]);
            noise.column(x, z, s.column.data());
            s.columnKnown = true;
        }
        if (from == 0) forRows(rows, [&](int r) { v[r] = 0.0f; });
        for (std::size_t l = from; l < to; ++l) noise.layerNoise(l).addRows(s.column[l], &heights[l * static_cast<std::size_t>(kRows)], rows, noise.layerAmplitude(l), v);
    }
    // How many layers of a noise to try first: those that leave at most a third of its range to the rest (0: not worth it).
    static std::size_t firstLayers(const NormalNoise& noise) {
        const std::size_t count = noise.layerCount();
        if (count < 6) return 0;
        std::size_t k = 2;
        while (k < count && noise.bound(k) > noise.bound() * 0.34f) k += 2;
        return k + 2 <= count ? k : 0;
    }

    void pointwise(int id, float* v, Rows rows) {
        forRows(rows, [&](int r) {
            ev_->setPosition(x_, bottom_ + r * step_, z_);
            v[r] = EvaluatorAccess::eval(*ev_, id);
        });
    }

    // Which rows of a choice's input are inside its limits. (Its lower limit is mostly one that nothing is under.)
    void choose(const Node& n, Rows rows, Rows& in, Rows& out) {
        if (cost(n.a) == 0) {
            split(n, rows, in, out);
            return;
        }
        out = prove(n.a, rows, n.f1, true);
        in = prove(n.a, rows & ~out, n.f1, false);
        in &= prove(n.a, in, n.f0, true);
        const Rows rest = rows & ~out & ~in;
        if (rest != 0) {
            Rows a = 0, b = 0;
            split(n, rest, a, b);
            in |= a, out |= b;
        }
    }
    void split(const Node& n, Rows rows, Rows& in, Rows& out) {
        const float* const x = exact(n.a, rows);
        in = where(rows, [&](int r) { return x[r] >= n.f0 && x[r] < n.f1; });
        out = rows & ~in;
    }
    // f(function, rows) for each function an interval_select picks.
    template <class F>
    void select(const Node& n, Rows rows, F&& f) {
        const float* const x = exact(n.a, rows);
        for (int i = 0; i <= n.i1 && rows != 0; ++i) {
            Rows here = rows;
            if (i < n.i1) {
                const float limit = g_.thresholds[static_cast<std::size_t>(n.i0 + i)];
                here = where(rows, [&](int r) { return x[r] < limit; });
            }
            if (here != 0) f(g_.extra[static_cast<std::size_t>(n.i2 + i)], here);
            rows &= ~here;
        }
    }

    void compute(const Node& n, int id, Slot& s, float* v, Rows need) {
        const auto one = [&](auto f) {
            const float* const a = exact(n.a, need);
            each(s, need, [&](int r) { v[r] = f(a[r]); });
        };
        const auto two = [&](auto f) {
            const float *const a = exact(n.a, need), *const b = exact(n.b, need);
            each(s, need, [&](int r) { v[r] = f(a[r], b[r]); });
        };
        switch (n.op) {
            case Op::Add: return two([](float a, float b) { return a + b; });
            case Op::Sub: return two([](float a, float b) { return a - b; });
            case Op::Mul: return two([](float a, float b) { return a == 0.0f ? 0.0f : a * b; });
            case Op::Div: return two([](float a, float b) { return a == 0.0f ? 0.0f : a / b; });
            case Op::Min:
            case Op::Max: {
                const bool least = n.op == Op::Min;
                const bool aFirst = cost(n.a) <= cost(n.b);
                const int first = aFirst ? n.a : n.b, second = aFirst ? n.b : n.a;
                const float* const x = exact(first, need);
                Rows rest = need;
                if (cost(second) != 0) {
                    const Rows other = prove(second, need, x, least);  // (the second one loses there)
                    forRows(other, [&](int r) { v[r] = x[r]; });
                    rest &= ~other;
                }
                const float* const y = rest != 0 ? exact(second, rest) : nullptr;
                forRows(rest, [&](int r) { v[r] = least ? jmin(x[r], y[r]) : jmax(x[r], y[r]); });
                return;
            }
            case Op::AddC: { const float c = n.f0; return one([c](float a) { return a + c; }); }
            case Op::SubCL: { const float c = n.f0; return one([c](float a) { return c - a; }); }
            case Op::MulC: { const float c = n.f0; return one([c](float a) { return a * c; }); }
            case Op::DivCL: { const float c = n.f0; return one([c](float a) { return c / a; }); }
            case Op::MinC: { const float c = n.f0; return one([c](float a) { return jmin(a, c); }); }
            case Op::MaxC: { const float c = n.f0; return one([c](float a) { return jmax(a, c); }); }
            case Op::Abs: return one([](float x) { return std::fabs(x); });
            case Op::Square: return one([](float x) { return x * x; });
            case Op::Cube: return one([](float x) { return x * x * x; });
            case Op::HalfNegative: return one([](float x) { return x > 0.0f ? x : x * 0.5f; });
            case Op::QuarterNegative: return one([](float x) { return x > 0.0f ? x : x * 0.25f; });
            case Op::Negate: return one([](float x) { return -x; });
            case Op::Sqrt: case Op::Log: case Op::Sign: return one([&n](float x) { return unaryValue(n.op, x); });
            case Op::Pow: return two(powValue);
            case Op::Round: return two([&n](float x, float multiple) { return roundValue(n.i0, x, multiple); });
            case Op::Squeeze:
                return one([](float x) {
                    const float c = clampf(x, -1.0f, 1.0f);
                    return c / 2.0f - (c * c * c) / 24.0f;
                });
            case Op::Clamp: {
                const float lo = n.f0, hi = n.f1;
                if (cost(n.a) == 0) return one([lo, hi](float x) { return clampf(x, lo, hi); });
                const Rows over = prove(n.a, need, hi, true), under = prove(n.a, need & ~over, lo, false), rest = need & ~over & ~under;
                forRows(over, [&](int r) { v[r] = hi; });
                forRows(under, [&](int r) { v[r] = lo; });
                if (rest == 0) return;
                const float* const x = exact(n.a, rest);
                forRows(rest, [&](int r) { v[r] = clampf(x[r], lo, hi); });
                return;
            }
            case Op::Lerp: {
                const float* const t = exact(n.a, need);
                const Rows first = where(need, [&](int r) { return t[r] != 1.0f; }), second = where(need, [&](int r) { return t[r] != 0.0f; });
                const float *const a = exact(n.b, first), *const b = exact(n.c, second);
                forRows(need, [&](int r) { v[r] = t[r] == 0.0f ? a[r] : t[r] == 1.0f ? b[r] : lerpf(t[r], a[r], b[r]); });
                return;
            }
            case Op::RangeChoice: {
                Rows in = 0, out = 0;
                choose(n, need, in, out);
                const float *const a = exact(n.b, in), *const b = exact(n.c, out);
                forRows(in, [&](int r) { v[r] = a[r]; });
                forRows(out, [&](int r) { v[r] = b[r]; });
                return;
            }
            case Op::IntervalSelect:
                select(n, need, [&](int f, Rows here) {
                    const float* const a = exact(f, here);
                    forRows(here, [&](int r) { v[r] = a[r]; });
                });
                return;
            case Op::Gradient:  // (up the height: the others do not come here)
                each(s, need, [&](int r) {
                    v[r] = gradientAt(n, bottom_ + r * step_);
                });
                return;
            case Op::Noise: {
                if (!inRows(n)) {  // (moved differently at every height)
                    const float *const dx = exact(n.a, need), *const dy = n.i1 == 2 ? exact(n.b, need) : nullptr, *const dz = exact(n.c, need);
                    const NormalNoise& noise = *g_.noises[static_cast<std::size_t>(n.i0)];
                    forRows(need, [&](int r) {
                        double y = static_cast<double>(bottom_ + r * step_) * n.d1;
                        if (dy != nullptr) y = y + static_cast<double>(dy[r]);
                        v[r] = noise.get(static_cast<double>(x_) * n.d0 + static_cast<double>(dx[r]), y, static_cast<double>(z_) * n.d0 + static_cast<double>(dz[r]));
                    });
                    return;
                }
                const std::size_t count = g_.noises[static_cast<std::size_t>(n.i0)]->layerCount();
                if (const Rows begun = need & s.partial; begun != 0) layers(n, s, v, begun, s.firstLayers, count);
                if (const Rows fresh = need & ~s.partial; fresh != 0) layers(n, s, v, fresh, 0, count);
                return;
            }
            case Op::Spline: {
                for (int i = 0; i < n.i3; ++i) exact(g_.extra[static_cast<std::size_t>(n.i2 + i)], need);
                forRows(need, [&](int r) {
                    auto coord = [&](int c) { return valuesOf(c)[r]; };
                    v[r] = splineSample(g_, n.i0, coord);
                });
                return;
            }
            case Op::BlendedNoise:
                g_.blended[static_cast<std::size_t>(n.i0)]->sampleRows(x_, z_, bottom_, step_, need, v, blended_[static_cast<std::size_t>(slice_)][static_cast<std::size_t>(n.i0)]);
                return;
            default: break;
        }
        pointwise(id, v, need);
    }

    // prove() for rows that the node's range leaves open.
    Rows proveOpen(const Node& n, int id, Slot& s, Rows rows, const float* t, bool above) {
        RowValues u;
        const float side = above ? 1.0f : -1.0f;
        const auto thresholds = [&](auto f) { forRows(rows, [&](int r) { u[static_cast<std::size_t>(r)] = f(t[r], r); }); };
        const auto exactly = [&] {
            const float* const v = exact(id, rows);
            return above ? where(rows, [&](int r) { return v[r] > t[r]; }) : where(rows, [&](int r) { return v[r] < t[r]; });
        };
        switch (n.op) {
            case Op::AddC: thresholds([&](float x, int) { return x - n.f0 + side * room(x, n.f0); }); return prove(n.a, rows, u.data(), above);
            case Op::SubCL: thresholds([&](float x, int) { return n.f0 - x - side * room(x, n.f0); }); return prove(n.a, rows, u.data(), !above);
            case Op::Negate: thresholds([](float x, int) { return -x; }); return prove(n.a, rows, u.data(), !above);
            case Op::MulC: {
                if (n.f0 == 0.0f) return exactly();
                const bool same = n.f0 > 0.0f;
                thresholds([&](float x, int) { return x / n.f0 + (same ? side : -side) * room(x / n.f0); });
                return prove(n.a, rows, u.data(), same == above);
            }
            case Op::Add: {
                const bool aFirst = cost(n.a) <= cost(n.b);
                const int first = aFirst ? n.a : n.b, second = aFirst ? n.b : n.a;
                Rows proven = 0;
                if (const Range r1 = g_.ranges[static_cast<std::size_t>(first)]; cost(first) != 0 && r1.hi - r1.lo < 0.2f) {  // (it moves so little that it need not be known)
                    const float least = above ? r1.lo : r1.hi;
                    thresholds([&](float x, int) { return x - least + side * room(x, least); });
                    proven = prove(second, rows, u.data(), above);
                    rows &= ~proven;
                    if (rows == 0) return proven;
                }
                const float* const x1 = exact(first, rows);
                thresholds([&](float x, int r) { return x - x1[r] + side * room(x, x1[r]); });
                return proven | prove(second, rows, u.data(), above);
            }
            case Op::Mul: {
                const bool aFlat = cost(n.a) == 0;
                if (!aFlat && cost(n.b) != 0) return exactly();
                const float* const by = exact(aFlat ? n.a : n.b, rows);
                const Rows up = where(rows, [&](int r) { return by[r] > 1.0e-6f; }), down = where(rows & ~up, [&](int r) { return by[r] < -1.0e-6f; });
                thresholds([&](float x, int r) { return x / by[r] + (by[r] > 0.0f ? side : -side) * room(x / by[r]); });
                const int other = aFlat ? n.b : n.a;
                const Rows proven = prove(other, up, u.data(), above);
                return proven | prove(other, down, u.data(), !above);
            }
            case Op::Min:
            case Op::Max: {
                const bool aFirst = cost(n.a) <= cost(n.b);
                const int first = aFirst ? n.a : n.b, second = aFirst ? n.b : n.a;
                const Rows one = prove(first, rows, t, above);
                if ((n.op == Op::Min) == above) return prove(second, one, t, above);  // (both have to be)
                return one | prove(second, rows & ~one, t, above);
            }
            case Op::MinC:  // (the range has seen to the constant: open rows are those where it is on the right side)
            case Op::MaxC:
            case Op::Clamp:
                return prove(n.a, rows, t, above);
            case Op::HalfNegative:
            case Op::QuarterNegative: {
                const float times = n.op == Op::HalfNegative ? 2.0f : 4.0f;
                thresholds([&](float x, int) { return x > 0.0f ? x : x * times + side * 1.0e-6f; });
                return prove(n.a, rows, u.data(), above);
            }
            case Op::Lerp: {
                const float* const a = exact(n.a, rows);
                Rows first = 0, second = 0, both = 0;
                forRows(rows, [&](int r) {
                    if (a[r] == 0.0f) first |= bit(r);
                    else if (a[r] == 1.0f) second |= bit(r);
                    else if (a[r] >= 1.0e-3f && a[r] <= 1.0f - 1.0e-3f && std::fabs(t[r]) <= 1000.0f) both |= bit(r);
                });
                // Between two numbers past the threshold by 0.001 lies one that is past it, and rounding (3 parts in 10^7 of the larger one) does not bring it back:
                // a larger one over 3000 moves the result by a thousandth of itself at least.
                RowValues past;
                forRows(both, [&](int r) { past[static_cast<std::size_t>(r)] = t[r] + side * 1.0e-3f; });
                both = prove(n.b, both, past.data(), above);
                both = prove(n.c, both, past.data(), above);
                return prove(n.b, first, t, above) | prove(n.c, second, t, above) | both;
            }
            case Op::RangeChoice: {
                Rows in = 0, out = 0;
                choose(n, rows, in, out);
                return prove(n.b, in, t, above) | prove(n.c, out, t, above);
            }
            case Op::IntervalSelect: {
                Rows proven = 0;
                select(n, rows, [&](int f, Rows here) { proven |= prove(f, here, t, above); });
                return proven;
            }
            case Op::Noise: {
                const NormalNoise& noise = *g_.noises[static_cast<std::size_t>(n.i0)];
                const std::size_t some = inRows(n) ? firstLayers(noise) : 0;
                if (some == 0) return exactly();
                float* const v = valuesOf(id);
                if (const Rows fresh = rows & ~s.partial; fresh != 0) {
                    layers(n, s, v, fresh, 0, some);
                    s.partial |= fresh;
                    s.firstLayers = static_cast<std::uint8_t>(some);
                }
                const float rest = noise.bound(some);
                const Rows proven = above ? where(rows, [&](int r) { return v[r] - rest > t[r]; }) : where(rows, [&](int r) { return v[r] + rest < t[r]; });
                rows = above ? where(rows & ~proven, [&](int r) { return v[r] + rest > t[r]; }) : where(rows & ~proven, [&](int r) { return v[r] - rest < t[r]; });
                return rows == 0 ? proven : proven | exactly();
            }
            default: return exactly();
        }
    }

    const GraphData& g_;
    DensityEvaluator* ev_ = nullptr;
    std::array<int, static_cast<std::size_t>(kHeightSets)> bottoms_{}, steps_{};
    int slice_ = -1, bottom_ = 0, step_ = 0, x_ = 0, z_ = 0, index_ = 0;
    std::vector<Slot> slots_;                        // by node
    std::vector<std::unique_ptr<RowValues>> values_;  // by node: those that have been asked for
    std::vector<std::int32_t> touched_;
    std::array<std::vector<BlendedNoise::RowMemo>, static_cast<std::size_t>(kHeightSets)> blended_;
    std::vector<std::int16_t> flatOf_;  // by node: its place in the two below
    std::vector<Rows> flatKnown_;       // a bit a column
    std::vector<float> flat_;           // kColumns a node
};

// ---------------------------------------------------------------------------------------------------------------
// An interpolated node's corners over a volume. A corner is known exactly, or only by its sign: then it holds kSolid or its opposite.
constexpr float kSolid = 1.0e6f;
struct Corners {
    std::array<RowValues, static_cast<std::size_t>(kColumns)> values;
    std::array<Rows, static_cast<std::size_t>(kColumns)> exact, sign, wantExact, wantSign;  // (what is exact has its sign known too)
    std::array<Rows, static_cast<std::size_t>(kColumns)> over, under;                        // of the signs: above 0, below 0
    std::array<Rows, static_cast<std::size_t>(kColumns)> taken, takenSigns;                  // what the neighbours had worked out
    int stride = 1;    // the rows from one of its corners to the next
    Rows corners = 3;  // its corners of the lowest cell
};

// The corner columns on a chunk's edges, for the neighbours that share them (16 of a chunk's 25): a corner's value depends on its place alone. One a
// thread; a ring of floats, the oldest written over. Each entry: a header, then the values from the bottom up.
class EdgeColumns {
public:
    struct Key {
        std::uint32_t graph;  // (GraphData::id)
        std::int32_t node, x, z, bottom;
        bool operator==(const Key&) const = default;
    };
    struct Entry {
        Key key;
        std::int32_t count;  // values kept
        std::array<std::uint32_t, 2> exact, sign, over, under;  // (Rows in halves: the ring is only as aligned as a float)
    };
    static Rows rowsOf(const std::array<std::uint32_t, 2>& h) { return h[0] | static_cast<Rows>(h[1]) << 32; }
    static std::array<std::uint32_t, 2> halves(Rows r) { return {static_cast<std::uint32_t>(r), static_cast<std::uint32_t>(r >> 32)}; }
    // The newest entry of the key, or null; good until the next put().
    const Entry* find(const Key& key) const {
        if (ring_.empty()) return nullptr;
        const std::uint32_t at = slots_[slotOf(key)];
        if (at == 0 || at + kRing <= end_) return nullptr;  // (none, or written over)
        const auto* e = reinterpret_cast<const Entry*>(&ring_[at % kRing]);
        return e->key == key ? e : nullptr;
    }
    static const float* values(const Entry* e) { return reinterpret_cast<const float*>(e + 1); }
    void put(const Entry& e, const float* values) {
        if (ring_.empty()) slots_.resize(kSlots), ring_.resize(kRing);  // (the ring last: it says that both are there)
        const std::size_t size = kHeader + static_cast<std::size_t>(e.count);
        if (end_ % kRing + size > kRing) end_ += static_cast<std::uint32_t>(kRing - end_ % kRing);  // (an entry is in one piece)
        slots_[slotOf(e.key)] = static_cast<std::uint32_t>(end_);
        float* to = &ring_[end_ % kRing];
        std::memcpy(to, &e, sizeof(Entry));
        std::memcpy(to + kHeader, values, static_cast<std::size_t>(e.count) * sizeof(float));
        end_ += static_cast<std::uint32_t>(size);
    }

private:
    static constexpr std::size_t kHeader = sizeof(Entry) / sizeof(float), kSlots = 8192;
    // Floats, 512 KB: ~22 chunks, which gives 44 % of the edge columns at render distance 3; 256 KB gave 34, 2 MB 47.
    // ponytail: the places are 32 bits: after ~700,000 chunks made in one go they start over, and a few columns are worked out again.
    static constexpr std::size_t kRing = 128 * 1024;
    static std::size_t slotOf(const Key& k) {
        std::uint32_t h = static_cast<std::uint32_t>(k.x) * 0x9E3779B1u ^ static_cast<std::uint32_t>(k.z) * 0x85EBCA77u ^ static_cast<std::uint32_t>(k.node) * 0xC2B2AE3Du ^ static_cast<std::uint32_t>(k.bottom) * 0x27D4EB2Fu ^ k.graph;
        h = (h ^ h >> 15) * 0x2C1B3C6Du;
        return (h ^ h >> 13) * 0x297A2D39u >> 19;
    }
    std::vector<float> ring_;
    std::vector<std::uint32_t> slots_;
    std::uint32_t end_ = kRing;  // (never 0: an empty slot)
};

// A thread's room for one volume.
struct CellScratch {
    std::uint64_t graph = 0;
    std::unique_ptr<ColumnEvaluator> columns;
    std::vector<Corners> corners;               // by interpolated node of the plan
    std::vector<float> blocks;                  // kCellBlocks a region node
    std::vector<float> heights;                 // a volume's height a region node: those that hang on y alone
    std::vector<Range> ranges;                  // by region node
    std::vector<Range> bands;                   // of `heights`: kRows (a layer of cells each) a region node
    std::vector<std::uint8_t> done;
    std::vector<float> flats;                   // the leaves that do not hang on y: a value a block column of the volume each
    std::vector<Range> flatRanges;              // and their ranges, kColumns cells each
    std::vector<Range> noiseRanges;             // the noises': a cell of the volume each, the end below the beginning where it is not known
};
constexpr std::size_t kCellBlocks = 256;  // (8 x 8 x 4 in the End, 4 x 4 x 8 elsewhere)

CellScratch& cellScratch(const GraphData& g) {
    // (two: a structure's height may be asked of the Overworld's graph while another dimension's chunks are made)
    FALCON_THREAD_LOCAL(all, std::array<CellScratch, 2>);
    if (all[0].graph != g.id) std::swap(all[0], all[1]);
    if (all[0].graph != g.id) {
        all[0] = CellScratch{};
        all[0].columns = std::make_unique<ColumnEvaluator>(g);
        all[0].graph = g.id;  // (last: there may have been no room for them)
    }
    return all[0];
}
EdgeColumns& edgeColumns() {
    FALCON_THREAD_LOCAL(s, EdgeColumns);
    return s;
}

// Above 0 exactly where its input is. (Adding 0: what the structures' share is until there is one.)
// A leaf with one value a block column.
bool isFlat(const Node& n) { return (n.axes & kAxisY) == 0 && !isElementwise(n) && n.op != Op::Constant && n.op != Op::Interpolated; }
bool isBlockNoise(const Node& n) { return n.op == Op::Noise && n.i1 == 0 && (n.axes & kAxisY) != 0; }  // (one asked at every block)
bool keepsSign(const Node& n) { return n.op == Op::Squeeze || (n.op == Op::MulC && n.f0 > 0.0f) || (n.op == Op::AddC && n.f0 == 0.0f); }

// ---------------------------------------------------------------------------------------------------------------
class CellRun {
public:
    // `v`: the slice of the volume `all` from its block `from` up.
    CellRun(const GraphData& g, const RootPlan& plan, const DensityVolume& v, const DensityVolume& all, int slice, int from, const DensityWant& want, CellScratch& sc)
        : g_(g), plan_(plan), v_(v), all_(all), want_(want), sc_(sc), slice_(slice), from_(from), lazy_(plan.groundRules && want.solidSigns) {
        cxz_ = plan.cellWidth, cy_ = plan.cellHeight, fine_ = plan.rowHeight, rowsACell_ = cy_ / fine_;
        cMinX_ = floorDiv(v.minX, cxz_), cMinY_ = floorDiv(v.minY, cy_), cMinZ_ = floorDiv(v.minZ, cxz_);
        nX_ = floorDiv(v.maxX(), cxz_) - cMinX_ + 1, nZ_ = floorDiv(v.maxZ(), cxz_) - cMinZ_ + 1, nY_ = v.sizeY / cy_;
        sizeX_ = nX_ + (floorMod(v.maxX(), cxz_) == 0 ? 0 : 1), sizeZ_ = nZ_ + (floorMod(v.maxZ(), cxz_) == 0 ? 0 : 1);
    }
    [[nodiscard]] bool fits() const {
        return nY_ * rowsACell_ + 1 <= kRows && sizeX_ * sizeZ_ <= kColumns && static_cast<std::size_t>(cxz_ * cxz_ * cy_) <= kCellBlocks;
    }

    void run(DensityEvaluator& ev, float* out) {
        const std::size_t interps = plan_.interps.size(), nodes = plan_.region.size();
        if (sc_.corners.size() < interps) sc_.corners.resize(interps);
        if (sc_.blocks.size() < nodes * kCellBlocks) sc_.blocks.resize(nodes * kCellBlocks);
        if (sc_.heights.size() < nodes * static_cast<std::size_t>(v_.sizeY)) sc_.heights.resize(nodes * static_cast<std::size_t>(v_.sizeY));
        if (sc_.ranges.size() < nodes) sc_.ranges.resize(nodes);
        if (sc_.bands.size() < nodes * static_cast<std::size_t>(kRows)) sc_.bands.resize(nodes * static_cast<std::size_t>(kRows));
        if (sc_.done.size() < nodes) sc_.done.resize(nodes);
        for (std::size_t q = 0; q < interps; ++q) {
            Corners& c = sc_.corners[q];
            c.exact.fill(0), c.sign.fill(0), c.wantExact.fill(0), c.wantSign.fill(0), c.over.fill(0), c.under.fill(0);
            c.stride = node(plan_.interps[q]).i1 / fine_, c.corners = 0;
            for (int r = 0; r <= rowsACell_; r += c.stride) c.corners |= bit(r);
        }
        if (slice_ == 0) {
            sc_.columns->volume();
            if (plan_.flats) takeFlats(ev);
        }
        if (plan_.noises) sc_.noiseRanges.assign(nodes * static_cast<std::size_t>(nX_ * nZ_ * nY_), Range{kInf, -kInf});
        for (const std::int32_t id : plan_.region) {  // (a band of an ore vein: the same in every column)
            const Node& n = node(id);
            if (n.axes != kAxisY) continue;
            float* const to = &sc_.heights[slot(id) * static_cast<std::size_t>(v_.sizeY)];
            for (int j = 0; j < v_.sizeY; ++j) {
                ev.setPosition(v_.minX, v_.minY + j, v_.minZ);
                to[j] = EvaluatorAccess::eval(ev, id);
            }
            for (int y = 0; y < nY_; ++y) {
                const auto [lo, hi] = std::minmax_element(to + y * cy_, to + (y + 1) * cy_);
                sc_.bands[slot(id) * static_cast<std::size_t>(kRows) + static_cast<std::size_t>(y)] = {*lo, *hi};
            }
        }
        sc_.columns->start(ev, slice_, cMinY_ * cy_, fine_);
        shares_ = v_.sizeX == 16 && v_.sizeZ == 16 && sizeX_ > 2 && sizeZ_ > 2;
        if (shares_) takeEdges();
        const std::array<Rows, static_cast<std::size_t>(kColumns)> none{};
        std::array<Rows, static_cast<std::size_t>(kColumns)> open{}, solid{}, empty{};
        for (int c = 0; c < nX_ * nZ_; ++c) open[static_cast<std::size_t>(c)] = bit(nY_) - 1;
        std::array<Rows, static_cast<std::size_t>(kColumns)> ready{};
        for (int y = 0; y < nY_; ++y) {
            if (v_.minY + y * cy_ <= want_.exactTo && v_.minY + (y + 1) * cy_ > want_.exactFrom) numbers_ |= bit(y);
        }
        if (lazy_) {
            // By the signs alone, all the cells of a column at once: the most of a chunk.
            const Rows sky = from(want_.emptyFrom, cy_);
            for (bool asked = true; asked;) {
                asked = false;
                for (int c = 0; c < nX_ * nZ_; ++c) {
                    const auto at = static_cast<std::size_t>(c);
                    const Rows cells = open[at] & ~numbers_;
                    if (cells == 0) continue;
                    enter(c, 0);
                    const Signs s = signsOf(plan_.root);
                    solid[at] |= cells & s.over, empty[at] |= cells & s.under & sky;
                    open[at] &= ~(solid[at] | empty[at]);
                    asked = askSigns(plan_.root, open[at] & ~numbers_) || asked;
                }
                if (asked) answer();
            }
        }
        while (open != none) {
            bool asked = false;
            for (int c = 0; c < nX_ * nZ_; ++c) {
                const auto at = static_cast<std::size_t>(c);
                forRows(open[at], [&](int y) {
                    enter(c, y);
                    const Range r = settle();
                    const bool numbers = (numbers_ & bit(y)) != 0, sky = v_.minY + y * cy_ >= want_.emptyFrom && !numbers;
                    if (want_.solidSigns && !numbers && r.lo > 0.0f) solid[at] |= bit(y), open[at] &= ~bit(y);
                    else if (sky && r.hi < 0.0f) empty[at] |= bit(y), open[at] &= ~bit(y);
                    else if (ask(plan_.root, want_.solidSigns && !numbers)) asked = true;
                    else ready[at] |= bit(y), open[at] &= ~bit(y);
                });
            }
            if (asked) answer();
        }
        if (shares_) giveEdges();
        write(out, ready, solid, empty);
    }

private:
    [[nodiscard]] const Node& node(int id) const { return g_.nodes[static_cast<std::size_t>(id)]; }
    [[nodiscard]] std::size_t slot(int id) const { return static_cast<std::size_t>(plan_.slotOf[static_cast<std::size_t>(id)]); }
    [[nodiscard]] std::size_t interpOf(int id) const {
        std::size_t q = 0;
        while (plan_.interps[q] != id) ++q;
        return q;
    }

    // The cell looked at: its four corner columns, and its layer.
    void enter(int cell, int y) {
        const int cx = cell % nX_, cz = cell / nX_, cx1 = std::min(cx + 1, sizeX_ - 1), cz1 = std::min(cz + 1, sizeZ_ - 1);
        cell_ = cell;
        at_ = {cx + sizeX_ * cz, cx1 + sizeX_ * cz, cx + sizeX_ * cz1, cx1 + sizeX_ * cz1};
        y_ = y;
    }
    [[nodiscard]] bool all(const Corners& corners, const std::array<Rows, static_cast<std::size_t>(kColumns)>& of) const {
        Rows r = ~Rows{0};
        for (const int c : at_) r &= of[static_cast<std::size_t>(c)];
        return (r >> y_ * rowsACell_ & corners.corners) == corners.corners;
    }
    // The leaves that do not hang on y, at every block column.
    void takeFlats(DensityEvaluator& ev) {
        const std::size_t area = static_cast<std::size_t>(v_.sizeX) * static_cast<std::size_t>(v_.sizeZ), nodes = plan_.region.size();
        if (sc_.flats.size() < nodes * area) sc_.flats.resize(nodes * area);
        if (sc_.flatRanges.size() < nodes * static_cast<std::size_t>(kColumns)) sc_.flatRanges.resize(nodes * static_cast<std::size_t>(kColumns));
        for (const std::int32_t id : plan_.region) {
            if (!isFlat(node(id))) continue;
            Range* const ranges = &sc_.flatRanges[slot(id) * static_cast<std::size_t>(kColumns)];
            std::fill_n(ranges, kColumns, Range{kInf, -kInf});
            float* to = &sc_.flats[slot(id) * area];
            for (int z = 0; z < v_.sizeZ; ++z) {
                for (int x = 0; x < v_.sizeX; ++x) {
                    ev.setPosition(v_.minX + x, v_.minY, v_.minZ + z);
                    const float value = EvaluatorAccess::eval(ev, id);
                    Range& r = ranges[floorDiv(v_.minX + x, cxz_) - cMinX_ + nX_ * (floorDiv(v_.minZ + z, cxz_) - cMinZ_)];
                    r.lo = std::min(r.lo, value), r.hi = std::max(r.hi, value);
                    if (value != value) r = Range{};
                    *to++ = value;
                }
            }
        }
    }

    // The cells of the column where the node is above 0 throughout, and those where it is below (a bit a layer; a cell in neither: not known, or both).
    struct Signs {
        Rows over = 0, under = 0;
    };
    [[nodiscard]] Rows allCorners(const Corners& corners, const std::array<Rows, static_cast<std::size_t>(kColumns)>& of) const {
        const Rows r = of[static_cast<std::size_t>(at_[0])] & of[static_cast<std::size_t>(at_[1])] & of[static_cast<std::size_t>(at_[2])] & of[static_cast<std::size_t>(at_[3])];
        if (rowsACell_ == 1) return r & r >> 1;
        Rows cells = 0;
        for (int y = 0; y < nY_; ++y) cells |= static_cast<Rows>((r >> y * rowsACell_ & corners.corners) == corners.corners) << y;
        return cells;
    }
    // The corners of those cells.
    [[nodiscard]] Rows cornersOf(const Corners& corners, Rows cells) const {
        if (rowsACell_ == 1) return cells | cells << 1;
        Rows rows = 0;
        forRows(cells, [&](int y) { rows |= corners.corners << y * rowsACell_; });
        return rows;
    }
    // A choice by its input's sign: one that is "below 0" for anything the input can be.
    [[nodiscard]] bool bySign(const Node& n) const { return n.op == Op::RangeChoice && n.f1 == 0.0f && g_.ranges[static_cast<std::size_t>(n.a)].lo >= n.f0; }
    [[nodiscard]] Signs signsOf(int id) const {
        const Node& n = node(id);
        if (n.op == Op::Interpolated) {
            const Corners& c = sc_.corners[interpOf(id)];
            return {allCorners(c, c.over), allCorners(c, c.under)};
        }
        if (keepsSign(n)) return signsOf(n.a);
        if (n.op == Op::Min) {
            const Signs a = signsOf(n.a), b = signsOf(n.b);
            return {a.over & b.over, a.under | b.under};
        }
        if (bySign(n)) {
            const Signs x = signsOf(n.a), in = signsOf(n.b), out = signsOf(n.c);
            return {(x.under & in.over) | (x.over & out.over), (x.under & in.under) | (x.over & out.under)};
        }
        const Range r = g_.ranges[static_cast<std::size_t>(id)];
        return {r.lo > 0.0f ? ~Rows{0} : 0, r.hi < 0.0f ? ~Rows{0} : 0};
    }
    // Asks for the signs that tell more of those cells; false when there are none.
    bool askSigns(int id, Rows cells) {
        if (cells == 0) return false;
        const Node& n = node(id);
        if (n.op == Op::Interpolated) {
            const std::size_t q = interpOf(id);
            Corners& c = sc_.corners[q];
            const Rows missing = cells & ~allCorners(c, c.sign), rows = cornersOf(c, missing);
            for (const int col : at_) (q == 0 ? c.wantSign : c.wantExact)[static_cast<std::size_t>(col)] |= rows;
            return missing != 0;
        }
        if (keepsSign(n)) return askSigns(n.a, cells);
        if (n.op == Op::Min) return askSigns(n.a, cells) || askSigns(n.b, cells & signsOf(n.a).over);  // (where the first is not all above 0 the numbers are needed)
        if (bySign(n)) {
            const Signs x = signsOf(n.a);
            return askSigns(n.a, cells) || askSigns(n.b, cells & x.under) || askSigns(n.c, cells & x.over);
        }
        return false;
    }

    // The ranges of the region's nodes over the cell; the root's.
    Range settle() {
        const auto of = [&](int id) { return node(id).op == Op::Constant ? Range{node(id).f0, node(id).f0} : sc_.ranges[slot(id)]; };
        for (const std::int32_t id : plan_.region) {
            const Node& n = node(id);
            Range& r = sc_.ranges[slot(id)];
            if (n.op == Op::Interpolated) {
                const Corners& c = sc_.corners[interpOf(id)];
                if (!all(c, c.sign)) {
                    r = g_.ranges[static_cast<std::size_t>(id)];
                    continue;
                }
                r = {kInf, -kInf};
                for (const int col : at_) {
                    const float* const v = &c.values[static_cast<std::size_t>(col)][static_cast<std::size_t>(y_ * rowsACell_)];
                    for (int k = 0; k <= rowsACell_; k += c.stride) {  // (of one known by its sign, only that is known)
                        const float x = v[k];
                        r.lo = std::min(r.lo, x == kSolid ? 1.0e-30f : x);
                        r.hi = std::max(r.hi, x == -kSolid ? -1.0e-30f : x);
                    }
                }
                r = interpolatedRange(r);
            } else if (n.axes == kAxisY) {
                r = sc_.bands[slot(id) * static_cast<std::size_t>(kRows) + static_cast<std::size_t>(y_)];
            } else if (isFlat(n)) {
                r = sc_.flatRanges[slot(id) * static_cast<std::size_t>(kColumns) + static_cast<std::size_t>(cell_)];
            } else if (isBlockNoise(n)) {
                r = noiseRange(id);
                if (r.lo > r.hi) r = g_.ranges[static_cast<std::size_t>(id)];
            } else {
                r = rangeOf(g_, n, of);
            }
        }
        return of(plan_.root);
    }

    [[nodiscard]] Range& noiseRange(int id) const {
        return sc_.noiseRanges[(slot(id) * static_cast<std::size_t>(nX_ * nZ_) + static_cast<std::size_t>(cell_)) * static_cast<std::size_t>(nY_) + static_cast<std::size_t>(y_)];
    }

    // Asks for the corners the cell needs next to work the node out; false when it has them all. `signs`: where the node is above 0 only that matters.
    bool ask(int id, bool signs) {
        const Node& n = node(id);
        const auto of = [&](int child) { return node(child).op == Op::Constant ? Range{node(child).f0, node(child).f0} : sc_.ranges[slot(child)]; };
        if (n.op == Op::Constant || n.axes == kAxisY || isFlat(n)) return false;
        switch (n.op) {
            case Op::Noise: {  // (what it can be in the cell: worked out at once)
                Range& r = noiseRange(id);
                if (r.lo <= r.hi) return false;
                const double x = (cMinX_ + cell_ % nX_) * cxz_, z = (cMinZ_ + cell_ / nX_) * cxz_, y = (cMinY_ + y_) * cy_;
                g_.noises[static_cast<std::size_t>(n.i0)]->range(x * n.d0, (x + cxz_ - 1) * n.d0, y * n.d1, (y + cy_ - 1) * n.d1, z * n.d0, (z + cxz_ - 1) * n.d0, r.lo, r.hi);
                return true;
            }
            case Op::Interpolated: {
                const std::size_t q = interpOf(id);
                Corners& c = sc_.corners[q];
                if (all(c, c.exact)) return false;
                auto& want = lazy_ && q == 0 && (numbers_ >> y_ & 1u) == 0 && !all(c, c.sign) ? c.wantSign : c.wantExact;
                for (const int col : at_) want[static_cast<std::size_t>(col)] |= c.corners << y_ * rowsACell_;
                return true;
            }
            case Op::Min:
                if (of(n.b).lo > of(n.a).hi || (signs && of(n.b).lo > 0.0f)) return ask(n.a, signs);
                if (of(n.a).lo > of(n.b).hi || (signs && of(n.a).lo > 0.0f)) return ask(n.b, signs);
                return ask(n.a, signs) || ask(n.b, signs);
            case Op::Max:
                if (of(n.b).hi < of(n.a).lo) return ask(n.a, false);
                if (of(n.a).hi < of(n.b).lo) return ask(n.b, false);
                return ask(n.a, false) || ask(n.b, false);
            case Op::RangeChoice: {
                const Range x = of(n.a);
                if (x.lo >= n.f0 && x.hi < n.f1) return ask(n.b, false);
                if (x.hi < n.f0 || x.lo >= n.f1) return ask(n.c, false);
                return ask(n.a, false) || ask(n.b, false) || ask(n.c, false);
            }
            case Op::Lerp:
                if (const int side = sideOf(of(n.a)); side != 0) return ask(side < 0 ? n.b : n.c, false);
                return ask(n.a, false) || ask(n.b, false) || ask(n.c, false);
            case Op::Squeeze:
            case Op::MulC:
            case Op::AddC: return ask(n.a, signs && keepsSign(n));
            default: {
                bool any = false;
                forEachChild(g_, n, [&](int c) { any = any || ask(c, false); });
                return any;
            }
        }
    }

    // A blend that is all its first side in the cell (-1), or all its second (1).
    static int sideOf(Range by) { return by.lo == 0.0f && by.hi == 0.0f ? -1 : by.lo == 1.0f && by.hi == 1.0f ? 1 : 0; }

    // Works out the corners asked for, a column at a time.
    void answer() {
        for (int col = 0; col < sizeX_ * sizeZ_; ++col) {
            const auto at = static_cast<std::size_t>(col);
            bool placed = false;
            for (std::size_t q = 0; q < plan_.interps.size(); ++q) {
                Corners& c = sc_.corners[q];
                const Rows exact = c.wantExact[at] & ~c.exact[at], sign = c.wantSign[at] & ~c.sign[at] & ~exact;
                c.wantExact[at] = c.wantSign[at] = 0;
                if ((exact | sign) == 0) continue;
                if (!placed) sc_.columns->column((cMinX_ + col % sizeX_) * cxz_, (cMinZ_ + col / sizeX_) * cxz_, col);
                placed = true;
                const int input = node(plan_.interps[q]).a;
                float* const values = c.values[at].data();
                Rows rest = exact;
                if (sign != 0) {
                    const Rows high = sign & from(want_.emptyFrom, fine_);
                    const Rows under = sc_.columns->prove(input, high, -1.0e-4f, false);
                    const Rows over = sc_.columns->prove(input, sign & ~under, 1.0e-4f, true);
                    forRows(under, [&](int r) { values[r] = -kSolid; });
                    forRows(over, [&](int r) { values[r] = kSolid; });
                    c.under[at] |= under, c.over[at] |= over;
                    rest |= sign & ~under & ~over;
                }
                if (rest != 0) {
                    const float* const v = sc_.columns->exact(input, rest);
                    forRows(rest, [&](int r) { values[r] = v[r]; });
                    c.over[at] |= where(rest, [&](int r) { return v[r] > 0.0f; }), c.under[at] |= where(rest, [&](int r) { return v[r] < 0.0f; });
                }
                c.exact[at] |= rest;
                c.sign[at] |= exact | sign;
            }
        }
    }
    // Those of the slice's rows (or cells, as `step` is) that begin at or over a block's height.
    [[nodiscard]] Rows from(int y, int step) const {
        if (y == std::numeric_limits<int>::max()) return 0;
        const int r = std::max(0, floorDiv(y - v_.minY + step - 1, step));
        return r >= 64 ? 0 : ~(bit(r) - 1);
    }

    [[nodiscard]] EdgeColumns::Key keyOf(std::size_t q, int col) const {
        return {static_cast<std::uint32_t>(g_.id), plan_.interps[q], (cMinX_ + col % sizeX_) * cxz_, (cMinZ_ + col / sizeX_) * cxz_, cMinY_};
    }
    [[nodiscard]] bool onEdge(int col) const {
        const int x = col % sizeX_, z = col / sizeX_;
        return x == 0 || z == 0 || x == sizeX_ - 1 || z == sizeZ_ - 1;
    }
    void takeEdges() {
        const EdgeColumns& edges = edgeColumns();
        for (std::size_t q = 0; q < plan_.interps.size(); ++q) {
            Corners& c = sc_.corners[q];
            for (int col = 0; col < sizeX_ * sizeZ_; ++col) {
                const auto at = static_cast<std::size_t>(col);
                c.taken[at] = c.takenSigns[at] = 0;
                const EdgeColumns::Entry* const e = onEdge(col) ? edges.find(keyOf(q, col)) : nullptr;
                if (e == nullptr) continue;
                std::copy_n(EdgeColumns::values(e), e->count, c.values[at].data());
                c.exact[at] = EdgeColumns::rowsOf(e->exact), c.sign[at] = EdgeColumns::rowsOf(e->sign);
                c.over[at] = EdgeColumns::rowsOf(e->over), c.under[at] = EdgeColumns::rowsOf(e->under);
                c.taken[at] = c.exact[at], c.takenSigns[at] = c.sign[at];
            }
        }
    }
    void giveEdges() {
        EdgeColumns& edges = edgeColumns();
        for (std::size_t q = 0; q < plan_.interps.size(); ++q) {
            const Corners& c = sc_.corners[q];
            for (int col = 0; col < sizeX_ * sizeZ_; ++col) {
                const auto at = static_cast<std::size_t>(col);
                if (!onEdge(col) || (c.exact[at] == c.taken[at] && c.sign[at] == c.takenSigns[at])) continue;  // (nothing new)
                edges.put({keyOf(q, col), 64 - std::countl_zero(c.sign[at]), EdgeColumns::halves(c.exact[at]), EdgeColumns::halves(c.sign[at]), EdgeColumns::halves(c.over[at]), EdgeColumns::halves(c.under[at])}, c.values[at].data());
            }
        }
    }

    // ---- the blocks of the cells left
    // The node at the cell's blocks: y fastest, then x, then z, cxz_ * cxz_ columns. The step is 0 for one value everywhere.
    struct Blocks {
        const float* p;
        int s;
        float operator[](int i) const { return p[i * s]; }
    };
    Blocks blocksOf(int id, bool signs) {
        const Node& n = node(id);
        if (n.op == Op::Constant) return {&n.f0, 0};
        const std::size_t at = slot(id);
        const auto of = [&](int child) { return node(child).op == Op::Constant ? Range{node(child).f0, node(child).f0} : sc_.ranges[slot(child)]; };
        // Where the ranges say which side it is, it is that side.
        if (n.op == Op::Min) {
            if (of(n.b).lo > of(n.a).hi || (signs && of(n.b).lo > 0.0f)) return blocksOf(n.a, signs);
            if (of(n.a).lo > of(n.b).hi || (signs && of(n.a).lo > 0.0f)) return blocksOf(n.b, signs);
        } else if (n.op == Op::Max) {
            if (of(n.b).hi < of(n.a).lo) return blocksOf(n.a, false);
            if (of(n.a).hi < of(n.b).lo) return blocksOf(n.b, false);
        } else if (n.op == Op::RangeChoice) {
            const Range x = of(n.a);
            if (x.lo >= n.f0 && x.hi < n.f1) return blocksOf(n.b, false);
            if (x.hi < n.f0 || x.lo >= n.f1) return blocksOf(n.c, false);
        } else if (n.op == Op::Lerp) {
            if (const int side = sideOf(of(n.a)); side != 0) return blocksOf(side < 0 ? n.b : n.c, false);
        }
        float* const o = &sc_.blocks[at * kCellBlocks];
        constexpr std::uint8_t kSigns = 1, kExact = 2;
        if (sc_.done[at] >= (signs ? kSigns : kExact)) return {o, 1};
        const int count = cxz_ * cxz_ * cy_;
        const auto one = [&](auto f) {
            const Blocks a = blocksOf(n.a, signs);
            for (int i = 0; i < count; ++i) o[i] = f(a[i]);
        };
        const auto two = [&](auto f) {
            const Blocks a = blocksOf(n.a, signs), b = blocksOf(n.b, signs);
            for (int i = 0; i < count; ++i) o[i] = f(a[i], b[i]);
        };
        signs = signs && (n.op == Op::Min || keepsSign(n));  // (as in ask())
        if (n.op == Op::Interpolated) {
            fill(sc_.corners[interpOf(id)], n, o);
        } else if (n.axes == kAxisY) {
            const float* const v = &sc_.heights[at * static_cast<std::size_t>(v_.sizeY) + static_cast<std::size_t>(y_ * cy_)];
            for (int i = 0; i < cxz_ * cxz_; ++i) std::copy_n(v, cy_, o + i * cy_);
        } else if (isBlockNoise(n)) {
            fillNoise(n, o);
        } else if (isFlat(n)) {
            const float* const v = &sc_.flats[at * static_cast<std::size_t>(v_.sizeX) * static_cast<std::size_t>(v_.sizeZ)];
            const int x0 = (cMinX_ + cell_ % nX_) * cxz_ - v_.minX, z0 = (cMinZ_ + cell_ / nX_) * cxz_ - v_.minZ;
            for (int z = std::max(0, z0); z < std::min(z0 + cxz_, v_.sizeZ); ++z) {
                for (int x = std::max(0, x0); x < std::min(x0 + cxz_, v_.sizeX); ++x) std::fill_n(o + (x - x0 + cxz_ * (z - z0)) * cy_, cy_, v[x + v_.sizeX * z]);
            }
        } else {
            switch (n.op) {
                case Op::Add: two([](float a, float b) { return a + b; }); break;
                case Op::Sub: two([](float a, float b) { return a - b; }); break;
                case Op::Mul: two([](float a, float b) { return a * b; }); break;
                case Op::Min: two([](float a, float b) { return jmin(a, b); }); break;
                case Op::Max: two([](float a, float b) { return jmax(a, b); }); break;
                case Op::AddC: { const float c = n.f0; one([c](float a) { return a + c; }); break; }
                case Op::SubCL: { const float c = n.f0; one([c](float a) { return c - a; }); break; }
                case Op::MulC: { const float c = n.f0; one([c](float a) { return a * c; }); break; }
                case Op::MinC: { const float c = n.f0; one([c](float a) { return jmin(a, c); }); break; }
                case Op::MaxC: { const float c = n.f0; one([c](float a) { return jmax(a, c); }); break; }
                case Op::Abs: one([](float x) { return std::fabs(x); }); break;
                case Op::Negate: one([](float x) { return -x; }); break;
                case Op::Square: one([](float x) { return x * x; }); break;
                case Op::Cube: one([](float x) { return x * x * x; }); break;
                case Op::HalfNegative: one([](float x) { return x > 0.0f ? x : x * 0.5f; }); break;
                case Op::QuarterNegative: one([](float x) { return x > 0.0f ? x : x * 0.25f; }); break;
                case Op::Lerp: {
                    const Blocks t = blocksOf(n.a, false), a = blocksOf(n.b, false), b = blocksOf(n.c, false);
                    for (int i = 0; i < count; ++i) o[i] = t[i] == 0.0f ? a[i] : t[i] == 1.0f ? b[i] : lerpf(t[i], a[i], b[i]);
                    break;
                }
                case Op::Squeeze:
                    one([](float x) {
                        const float c = clampf(x, -1.0f, 1.0f);
                        return c / 2.0f - (c * c * c) / 24.0f;
                    });
                    break;
                case Op::Clamp: { const float lo = n.f0, hi = n.f1; one([lo, hi](float x) { return clampf(x, lo, hi); }); break; }
                default: {  // RangeChoice (describeCells lets no other through)
                    const float lo = n.f0, hi = n.f1;
                    const Blocks x = blocksOf(n.a, false), in = blocksOf(n.b, false), outside = blocksOf(n.c, false);
                    for (int i = 0; i < count; ++i) o[i] = x[i] >= lo && x[i] < hi ? in[i] : outside[i];
                    break;
                }
            }
        }
        sc_.done[at] = signs ? kSigns : kExact;
        return {o, 1};
    }

    // The interpolated values of the cell, as density.cpp's interpColumn has them: by weights in x, then in z, then up the column by a slope.
    void fill(const Corners& c, const Node& n, float* o) const {
        const int cy = n.i1;
        for (int k = 0; k < rowsACell_; k += c.stride, o += cy) {
            const auto bottom = static_cast<std::size_t>(y_ * rowsACell_ + k), top = bottom + static_cast<std::size_t>(c.stride);
            const float *const c00 = c.values[static_cast<std::size_t>(at_[0])].data(), *const c10 = c.values[static_cast<std::size_t>(at_[1])].data();
            const float *const c01 = c.values[static_cast<std::size_t>(at_[2])].data(), *const c11 = c.values[static_cast<std::size_t>(at_[3])].data();
            for (int x = 0; x < cxz_; ++x) {
                const float tx = static_cast<float>(x) * n.f0;
                const float a0 = weigh(tx, c00[bottom], c10[bottom]), a1 = weigh(tx, c01[bottom], c11[bottom]), b0 = weigh(tx, c00[top], c10[top]), b1 = weigh(tx, c01[top], c11[top]);
                for (int z = 0; z < cxz_; ++z) {
                    const float tz = static_cast<float>(z) * n.f0;
                    const float low = weigh(tz, a0, a1), high = weigh(tz, b0, b1);
                    const float step = (high - low) * n.f1;
                    float* to = o + (x + cxz_ * z) * cy_;
                    float at = 0.0f;
                    for (int y = 0; y < cy; ++y, at += 1.0f) *to++ = low + step * at;
                }
            }
        }
    }

    // A noise at every block of the cell: a layer at a time, and of it a column.
    void fillNoise(const Node& n, float* o) const {
        const NormalNoise& noise = *g_.noises[static_cast<std::size_t>(n.i0)];
        std::fill_n(o, cxz_ * cxz_ * cy_, 0.0f);
        const int x0 = (cMinX_ + cell_ % nX_) * cxz_, z0 = (cMinZ_ + cell_ / nX_) * cxz_, y0 = (cMinY_ + y_) * cy_;
        std::array<PerlinNoise::Height, 64> heights;
        for (std::size_t l = 0; l < noise.layerCount(); ++l) {
            const PerlinNoise& layer = noise.layerNoise(l);
            const double f = noise.layerFrequency(l);
            for (int y = 0; y < cy_; ++y) heights[static_cast<std::size_t>(y)] = layer.height(static_cast<double>(y0 + y) * n.d1 * f);
            for (int z = 0; z < cxz_; ++z) {
                for (int x = 0; x < cxz_; ++x) {
                    layer.addRows(layer.column(static_cast<double>(x0 + x) * n.d0 * f, static_cast<double>(z0 + z) * n.d0 * f), heights.data(), bit(cy_) - 1, noise.layerAmplitude(l),
                                  o + (x + cxz_ * z) * cy_);
                }
            }
        }
    }

    void write(float* out, const std::array<Rows, static_cast<std::size_t>(kColumns)>& ready, const std::array<Rows, static_cast<std::size_t>(kColumns)>& solid,
               const std::array<Rows, static_cast<std::size_t>(kColumns)>& empty) {
        if (want_.cells != nullptr) {
            want_.cells->known = true, want_.cells->nX = nX_;
            want_.cells->shiftXz = std::countr_zero(static_cast<unsigned>(cxz_)), want_.cells->shiftY = std::countr_zero(static_cast<unsigned>(cy_));
            for (int c = 0; c < nX_ * nZ_; ++c) {
                const auto at = static_cast<std::size_t>(c);
                if (slice_ == 0) want_.cells->solid[at] = want_.cells->empty[at] = 0;
                want_.cells->solid[at] |= solid[at] << from_ / cy_, want_.cells->empty[at] |= empty[at] << from_ / cy_;
            }
        }
        for (int c = 0; c < nX_ * nZ_; ++c) {
            const auto at = static_cast<std::size_t>(c);
            const int x0 = (cMinX_ + c % nX_) * cxz_, z0 = (cMinZ_ + c / nX_) * cxz_;  // (the volume may begin or end inside a cell)
            const int fromX = std::max(x0, v_.minX), toX = std::min(x0 + cxz_ - 1, v_.maxX()), fromZ = std::max(z0, v_.minZ), toZ = std::min(z0 + cxz_ - 1, v_.maxZ());
            forRows(ready[at], [&](int y) {
                enter(c, y);
                (void)settle();
                std::fill_n(sc_.done.data(), plan_.region.size(), std::uint8_t{0});
                const Blocks b = blocksOf(plan_.root, want_.solidSigns && (numbers_ & bit(y)) == 0);
                for (int z = fromZ; z <= toZ; ++z) {
                    for (int x = fromX; x <= toX; ++x) {
                        float* const to = out + all_.index(x - v_.minX, from_ + y * cy_, z - v_.minZ);
                        const int from = (x - x0 + cxz_ * (z - z0)) * cy_;
                        for (int i = 0; i < cy_; ++i) to[i] = b[from + i];
                    }
                }
            });
            if (want_.cells != nullptr) continue;
            for (const bool full : {true, false}) {
                forRows((full ? solid : empty)[at], [&](int y) {
                    for (int z = fromZ; z <= toZ; ++z) {
                        for (int x = fromX; x <= toX; ++x) std::fill_n(out + all_.index(x - v_.minX, from_ + y * cy_, z - v_.minZ), cy_, full ? 1.0f : -1.0f);
                    }
                });
            }
        }
    }

    const GraphData& g_;
    const RootPlan& plan_;
    const DensityVolume &v_, &all_;
    const DensityWant& want_;
    CellScratch& sc_;
    int slice_ = 0, from_ = 0;
    bool lazy_ = false, shares_ = false;
    Rows numbers_ = 0;                                          // the layers of cells whose every value is wanted
    int fine_ = 0, rowsACell_ = 1;                              // the height of the least of the nodes' cells: a corner's row; how many the cell looked at has
    int cxz_ = 0, cy_ = 0, cMinX_ = 0, cMinY_ = 0, cMinZ_ = 0;  // a cell's size in blocks; the first cell
    int nX_ = 0, nY_ = 0, nZ_ = 0, sizeX_ = 0, sizeZ_ = 0;      // cells; corner columns
    std::array<int, 4> at_{};
    int y_ = 0, cell_ = 0;
};

bool rules(const GraphData& g, const RootPlan& plan, int id) {
    const Node& n = g.nodes[static_cast<std::size_t>(id)];
    switch (n.op) {
        case Op::Interpolated: return id == plan.interps[0];
        case Op::Min: return rules(g, plan, n.a) || rules(g, plan, n.b);
        default: return keepsSign(n) && rules(g, plan, n.a);
    }
}

}  // namespace

namespace {
bool cellOp(Op op) {
    switch (op) {
        case Op::Add: case Op::Sub: case Op::Mul: case Op::Min: case Op::Max: case Op::AddC: case Op::SubCL: case Op::MulC: case Op::MinC: case Op::MaxC:
        case Op::Abs: case Op::Negate: case Op::Squeeze: case Op::Clamp: case Op::RangeChoice: case Op::Lerp: case Op::Square: case Op::Cube: case Op::HalfNegative:
        case Op::QuarterNegative: return true;
        default: return false;
    }
}
}  // namespace

bool splitCells(const GraphData& g, std::int32_t root, RootPlan& plan) {
    std::vector<char> seen(g.nodes.size(), 0);
    const auto visit = [&](auto&& self, std::int32_t id) -> bool {
        if (seen[static_cast<std::size_t>(id)]) return true;
        seen[static_cast<std::size_t>(id)] = 1;
        const Node& n = g.nodes[static_cast<std::size_t>(id)];
        if (n.op == Op::Constant) return true;
        bool fine = true;
        if (n.op == Op::Interpolated) {
            plan.interps.push_back(id);
        } else if (isBlockNoise(n)) {
            plan.noises = true;
        } else if (n.axes != kAxisY && !isFlat(n)) {
            if (!cellOp(n.op)) return false;
            forEachChild(g, n, [&](int c) { fine = fine && self(self, c); });
        }
        plan.region.push_back(id);
        return fine;
    };
    if (!visit(visit, root) || !plan.noises) return false;
    plan.root = root;
    plan.slotOf.assign(g.nodes.size(), -1);
    for (const std::int32_t id : plan.region) plan.slotOf[static_cast<std::size_t>(id)] = plan.slotCount++;
    return true;
}

void describeCells(GraphData& g, RootPlan& plan) {
    plan.cells = plan.groundRules = plan.flats = false;
    if ((plan.interps.empty() && !plan.noises) || plan.interps.size() > 16) return;
    int most = 0, least = std::numeric_limits<int>::max();
    plan.cellWidth = plan.interps.empty() ? 4 : g.nodes[static_cast<std::size_t>(plan.interps[0])].i0;
    for (const std::int32_t id : plan.interps) {  // (their cells may differ in height: the tallest is what is settled, the lowest gives the corners' rows)
        const Node& n = g.nodes[static_cast<std::size_t>(id)];
        if (n.i0 != plan.cellWidth || n.i1 <= 1 || !std::has_single_bit(static_cast<unsigned>(n.i0)) || !std::has_single_bit(static_cast<unsigned>(n.i1))) return;
        most = std::max(most, n.i1), least = std::min(least, n.i1);
    }
    if (plan.noises && plan.cellWidth <= 4) most = std::max(most, 8), least = std::min(least, most);
    for (const std::int32_t id : plan.region) {
        const Node& n = g.nodes[static_cast<std::size_t>(id)];
        if (n.op == Op::Interpolated || n.axes == kAxisY || (plan.noises && isBlockNoise(n))) continue;
        if (isFlat(n)) {
            plan.flats = true;
            continue;
        }
        if ((!plan.noises && !isElementwise(n)) || !cellOp(n.op)) return;
    }
    plan.cells = true;
    plan.cellHeight = most, plan.rowHeight = least;
    plan.groundRules = !plan.interps.empty() && rules(g, plan, plan.root);
}

bool runCells(const GraphData& g, const RootPlan& plan, DensityEvaluator& ev, const DensityVolume& v, float* out, const DensityWant& want) {
    if (!plan.cells || v.stepX != 1 || v.stepY != 1 || v.stepZ != 1) return false;
    const int cy = plan.cellHeight;
    if (floorMod(v.minY, cy) != 0 || v.sizeY % cy != 0) return false;
    // A volume with more rows than a number has bits is made in slices, one over the other.
    const int layers = v.sizeY / cy, most = (kRows - 1) / (cy / plan.rowHeight), slices = (layers + most - 1) / most;
    if (slices > kSlices) return false;
    DensityWant wanted = want;
    if (layers > 64) wanted.cells = nullptr;  // (more than it has room for: all the values are written)
    const int each = (layers + slices - 1) / slices;
    CellScratch& scratch = cellScratch(g);
    for (int s = 0; s < slices; ++s) {
        DensityVolume slice = v;
        slice.minY = v.minY + s * each * cy;
        slice.sizeY = std::min(each, layers - s * each) * cy;
        CellRun run(g, plan, slice, v, s, s * each * cy, wanted, scratch);
        if (!run.fits()) return false;  // (by the first slice, or not at all)
        run.run(ev, out);
    }
    return true;
}

void columnOf(const GraphData& g, DensityEvaluator& ev, const std::int32_t* nodes, int nodeCount, int x, int z, int bottom, int step, int count, float* out) {
    ColumnEvaluator& columns = *cellScratch(g).columns;
    columns.volume();
    for (int set = 0, from = 0; from < count; ++set, from += kRows) {
        const int rows = std::min(kRows, count - from);
        columns.start(ev, kSlices + set % (kHeightSets - kSlices), bottom + from * step, step);
        columns.column(x, z, 0);
        for (int i = 0; i < nodeCount; ++i) std::copy_n(columns.exact(nodes[i], bit(rows) - 1), rows, out + i * count + from);
    }
}

}  // namespace falcon::worldgen::detail
