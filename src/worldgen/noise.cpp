#include "falcon/worldgen/noise.hpp"

#include "falcon/worldgen/java_math.hpp"

#include <array>
#include <bit>
#include <climits>
#include <cmath>
#include <utility>

namespace falcon::worldgen {

namespace {

// GradientNoise.GRADIENT, as floats (every entry has exactly two non-zero components).
constexpr float kGrad[16][3] = {{1, 1, 0}, {-1, 1, 0}, {1, -1, 0}, {-1, -1, 0}, {1, 0, 1}, {-1, 0, 1}, {1, 0, -1}, {-1, 0, -1},
                                {0, 1, 1}, {0, -1, 1}, {0, 1, -1}, {0, -1, -1}, {1, 1, 0}, {0, -1, 1}, {-1, 1, 0}, {0, -1, -1}};

constexpr double kHalfRoundOff = std::bit_cast<double>(0x416FFFFFFFFFFFFFull);  // Math.nextDown(16777216.0)
constexpr double kRoundOff = 33554432.0;                                         // 2^25

// GradientNoise.wrap (the Farlands are off).
[[nodiscard]] inline double wrapCoord(double d) {
    if (d >= -kHalfRoundOff && d < kHalfRoundOff) return d;
    return d - std::floor(d / kRoundOff + 0.5) * kRoundOff;
}

// Mth.smoothstep(float): t^3 * (t * (t * 6 - 15) + 10)
[[nodiscard]] inline float smoothstep(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

// A gradient times the distances to a cell's corner is a sum of two of them, each as it is or negated: the two are picked out of a table of
// the 12 there are (x, y, z; to the near side or the far one; as it is, negated), one addition for three products and two. The same number
// (at most the sign of a zero differs, and that goes in the first addition of whoever sums the layers).
// kPick[corner][hash]: the places of the two in it, corner = x side + 2 * y side + 4 * z side.
constexpr auto kPick = [] {
    std::array<std::array<std::array<std::uint8_t, 2>, 16>, 8> out{};
    for (std::size_t corner = 0; corner < 8; ++corner) {
        for (std::size_t h = 0; h < 16; ++h) {
            std::size_t n = 0;
            for (std::size_t axis = 0; axis < 3; ++axis) {
                if (kGrad[h][axis] == 0.0f) continue;
                out[corner][h][n++] = static_cast<std::uint8_t>(axis * 4 + ((corner >> axis) & 1u) * 2 + (kGrad[h][axis] < 0.0f ? 1u : 0u));
            }
        }
    }
    return out;
}();

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
PerlinNoise::PerlinNoise(RandomSource& random) {
    ox_ = random.nextDouble() * 256.0;
    oy_ = random.nextDouble() * 256.0;
    oz_ = random.nextDouble() * 256.0;
    for (int i = 0; i < 256; ++i) perm_[i] = static_cast<std::uint8_t>(i);
    for (int i = 0; i < 256; ++i) {
        const int j = random.nextInt(256 - i);
        const std::uint8_t b = perm_[i];
        perm_[i] = perm_[i + j];
        perm_[i + j] = b;
    }
}

PerlinNoise::Column PerlinNoise::column(double x, double z) const {
    const double dx = wrapCoord(x) + ox_;
    const double dz = wrapCoord(z) + oz_;
    const std::int32_t ix = javaFloor(dx);
    const std::int32_t iz = javaFloor(dz);
    Column c;
    c.x = static_cast<float>(dx - static_cast<double>(ix));
    c.z = static_cast<float>(dz - static_cast<double>(iz));
    c.sx = smoothstep(c.x);
    c.sz = smoothstep(c.z);
    // All index sums are 32-bit wrapping adds; only the low 8 bits are used.
    const auto ux = static_cast<std::uint32_t>(ix);
    c.px0 = perm_[ux & 255u];
    c.px1 = perm_[(ux + 1u) & 255u];
    c.iz = static_cast<std::uint8_t>(static_cast<std::uint32_t>(iz) & 255u);
    return c;
}

PerlinNoise::Height PerlinNoise::height(double y) const {
    const double dy = wrapCoord(y) + oy_;
    const std::int32_t iy = javaFloor(dy);
    Height h;
    h.y = static_cast<float>(dy - static_cast<double>(iy));
    h.sy = smoothstep(h.y);
    h.iy = static_cast<std::uint8_t>(static_cast<std::uint32_t>(iy) & 255u);
    return h;
}

float PerlinNoise::get(const Column& c, const Height& h) const {
    const std::uint32_t uy = h.iy, uz = c.iz;
    const std::uint32_t p00 = perm_[(c.px0 + uy) & 255u];
    const std::uint32_t p01 = perm_[(c.px0 + uy + 1u) & 255u];
    const std::uint32_t p10 = perm_[(c.px1 + uy) & 255u];
    const std::uint32_t p11 = perm_[(c.px1 + uy + 1u) & 255u];
    const float xf = c.x, yf = h.y, zf = c.z;
    const float xf1 = xf - 1.0f;
    const float yf1 = yf - 1.0f;
    const float zf1 = zf - 1.0f;
    const float d[12] = {xf, -xf, xf1, -xf1, yf, -yf, yf1, -yf1, zf, -zf, zf1, -zf1};
    const auto dot = [&](std::size_t corner, std::uint32_t at) {
        const auto& pick = kPick[corner][perm_[at & 255u] & 15u];
        return d[pick[0]] + d[pick[1]];
    };
    const float d000 = dot(0, p00 + uz);
    const float d100 = dot(1, p10 + uz);
    const float d010 = dot(2, p01 + uz);
    const float d110 = dot(3, p11 + uz);
    const float d001 = dot(4, p00 + uz + 1u);
    const float d101 = dot(5, p10 + uz + 1u);
    const float d011 = dot(6, p01 + uz + 1u);
    const float d111 = dot(7, p11 + uz + 1u);
    // Mth.lerp3(sx, sy, sz, ...) = lerp(sz, lerp2(sx, sy, c000, c100, c010, c110), lerp2(sx, sy, c001, c101, c011, c111))
    const float l0 = lerpf(h.sy, lerpf(c.sx, d000, d100), lerpf(c.sx, d010, d110));
    const float l1 = lerpf(h.sy, lerpf(c.sx, d001, d101), lerpf(c.sx, d011, d111));
    return lerpf(c.sz, l0, l1);
}

float PerlinNoise::get(double x, double y, double z) const { return get(column(x, z), height(y)); }

void PerlinNoise::range(const double (&x)[2], const double (&y)[2], const double (&z)[2], float& lo, float& hi) const {
    struct Part {  // the box in one cell of an axis: the distances to the cell's near side, and they smoothed
        std::uint32_t cell;
        float from, to, sFrom, sTo;
    };
    Part parts[3][2];
    int count[3];
    const double* const ends[3] = {x, y, z};
    const double offsets[3] = {ox_, oy_, oz_};
    for (int axis = 0; axis < 3; ++axis) {
        const double from = wrapCoord(ends[axis][0]) + offsets[axis], to = from + (ends[axis][1] - ends[axis][0]);
        const std::int32_t first = javaFloor(from), last = javaFloor(to);
        count[axis] = last - first + 1;
        if (count[axis] < 1 || count[axis] > 2) return void((lo = -kMost, hi = kMost));
        for (int i = 0; i < count[axis]; ++i) {
            Part& part = parts[axis][i];
            part.cell = static_cast<std::uint32_t>(first + i);
            part.from = i == 0 ? static_cast<float>(from - first) : 0.0f, part.to = i + 1 == count[axis] ? static_cast<float>(to - last) : 1.0f;
            part.sFrom = smoothstep(part.from), part.sTo = smoothstep(part.to);
        }
    }
    lo = kMost, hi = -kMost;
    for (int k = 0; k < count[2]; ++k) {
        for (int j = 0; j < count[1]; ++j) {
            for (int i = 0; i < count[0]; ++i) {
                const Part &px = parts[0][i], &py = parts[1][j], &pz = parts[2][k];
                float low[8], high[8];
                for (std::uint32_t corner = 0; corner < 8; ++corner) {
                    const std::uint32_t dx = corner & 1u, dy = corner >> 1 & 1u, dz = corner >> 2;
                    const std::uint32_t at = perm_[(perm_[(perm_[(px.cell + dx) & 255u] + py.cell + dy) & 255u] + pz.cell + dz) & 255u] & 15u;
                    const float* const grad = kGrad[at];
                    const float near[3] = {px.from - static_cast<float>(dx), py.from - static_cast<float>(dy), pz.from - static_cast<float>(dz)};
                    const float far[3] = {px.to - static_cast<float>(dx), py.to - static_cast<float>(dy), pz.to - static_cast<float>(dz)};
                    float l = 0.0f, h = 0.0f;
                    for (int axis = 0; axis < 3; ++axis) {
                        if (grad[axis] > 0.0f) l += near[axis], h += far[axis];
                        else if (grad[axis] < 0.0f) l -= far[axis], h -= near[axis];
                    }
                    low[corner] = l, high[corner] = h;
                }
                // Between two values by a weight from one end to the other: the least at an end of the weight, from the two least; the most alike.
                const auto blend = [&](const Part& by, int from, int to) {
                    const float a = low[from] + (low[to] - low[from]) * by.sFrom, b = low[from] + (low[to] - low[from]) * by.sTo;
                    const float c = high[from] + (high[to] - high[from]) * by.sFrom, d = high[from] + (high[to] - high[from]) * by.sTo;
                    low[from] = a < b ? a : b, high[from] = c > d ? c : d;
                };
                for (int c = 0; c < 8; c += 2) blend(px, c, c + 1);
                blend(py, 0, 2), blend(py, 4, 6);
                blend(pz, 0, 4);
                if (low[0] < lo) lo = low[0];
                if (high[0] > hi) hi = high[0];
            }
        }
    }
}

namespace {
// kPick split for addRows: the place of what does not hang on y (12: nothing, 0), twice, and which of the corner's distances up and down goes on top (4: none).
struct RowPick {
    std::uint8_t a, b, y;
};
constexpr auto kRowPick = [] {
    std::array<std::array<RowPick, 16>, 8> out{};
    for (std::size_t corner = 0; corner < 8; ++corner) {
        for (std::size_t h = 0; h < 16; ++h) {
            RowPick p{12, 12, 4};
            for (const std::uint8_t at : kPick[corner][h]) {
                if (at >= 4 && at < 8) p.y = static_cast<std::uint8_t>(at - 4);
                else (p.a == 12 ? p.a : p.b) = at;
            }
            out[corner][h] = p;
        }
    }
    return out;
}();
}  // namespace

// The arithmetic of get(), in its order: a corner's product is one sum of two distances, and a sum does not depend on which comes first. (With one of them
// 0 for "none" it is the other, but for the sign of a zero, which the first addition of the layers' sum drops.)
void PerlinNoise::addRows(const Column& c, const Height* heights, std::uint64_t rows, float amplitude, float* sum) const {
    const float xf = c.x, zf = c.z, xf1 = xf - 1.0f, zf1 = zf - 1.0f;
    const float d[13] = {xf, -xf, xf1, -xf1, 0.0f, 0.0f, 0.0f, 0.0f, zf, -zf, zf1, -zf1, 0.0f};
    const float sx = c.sx, sz = c.sz;
    const std::uint32_t uz = c.iz;
    float flat[8] = {};
    std::uint8_t up[8] = {};
    std::uint32_t cell = 256;
    for (int r = 0; rows != 0; ++r, rows >>= 1) {
        if ((rows & 1u) == 0) continue;
        const Height& h = heights[r];
        if (h.iy != cell) {
            cell = h.iy;
            const std::uint32_t p00 = perm_[(c.px0 + cell) & 255u] + uz, p01 = perm_[(c.px0 + cell + 1u) & 255u] + uz;
            const std::uint32_t p10 = perm_[(c.px1 + cell) & 255u] + uz, p11 = perm_[(c.px1 + cell + 1u) & 255u] + uz;
            const std::uint32_t at[8] = {p00, p10, p01, p11, p00 + 1u, p10 + 1u, p01 + 1u, p11 + 1u};
            for (std::size_t k = 0; k < 8; ++k) {
                const RowPick& p = kRowPick[k][perm_[at[k] & 255u] & 15u];
                flat[k] = d[p.a] + d[p.b];
                up[k] = p.y;
            }
        }
        const float y1 = h.y - 1.0f;
        const float y[5] = {h.y, -h.y, y1, -y1, 0.0f};
        const float d000 = flat[0] + y[up[0]], d100 = flat[1] + y[up[1]], d010 = flat[2] + y[up[2]], d110 = flat[3] + y[up[3]];
        const float d001 = flat[4] + y[up[4]], d101 = flat[5] + y[up[5]], d011 = flat[6] + y[up[6]], d111 = flat[7] + y[up[7]];
        const float l0 = lerpf(h.sy, lerpf(sx, d000, d100), lerpf(sx, d010, d110));
        const float l1 = lerpf(h.sy, lerpf(sx, d001, d101), lerpf(sx, d011, d111));
        sum[r] = sum[r] + amplitude * lerpf(sz, l0, l1);
    }
}

PerlinNoise::Height SmearedPerlinNoise::height(double y) const {
    const double dy = wrapCoord(y) + oy_;
    const std::int32_t iy = javaFloor(dy);
    const double yfrac = dy - static_cast<double>(iy);
    // computeFudgeY uses the RAW y argument, not the wrapped and offset one.
    const double base = (y >= 0.0 && y < yfrac) ? y : yfrac;
    const double fudge = static_cast<double>(javaFloor(base / fudgeYScale_ + static_cast<double>(1.0E-7f))) * fudgeYScale_;
    Height h;
    h.y = static_cast<float>(yfrac - fudge);
    h.sy = smoothstep(static_cast<float>(yfrac));
    h.iy = static_cast<std::uint8_t>(static_cast<std::uint32_t>(iy) & 255u);
    return h;
}

// ---------------------------------------------------------------------------------------------------------------
namespace {

bool getDoubleField(const JsonValue& o, const char* key, double& out, bool& present, std::string& error) {
    present = false;
    const JsonValue* v = o.find(key);
    if (!v) return true;
    if (!v->toDouble(out)) {
        error = std::string("field '") + key + "' is not a number";
        return false;
    }
    present = true;
    return true;
}

}  // namespace

bool parseNoiseParameters(const JsonValue& json, NoiseParameters& out, std::string& error) {
    if (!json.isObject()) {
        error = "noise parameters: not an object";
        return false;
    }
    NoiseParameters p;
    const JsonValue* bo = json.find("base_octave");
    std::int32_t baseOctave = 0;
    if (!bo || !bo->toInt(baseOctave) || baseOctave < -32 || baseOctave > 32) {
        error = "noise parameters: base_octave missing or out of range [-32, 32]";
        return false;
    }
    p.baseOctave = baseOctave;
    if (const JsonValue* oc = json.find("octave_count")) {
        std::int32_t n = 0;
        if (!oc->toInt(n) || n < 1 || n > 32) {
            error = "noise parameters: octave_count out of range [1, 32]";
            return false;
        }
        p.octaveCount = n;
    }
    bool present = false;
    double amp = 1.0;
    if (!getDoubleField(json, "base_amplitude", amp, present, error)) return false;
    if (present) {
        if (!(amp >= 9.999999747378752E-6 && amp <= 1000000.0)) {
            error = "noise parameters: base_amplitude out of range";
            return false;
        }
        p.baseAmplitude = amp;
    }
    if (const JsonValue* mods = json.find("amplitude_modifiers")) {
        if (!mods->isArray() || mods->items.size() > 32) {
            error = "noise parameters: amplitude_modifiers must be a list of at most 32 numbers";
            return false;
        }
        for (const JsonValue& m : mods->items) {
            double d = 0.0;
            if (!m.toDouble(d) || !(d >= 0.0 && d <= 1000000.0)) {
                error = "noise parameters: amplitude_modifiers entry out of range";
                return false;
            }
            p.amplitudeModifiers.push_back(d);
        }
        if (!p.amplitudeModifiers.empty() && static_cast<int>(p.amplitudeModifiers.size()) != p.octaveCount) {
            error = "noise parameters: amplitude_modifiers size must equal octave_count";
            return false;
        }
    }
    if (const JsonValue* nm = json.find("normalize")) {
        if (nm->kind == JsonValue::Kind::Bool) {
            p.normalize = nm->boolean ? NoiseNormalize::Enabled : NoiseNormalize::Disabled;
        } else if (nm->isString() && nm->text == "legacy") {
            p.normalize = NoiseNormalize::Legacy;
        } else {
            error = "noise parameters: normalize must be true, false or \"legacy\"";
            return false;
        }
    }
    out = std::move(p);
    return true;
}

bool loadNoiseParameters(const std::filesystem::path& file, NoiseParameters& out, std::string& error) {
    JsonValue json;
    if (!parseJsonFile(file, json, error)) return false;
    if (!parseNoiseParameters(json, out, error)) {
        error = file.string() + ": " + error;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
namespace {

constexpr double kInputFactor = 1.0181268882175227;     // NormalNoise.INPUT_FACTOR
constexpr double kStandardDeviation = 0.2702247831245211;  // PerlinNoise.STANDARD_DEVIATION
constexpr double kTargetDeviation = 0.3333333333333333;    // NormalNoise.TARGET_DEVIATION

// DoubleStream.sum() (JDK 17+): Kahan summation with the compensation applied at the end.
double compensatedSum(const std::vector<double>& v) {
    double sum = 0.0, comp = 0.0, simple = 0.0;
    for (const double x : v) {
        const double tmp = x - comp;
        const double velvel = sum + tmp;
        comp = (velvel - sum) - tmp;
        sum = velvel;
        simple += x;
    }
    const double r = sum - comp;
    if (std::isnan(r) && std::isinf(simple)) return simple;
    return r;
}

double parityNormalizationFactor(double baseAmplitude, int count, const std::vector<double>& mods) {
    int mn = INT_MAX, mx = INT_MIN;
    for (int i = 0; i < count; ++i) {
        const double m = mods.empty() ? 1.0 : mods[static_cast<std::size_t>(i)];
        if (m != 0.0) {
            mn = i < mn ? i : mn;
            mx = i > mx ? i : mx;
        }
    }
    const double expected = 0.1 * (1.0 + 1.0 / static_cast<double>((mx - mn) + 1));
    return baseAmplitude * 0.5 * kTargetDeviation / expected;
}

}  // namespace

namespace {
// buildOctaves and the normalization factor of NormalNoise's constructor, shared by the ways of making the layers.
void describeOctaves(const NoiseParameters& p, std::vector<NormalNoise::OctaveInfo>& octaves, double& nfOut) {
    // buildOctaves
    double freq = std::ldexp(1.0, p.baseOctave);
    double amp = p.baseAmplitude;
    if (p.normalize != NoiseNormalize::Disabled) {
        amp = amp * (std::ldexp(1.0, p.octaveCount - 1) / (std::ldexp(1.0, p.octaveCount) - 1.0));
    }
    for (int i = 0; i < p.octaveCount; ++i) {
        const double m = p.amplitudeModifiers.empty() ? 1.0 : p.amplitudeModifiers[static_cast<std::size_t>(i)];
        if (m != 0.0) octaves.push_back({p.baseOctave + i, freq, amp * m});
        freq *= 2.0;
        amp *= 0.5;
    }

    // normalization factor
    std::vector<double> absAmps;
    absAmps.reserve(octaves.size());
    for (const NormalNoise::OctaveInfo& o : octaves) absAmps.push_back(std::fabs(o.amplitude));
    const double sumAbs = compensatedSum(absAmps);
    double devSq = 0.0;
    for (const NormalNoise::OctaveInfo& o : octaves) {
        const double d = kStandardDeviation * std::fabs(o.amplitude);
        devSq += d * d;
    }
    const double dev = std::sqrt(devSq);
    double nf = 0.0;
    if (dev != 0.0) {
        const double devTotal = dev * std::sqrt(2.0);
        const double target = sumAbs * kTargetDeviation;
        nf = target / devTotal;
    }
    if (p.normalize == NoiseNormalize::Legacy && nf != 0.0) {
        const double pf = parityNormalizationFactor(p.baseAmplitude, p.octaveCount, p.amplitudeModifiers);
        nf = pf;
    }
    nfOut = nf;
}
}  // namespace

NormalNoise NormalNoise::createForLegacyNetherBiome(RandomSource& random, const NoiseParameters& p) {
    NormalNoise n;
    double nf = 0.0;
    describeOctaves(p, n.octaves_, nf);
    n.normalizationFactor_ = nf;
    std::vector<double> amplitudes = p.amplitudeModifiers;
    if (amplitudes.empty()) amplitudes.assign(static_cast<std::size_t>(p.octaveCount), 1.0);
    // LegacyFbmInitializer.createForLegacyNetherBiome, twice: each is a list of (frequency, amplitude, noise) for the octaves that have one.
    struct Octave {
        PerlinNoise noise;
        double frequency;
        float amplitude;
    };
    const auto makeStack = [&](std::vector<Octave>& out) {
        const int count = static_cast<int>(amplitudes.size());
        const int j = -p.baseOctave;
        std::vector<std::unique_ptr<PerlinNoise>> levels(static_cast<std::size_t>(count));
        PerlinNoise first(random);
        if (j >= 0 && j < count && amplitudes[static_cast<std::size_t>(j)] != 0.0) levels[static_cast<std::size_t>(j)] = std::make_unique<PerlinNoise>(first);
        for (int k = j - 1; k >= 0; --k) {
            if (k < count) {
                if (amplitudes[static_cast<std::size_t>(k)] != 0.0) levels[static_cast<std::size_t>(k)] = std::make_unique<PerlinNoise>(random);
                else random.consumeCount(262);
            } else {
                random.consumeCount(262);
            }
        }
        double d = std::pow(2.0, static_cast<double>(-j));
        double e = std::pow(2.0, static_cast<double>(count - 1)) / (std::pow(2.0, static_cast<double>(count)) - 1.0);
        for (int k = 0; k < count; ++k) {
            if (levels[static_cast<std::size_t>(k)]) out.push_back({*levels[static_cast<std::size_t>(k)], d, static_cast<float>(e * amplitudes[static_cast<std::size_t>(k)])});
            d *= 2.0;
            e /= 2.0;
        }
    };
    std::vector<Octave> a, b;
    makeStack(a);
    makeStack(b);
    const float f = static_cast<float>(nf * p.baseAmplitude);
    // NoiseStack.Builder.addStack: the layers of each stack are copied over with their frequency and amplitude multiplied by the stack's.
    for (const Octave& o : a) n.layers_.push_back({o.noise, o.frequency * 1.0, o.amplitude * f});
    for (const Octave& o : b) n.layers_.push_back({o.noise, o.frequency * kInputFactor, o.amplitude * f});
    return n;
}

NormalNoise NormalNoise::create(RandomSource& random, const NoiseParameters& p) {
    NormalNoise n;

    double nf = 0.0;
    describeOctaves(p, n.octaves_, nf);
    n.normalizationFactor_ = nf;

    // create(RandomSource)
    const std::unique_ptr<PositionalRandomFactory> fa = random.forkPositional();
    const std::unique_ptr<PositionalRandomFactory> fb = random.forkPositional();
    n.layers_.reserve(n.octaves_.size() * 2);
    for (const OctaveInfo& o : n.octaves_) {
        const std::string seed = "octave_" + std::to_string(o.octave);
        const auto ra = fa->fromHashOf(seed);
        PerlinNoise first(*ra);
        const auto rb = fb->fromHashOf(seed);
        PerlinNoise second(*rb);
        const float a = static_cast<float>(nf * o.amplitude);
        n.layers_.push_back({first, o.frequency, a});
        n.layers_.push_back({second, o.frequency * kInputFactor, a});
    }
    return n;
}

float NormalNoise::get(double x, double y, double z) const {
    float acc = 0.0f;
    for (const Layer& l : layers_) acc = acc + l.amplitude * l.noise.get(x * l.frequency, y * l.frequency, z * l.frequency);
    return acc;
}

float NormalNoise::get(double x, double z) const {
    float acc = 0.0f;
    for (const Layer& l : layers_) acc = acc + l.amplitude * l.noise.get(x * l.frequency, z * l.frequency);
    return acc;
}

void NormalNoise::column(double x, double z, PerlinNoise::Column* out) const {
    for (const Layer& l : layers_) *out++ = l.noise.column(x * l.frequency, z * l.frequency);
}

void NormalNoise::heights(double y, PerlinNoise::Height* out) const {
    for (const Layer& l : layers_) *out++ = l.noise.height(y * l.frequency);
}

void NormalNoise::range(double x0, double x1, double y0, double y1, double z0, double z1, float& lo, float& hi) const {
    lo = hi = -2.0e-5f * bound(), hi = -hi;  // (room for rounding, here and in get())
    if (x1 < x0) std::swap(x0, x1);
    if (y1 < y0) std::swap(y0, y1);
    if (z1 < z0) std::swap(z0, z1);
    for (const Layer& l : layers_) {
        const double x[2] = {x0 * l.frequency, x1 * l.frequency}, y[2] = {y0 * l.frequency, y1 * l.frequency}, z[2] = {z0 * l.frequency, z1 * l.frequency};
        float least, most;
        l.noise.range(x, y, z, least, most);
        least *= l.amplitude, most *= l.amplitude;
        lo += least < most ? least : most, hi += least < most ? most : least;
    }
}

float NormalNoise::get(const PerlinNoise::Column* c, const PerlinNoise::Height* h) const {
    float acc = 0.0f;
    for (const Layer& l : layers_) acc = acc + l.amplitude * l.noise.get(*c++, *h++);
    return acc;
}

float NormalNoise::get(const PerlinNoise::Column* c, double y) const {
    float acc = 0.0f;
    for (const Layer& l : layers_) acc = acc + l.amplitude * l.noise.get(*c++, l.noise.height(y * l.frequency));
    return acc;
}

// ---------------------------------------------------------------------------------------------------------------
bool parseBlendedNoiseParams(const JsonValue& json, BlendedNoiseParams& out, std::string& error) {
    if (!json.isObject()) {
        error = "old_blended_noise: not an object";
        return false;
    }
    const auto field = [&](const char* key, double lo, double hi, double& dst) {
        const JsonValue* v = json.find(key);
        double d = 0.0;
        if (!v || !v->toDouble(d) || !(d >= lo && d <= hi)) {
            error = std::string("old_blended_noise: ") + key + " missing or out of range";
            return false;
        }
        dst = d;
        return true;
    };
    BlendedNoiseParams p;
    if (!field("xz_scale", 0.001, 1000.0, p.xzScale) || !field("y_scale", 0.001, 1000.0, p.yScale) ||
        !field("xz_factor", 0.001, 1000.0, p.xzFactor) || !field("y_factor", 0.001, 1000.0, p.yFactor) ||
        !field("smear_scale_multiplier", 1.0, 8.0, p.smearScaleMultiplier)) {
        return false;
    }
    out = p;
    return true;
}

BlendedNoise::Stack BlendedNoise::createFbm(RandomSource& random, int firstOctave, double fudgeYScale, double amplitudeParam) {
    Stack st;
    const int n = -firstOctave + 1;
    double freq = 1.0;
    double amp = amplitudeParam / (std::ldexp(1.0, n) - 1.0);
    st.reserve(static_cast<std::size_t>(n));
    for (int i = n - 1; i >= 0; --i) {
        SmearedPerlinNoise noise(random, fudgeYScale * freq);  // consumes the random source here, in this order
        st.push_back({noise, freq, static_cast<float>(amp)});
        freq = freq / 2.0;
        amp = amp * 2.0;
    }
    return st;
}

float BlendedNoise::stackGet(const Stack& s, Memo::StackPart& part, std::int32_t x, std::int32_t y, std::int32_t z, double xzMult, double yMult) {
    const std::size_t n = s.size();
    if (part.columns.empty()) {
        part.columns.resize(n);
        part.heights.resize(n * Memo::kHeights);
    }
    if (!part.valid || part.x != x || part.z != z) {
        const double dx = static_cast<double>(x) * xzMult, dz = static_cast<double>(z) * xzMult;
        for (std::size_t i = 0; i < n; ++i) part.columns[i] = s[i].noise.column(dx * s[i].frequency, dz * s[i].frequency);
        part.x = x, part.z = z, part.valid = true;
    }
    const std::size_t slot = static_cast<std::uint32_t>(y >> 3) % Memo::kHeights;  // (the corners are 8 apart)
    PerlinNoise::Height* const heights = &part.heights[slot * n];
    if (!part.heightValid[slot] || part.heightY[slot] != y) {
        const double dy = static_cast<double>(y) * yMult;
        for (std::size_t i = 0; i < n; ++i) heights[i] = s[i].noise.height(dy * s[i].frequency);
        part.heightY[slot] = y, part.heightValid[slot] = true;
    }
    float acc = 0.0f;
    for (std::size_t i = 0; i < n; ++i) acc = acc + s[i].amplitude * s[i].noise.get(part.columns[i], heights[i]);
    return acc;
}

BlendedNoise::BlendedNoise(const BlendedNoiseParams& p, RandomSource& random) {
    xzMult_ = 684.412 * p.xzScale;
    yMult_ = 684.412 * p.yScale;
    const double fudge = yMult_ * p.smearScaleMultiplier;
    const double mainFudge = fudge / p.yFactor;
    minLimit_ = createFbm(random, -15, fudge, 0.9999847412109375);
    maxLimit_ = createFbm(random, -15, fudge, 0.9999847412109375);
    main_ = createFbm(random, -7, mainFudge, 12.75);
    xzMainMult_ = xzMult_ / p.xzFactor;
    yMainMult_ = yMult_ / p.yFactor;
}

float BlendedNoise::sample(std::int32_t x, std::int32_t y, std::int32_t z, Memo& memo) const {
    const float m = stackGet(main_, memo.main, x, y, z, xzMainMult_, yMainMult_);
    const float t = clampf(m + 0.5f, 0.0f, 1.0f);
    // The limit noises are pure, so only the ones the blend factor needs are evaluated.
    if (t == 0.0f) return stackGet(minLimit_, memo.min, x, y, z, xzMult_, yMult_);
    if (t == 1.0f) return stackGet(maxLimit_, memo.max, x, y, z, xzMult_, yMult_);
    const float lo = stackGet(minLimit_, memo.min, x, y, z, xzMult_, yMult_);
    const float hi = stackGet(maxLimit_, memo.max, x, y, z, xzMult_, yMult_);
    return lerpf(t, lo, hi);
}

void BlendedNoise::sampleRows(std::int32_t x, std::int32_t z, std::int32_t bottom, std::int32_t step, std::uint64_t rows, float* out, RowMemo& memo) const {
    const Stack* const stacks[3] = {&main_, &minLimit_, &maxLimit_};
    if (memo.columns.empty() || memo.bottom != bottom || memo.step != step) {  // (the heights are one for every column of every chunk)
        memo.columns.resize(layerCount());
        memo.heights.resize(layerCount() * kMostRows);
        memo.bottom = bottom, memo.step = step;
        PerlinNoise::Height* h = memo.heights.data();
        for (int k = 0; k < 3; ++k) {
            for (const Layer& l : *stacks[k]) {
                for (std::size_t r = 0; r < kMostRows; ++r) *h++ = l.noise.height(static_cast<double>(bottom + static_cast<std::int32_t>(r) * step) * (k == 0 ? yMainMult_ : yMult_) * l.frequency);
            }
        }
    }
    const auto sum = [&](int k, std::uint64_t which, float* to) {
        std::size_t first = 0;
        for (int i = 0; i < k; ++i) first += stacks[i]->size();
        const Stack& s = *stacks[k];
        const double scale = k == 0 ? xzMainMult_ : xzMult_;
        for (std::size_t r = 0; r < kMostRows; ++r) to[r] = 0.0f;
        for (std::size_t i = 0; i < s.size(); ++i) {
            PerlinNoise::Column& c = memo.columns[first + i];
            if (!memo.known[static_cast<std::size_t>(k)]) c = s[i].noise.column(static_cast<double>(x) * scale * s[i].frequency, static_cast<double>(z) * scale * s[i].frequency);
            s[i].noise.addRows(c, &memo.heights[(first + i) * kMostRows], which, s[i].amplitude, to);
        }
        memo.known[static_cast<std::size_t>(k)] = true;
    };
    float t[kMostRows], lo[kMostRows], hi[kMostRows];
    sum(0, rows, t);
    std::uint64_t needLo = 0, needHi = 0;
    for (std::size_t r = 0; r < kMostRows; ++r) {
        if ((rows >> r & 1u) == 0) continue;
        t[r] = clampf(t[r] + 0.5f, 0.0f, 1.0f);
        if (t[r] != 1.0f) needLo |= std::uint64_t{1} << r;
        if (t[r] != 0.0f) needHi |= std::uint64_t{1} << r;
    }
    if (needLo != 0) sum(1, needLo, lo);
    if (needHi != 0) sum(2, needHi, hi);
    for (std::size_t r = 0; r < kMostRows; ++r) {
        if ((rows >> r & 1u) != 0) out[r] = t[r] == 0.0f ? lo[r] : t[r] == 1.0f ? hi[r] : lerpf(t[r], lo[r], hi[r]);
    }
}

}  // namespace falcon::worldgen
