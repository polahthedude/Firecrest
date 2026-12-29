#pragma once

// The compiled form of a density-function graph (shared by the builder and the evaluators). Private to src/worldgen.

#include "falcon/worldgen/density.hpp"
#include "falcon/worldgen/java_math.hpp"
#include "falcon/worldgen/legacy_noise.hpp"
#include "falcon/worldgen/noise.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace falcon::worldgen {
struct EvaluatorAccess {
    static float eval(DensityEvaluator& e, int node) { return e.eval(node); }
};
}  // namespace falcon::worldgen

namespace falcon::worldgen::detail {

enum class Op : std::uint8_t {
    Constant,
    // two operands (a, b): the game's compile-time specialisation for a constant operand gives the *C forms
    Add, Sub, Mul, Div, Min, Max,
    AddC,    // a + f0           (add either side; sub with a constant right side is AddC with -c)
    SubCL,   // f0 - a           (sub with a constant LEFT side)
    MulC,    // a * f0           (mul either side; div with a constant right side is MulC with 1.0f / c)
    DivCL,   // f0 / a           (div with a constant left side)
    MinC, MaxC,
    Abs, Square, Cube, HalfNegative, QuarterNegative, Squeeze, Negate,
    Sqrt, Log, Sign,  // (these, Pow, Round and Warp are in no file of the game's own: only data packs have them)
    Pow,              // a = base, b = exponent
    Round,            // a, b = the multiple to round to, i0 = how (0 floor, 1 round, 2 ceil, 3 truncate)
    Warp,             // a, b, c = how far to move x, y, z, i0 = the input, asked for there
    Clamp,           // a, f0 = min, f1 = max
    Lerp,            // a = alpha, b = first, c = second
    RangeChoice,     // a = input, b = when in range, c = when out of range, f0 = min inclusive, f1 = max exclusive
    IntervalSelect,  // a = input, i0 = first threshold, i1 = threshold count N, i2 = first function in `extra`, i3 = N + 1
    Gradient,        // i0 = axis (0 x, 1 y, 2 z), i1 = from coordinate, i2/i3 = min/max coordinate, f0 = from value, f1 = factor,
                     // d0 = what is beyond them (0 the nearest end, 1 it all again, 2 it all again, turned round)
    Noise,           // i0 = noise slot, i1 = mode (0 plain, 1 shifted xz, 2 shifted xyz), d0 = xz scale, d1 = y scale,
                     // a/b/c = shift x/y/z (-1 when absent)
    ShiftA, ShiftB, Shift,  // i0 = noise slot
    BlendedNoise,    // i0 = slot in GraphData::blended
    Spline,          // i0 = root multipoint, i2 = first coordinate node in `extra`, i3 = count
    FindTopSurface,  // a = density, b = upper bound, i0 = lower bound, i1 = cell height
    Interpolated,    // a = input, i0 = cell size xz, i1 = cell size y, f0 = 1 / cell xz, f1 = 1 / cell y
    DistanceToPoint, // the End's island: i0 = metric (0 euclidean, 1 manhattan, 2 chebyshev), d0, d1, f0 = the point's x, y, z
    Slice,           // a = input, i0 = axis, i1 = coordinate: the input as it is at that coordinate of the axis
    EndOuterIslands, // i0 = slot in GraphData::simplex: the small islands out beyond the main one (EndIslandDensityFunction)
};

struct Node {
    Op op = Op::Constant;
    std::uint8_t axes = 0;     // DensityAxis bits
    bool memo = false;         // value memoised per position in point evaluation
    bool hasInterp = false;    // an Interpolated node is this node or below it
    std::int32_t a = -1, b = -1, c = -1;
    std::int32_t i0 = 0, i1 = 0, i2 = 0, i3 = 0;
    float f0 = 0.0f, f1 = 0.0f;
    double d0 = 0.0, d1 = 0.0;
};

struct SplineMulti {
    std::int32_t coordNode;
    std::int32_t firstPoint;
    std::int32_t count;
};
struct SplinePoint {
    float location;
    float derivative;
    float constant;   // the value when `sub` < 0
    std::int32_t sub; // index of a nested SplineMulti, or -1
};

// What a node can come to, from what is known of the nodes under it. Every step is worked out with the float operation the node itself uses: rounding never
// turns two results round, so the ends stay outside whatever the node gives.
struct Range {
    float lo = -std::numeric_limits<float>::infinity(), hi = std::numeric_limits<float>::infinity();
};

// How a function is evaluated over a volume: the nodes above the `interpolated` nodes (the "region") are computed
// column by column in small buffers; everything below an `interpolated` node is evaluated at its corner points.
struct RootPlan {
    std::int32_t root = -1;
    std::vector<std::int32_t> region;   // post-order; constants are not listed (they are operands)
    std::vector<std::int32_t> slotOf;   // node id -> buffer slot (-1: none)
    std::int32_t slotCount = 0;
    std::vector<std::int32_t> interps;  // Interpolated nodes of the region
    bool cells = false;                 // it can be made cell by cell (density_cells.cpp)
    bool flats = false;                 // and has leaves that do not hang on y
    bool noises = false;                // and has noises asked at every block (then `region` goes on down to them)
    int cellWidth = 0;
    int cellHeight = 0, rowHeight = 0;  // the tallest and the lowest of the interpolated nodes' cells
    bool wide = false;                  // the region goes on below the `interpolated` nodes' neighbours, to the noises themselves (splitsWide)
    bool groundRules = false;           // the root is above 0 only where interps[0] is, and does not hang on how far above 0 that is
};

struct GraphData {
    std::uint64_t id = 0;
    std::shared_ptr<const RandomState> state;  // owns the NormalNoise instances
    std::vector<Node> nodes;
    std::vector<const NormalNoise*> noises;
    std::vector<std::unique_ptr<BlendedNoise>> blended;
    std::vector<std::unique_ptr<SimplexNoise>> simplex;
    std::vector<SplineMulti> multis;
    std::vector<SplinePoint> points;
    std::vector<float> thresholds;
    std::vector<std::int32_t> extra;  // interval_select functions, spline coordinate nodes
    std::vector<RootPlan> plans;
    std::vector<RootPlan> widePlans;       // by plan: the same function noise by noise, for one that asks for several at every block (root -1: none)
    std::vector<RootPlan> cellPlans;       // by plan: the same function with its noises as leaves, where it is made by cells only that way (root -1: none)
    std::vector<std::int32_t> planOfNode;  // node id -> index into plans (-1: not a root)
    std::vector<Range> ranges;             // by node: what it can come to anywhere
    std::vector<std::int32_t> costs;       // by node: the noise layers under it that hang on y (0: it costs next to nothing in a column)
};

// A node above an `interpolated` node whose value is combined elementwise from its children's columns. Everything
// else in a plan's region (Interpolated itself, subtrees without one, and the few nodes that cannot combine child
// buffers) is a "leaf": evaluated per position (an Interpolated one from its corner grid).
[[nodiscard]] inline bool isElementwise(const Node& n) {
    return n.hasInterp && n.op != Op::Interpolated && n.op != Op::FindTopSurface && n.op != Op::Noise && n.op != Op::Warp;
}

// In a wide plan these are combined from columns too where no `interpolated` node is below them. (Not the choices: they leave one side out.)
[[nodiscard]] inline bool splitsWide(const Node& n) {
    if (n.hasInterp || (n.axes & kAxisY) == 0 || n.axes == kAxisY) return false;
    switch (n.op) {
        case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Min: case Op::Max: case Op::AddC: case Op::SubCL: case Op::MulC: case Op::DivCL: case Op::MinC:
        case Op::MaxC: case Op::Abs: case Op::Square: case Op::Cube: case Op::HalfNegative: case Op::QuarterNegative: case Op::Squeeze: case Op::Negate: case Op::Sqrt:
        case Op::Log: case Op::Sign: case Op::Pow: case Op::Round: case Op::Clamp: return true;
        default: return false;
    }
}

// Calls f(childNodeId) for every child edge of n (a spline's coordinates are listed once per reference).
template <class F>
void forEachChild(const GraphData& g, const Node& n, F&& f) {
    switch (n.op) {
        case Op::Constant:
        case Op::Gradient:
        case Op::ShiftA:
        case Op::ShiftB:
        case Op::Shift:
        case Op::BlendedNoise:
        case Op::DistanceToPoint:
        case Op::EndOuterIslands:
            break;
        case Op::Noise:
            if (n.a >= 0) f(n.a);
            if (n.b >= 0) f(n.b);
            if (n.c >= 0) f(n.c);
            break;
        case Op::Add: case Op::Sub: case Op::Mul: case Op::Div: case Op::Min: case Op::Max:
        case Op::Pow:
        case Op::Round:
        case Op::FindTopSurface:
            f(n.a);
            f(n.b);
            break;
        case Op::Lerp:
        case Op::RangeChoice:
            f(n.a);
            f(n.b);
            f(n.c);
            break;
        case Op::Warp:
            f(n.a);
            f(n.b);
            f(n.c);
            f(n.i0);
            break;
        case Op::IntervalSelect:
            f(n.a);
            for (int i = 0; i < n.i3; ++i) f(g.extra[static_cast<std::size_t>(n.i2 + i)]);
            break;
        case Op::Spline:
            for (int i = 0; i < n.i3; ++i) f(g.extra[static_cast<std::size_t>(n.i2 + i)]);
            break;
        default:  // one operand
            f(n.a);
            break;
    }
}

// GradientFunction: its value at a coordinate of its axis.
[[nodiscard]] inline float gradientAt(const Node& n, int c) {
    if (n.d0 == 0.0) return n.f0 + static_cast<float>((c < n.i2 ? n.i2 : c > n.i3 ? n.i3 : c) - n.i1) * n.f1;
    const std::int64_t range = static_cast<std::int64_t>(n.i1 == n.i2 ? n.i3 : n.i2) - n.i1, d = static_cast<std::int64_t>(c) - n.i1;
    const std::int64_t times = d / range - (d % range != 0 && (d < 0) != (range < 0) ? 1 : 0), in = d - times * range;
    return n.f0 + static_cast<float>(n.d0 == 2.0 && (times & 1) != 0 ? range - in : in) * n.f1;
}

// UnaryFunction's square root, logarithm and sign.
[[nodiscard]] inline float unaryValue(Op op, float x) {
    if (op == Op::Sqrt) return std::sqrt(x);
    if (op == Op::Log) return static_cast<float>(std::log(static_cast<double>(x)));
    return x > 0.0f ? 1.0f : x < 0.0f ? -1.0f : x;  // (Math.signum: 0 and NaN stay as they are)
}

[[nodiscard]] inline float powValue(float base, float exponent) { return static_cast<float>(std::pow(static_cast<double>(base), static_cast<double>(exponent))); }

// RoundFunction
[[nodiscard]] inline float roundValue(int how, float x, float multiple) {
    if (multiple == 0.0f) return x;
    const double q = static_cast<double>(x / multiple);
    const float whole = how == 0   ? static_cast<float>(std::floor(q))
                        : how == 1 ? static_cast<float>(javaD2I(std::floor(q + 0.5)))  // Math.round(float)
                        : how == 2 ? static_cast<float>(std::ceil(q))
                                   : static_cast<float>(std::trunc(q));
    return whole * multiple;
}

constexpr float kInf = std::numeric_limits<float>::infinity();
// The range of a node, given its children's (`of(child)`). An `interpolated` node's is its input's corners', whose signs it keeps (interpolatedRange).
[[nodiscard]] Range interpolatedRange(Range corners);
template <class F>
[[nodiscard]] Range rangeOf(const GraphData& g, const Node& n, F&& of) {
    const auto sane = [](float lo, float hi) { return lo <= hi ? Range{lo, hi} : Range{}; };  // (a NaN: nothing is known)
    const auto either = [](Range a, Range b) { return Range{std::min(a.lo, b.lo), std::max(a.hi, b.hi)}; };
    const auto square = [](Range a) {
        const float l = a.lo * a.lo, h = a.hi * a.hi;
        return Range{a.lo <= 0.0f && a.hi >= 0.0f ? 0.0f : std::min(l, h), std::max(l, h)};
    };
    switch (n.op) {
        case Op::Constant: return {n.f0, n.f0};
        case Op::Gradient: {
            const float a = n.f0 + static_cast<float>(n.i2 - n.i1) * n.f1, b = n.f0 + static_cast<float>(n.i3 - n.i1) * n.f1;
            return {std::min(a, b), std::max(a, b)};
        }
        case Op::Noise: {
            const float b = g.noises[static_cast<std::size_t>(n.i0)]->bound();
            return {-b, b};
        }
        case Op::BlendedNoise: {
            const float b = g.blended[static_cast<std::size_t>(n.i0)]->bound();
            return {-b, b};
        }
        case Op::Add: { const Range a = of(n.a), b = of(n.b); return sane(a.lo + b.lo, a.hi + b.hi); }
        case Op::Sub: { const Range a = of(n.a), b = of(n.b); return sane(a.lo - b.hi, a.hi - b.lo); }
        case Op::Mul: {
            const Range a = of(n.a), b = of(n.b);
            const float p[4] = {a.lo * b.lo, a.lo * b.hi, a.hi * b.lo, a.hi * b.hi};
            for (const float x : p)
                if (x != x) return {};
            return {std::min(std::min(p[0], p[1]), std::min(p[2], p[3])), std::max(std::max(p[0], p[1]), std::max(p[2], p[3]))};
        }
        case Op::Min: { const Range a = of(n.a), b = of(n.b); return {std::min(a.lo, b.lo), std::min(a.hi, b.hi)}; }
        case Op::Max: { const Range a = of(n.a), b = of(n.b); return {std::max(a.lo, b.lo), std::max(a.hi, b.hi)}; }
        case Op::AddC: { const Range a = of(n.a); return sane(a.lo + n.f0, a.hi + n.f0); }
        case Op::SubCL: { const Range a = of(n.a); return sane(n.f0 - a.hi, n.f0 - a.lo); }
        case Op::MulC: { const Range a = of(n.a); return n.f0 >= 0.0f ? sane(a.lo * n.f0, a.hi * n.f0) : sane(a.hi * n.f0, a.lo * n.f0); }
        case Op::MinC: { const Range a = of(n.a); return {std::min(a.lo, n.f0), std::min(a.hi, n.f0)}; }
        case Op::MaxC: { const Range a = of(n.a); return {std::max(a.lo, n.f0), std::max(a.hi, n.f0)}; }
        case Op::Abs: { const Range a = of(n.a); return {a.lo > 0.0f ? a.lo : a.hi < 0.0f ? -a.hi : 0.0f, std::max(-a.lo, a.hi)}; }
        case Op::Square: return square(of(n.a));
        case Op::Cube: { const Range a = of(n.a); return sane(a.lo * a.lo * a.lo, a.hi * a.hi * a.hi); }
        case Op::HalfNegative: { const Range a = of(n.a); return {a.lo > 0.0f ? a.lo : a.lo * 0.5f, a.hi > 0.0f ? a.hi : a.hi * 0.5f}; }
        case Op::QuarterNegative: { const Range a = of(n.a); return {a.lo > 0.0f ? a.lo : a.lo * 0.25f, a.hi > 0.0f ? a.hi : a.hi * 0.25f}; }
        case Op::Squeeze: {  // c / 2 - c^3 / 24 with c in -1..1: between 0.45 and 0.5 of c, on its side of 0
            const Range a = of(n.a);
            const float lo = std::clamp(a.lo, -1.0f, 1.0f), hi = std::clamp(a.hi, -1.0f, 1.0f);
            return {lo * (lo > 0.0f ? 0.45f : 0.5f), hi * (hi > 0.0f ? 0.5f : 0.45f)};
        }
        case Op::Negate: { const Range a = of(n.a); return {-a.hi, -a.lo}; }
        case Op::Clamp: { const Range a = of(n.a); return {std::clamp(a.lo, n.f0, n.f1), std::clamp(a.hi, n.f0, n.f1)}; }
        case Op::Lerp: {
            const Range t = of(n.a), r = either(of(n.b), of(n.c));
            const float most = std::max(std::fabs(r.lo), std::fabs(r.hi));
            return t.lo >= 0.0f && t.hi <= 1.0f && most < kInf ? Range{r.lo - most * 1.0e-6f, r.hi + most * 1.0e-6f} : Range{};
        }
        case Op::RangeChoice: {
            const Range x = of(n.a);
            if (x.lo >= n.f0 && x.hi < n.f1) return of(n.b);
            if (x.hi < n.f0 || x.lo >= n.f1) return of(n.c);
            return either(of(n.b), of(n.c));
        }
        case Op::IntervalSelect: {
            Range r = of(g.extra[static_cast<std::size_t>(n.i2)]);
            for (int i = 1; i < n.i3; ++i) r = either(r, of(g.extra[static_cast<std::size_t>(n.i2 + i)]));
            return r;
        }
        case Op::Interpolated: return interpolatedRange(of(n.a));
        case Op::Sign: return {-1.0f, 1.0f};
        case Op::Warp: return of(n.i0);
        default: return {};
    }
}

// A spline (util.CubicSpline.Multipoint.sample) at one place; `coord(node)`: what a coordinate is there.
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

// The volume made cell by cell; false where it is not one for that (the caller has another way). density_cells.cpp
[[nodiscard]] bool runCells(const GraphData& g, const RootPlan& plan, DensityEvaluator& ev, const DensityVolume& v, float* out, const DensityWant& want);
// DensityGraph::sampleColumn for nodes.
void columnOf(const GraphData& g, DensityEvaluator& ev, const std::int32_t* nodes, int nodeCount, int x, int z, int bottom, int step, int count, float* out);
// A plan for a function whose leaves are noises asked at every block; false where it has none, or more than cells can be made of.
[[nodiscard]] bool splitCells(const GraphData& g, std::int32_t root, RootPlan& plan);
void describeCells(GraphData& g, RootPlan& plan);  // (fills in RootPlan::cells and groundRules)

}  // namespace falcon::worldgen::detail
