#pragma once

// 26.3 noise primitives (these are NOT the classic 1.18-1.21 ImprovedNoise / PerlinNoise classes):
//   PerlinNoise         one float-based gradient-noise octave (the platform vendor's synth.PerlinNoise, ex-ImprovedNoise)
//   SmearedPerlinNoise  the same with the old "yScale fudge" (used only by BlendedNoise)
//   NormalNoise         the stack of octaves a `noise/*.json` file describes (two Perlin layers per octave)
//   BlendedNoise        `ns:old_blended_noise`, the terrain base noise
//
// Everything after the integer cell/offset step is IEEE float, and every operation is rounded to float: build
// the implementation with -ffp-contract=off (the project's CMake does) and never with -ffast-math.

#include "falcon/worldgen/json_tree.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace falcon::worldgen {

class PerlinNoise {
public:
    PerlinNoise() = default;
    explicit PerlinNoise(RandomSource& random);  // three nextDouble() (offsets) then 256 nextInt() (permutation)

    [[nodiscard]] float get(double x, double y, double z) const;
    [[nodiscard]] float get(double x, double z) const { return get(x, 0.0, z); }

    // get() in two halves, for many samples that share their x and z (a column) or their y: the same arithmetic, so the same bits.
    struct Column {
        float x, z, sx, sz;             // the position in the noise cell, and it smoothed
        std::uint8_t px0, px1, iz;      // the permutation of the cell's two x sides; the cell's z
    };
    struct Height {
        float y, sy;
        std::uint8_t iy;
    };
    [[nodiscard]] Column column(double x, double z) const;
    [[nodiscard]] Height height(double y) const;
    [[nodiscard]] float get(const Column& c, const Height& h) const;
    // sum[r] = sum[r] + amplitude * get(c, heights[r]) for every r of `rows` (a bit each): one noise's 256-byte table for a whole column at a time
    // stays in a small cache, and heights in the same cell of the noise look their gradients up once.
    void addRows(const Column& c, const Height* heights, std::uint64_t rows, float amplitude, float* sum) const;
    // The least and the most get() is anywhere in a box (from the first of each axis to the second), for about the cost of a few samples: the corners of a cell
    // are planes there and what blends them runs one way. A box over more than two cells of an axis: what it can be anywhere.
    void range(const double (&x)[2], const double (&y)[2], const double (&z)[2], float& lo, float& hi) const;
    // The furthest from 0 get() can be. A sample is the smoothed mean of the gradients at its cell's corners, each at most the sum of the two larger distances to that
    // corner along the axes: 1.0364 at the most (a search in steps of 1/200, with 0.0375 for what can lie between them; testNoiseBounds). The rest is room for rounding.
    static constexpr float kMost = 1.08f;

    [[nodiscard]] double offsetX() const { return ox_; }
    [[nodiscard]] double offsetY() const { return oy_; }
    [[nodiscard]] double offsetZ() const { return oz_; }
    [[nodiscard]] std::uint8_t permutation(int i) const { return perm_[i & 255]; }

protected:
    double ox_ = 0.0, oy_ = 0.0, oz_ = 0.0;
    std::uint8_t perm_[256] = {};
};

class SmearedPerlinNoise : public PerlinNoise {
public:
    SmearedPerlinNoise() = default;
    SmearedPerlinNoise(RandomSource& random, double fudgeYScale) : PerlinNoise(random), fudgeYScale_(fudgeYScale) {}
    [[nodiscard]] Height height(double y) const;  // (the y fudged)
    using PerlinNoise::get;
    [[nodiscard]] float get(double x, double y, double z) const { return PerlinNoise::get(column(x, z), height(y)); }

private:
    double fudgeYScale_ = 1.0;
};

// ---------------------------------------------------------------------------------------------------------------
enum class NoiseNormalize : std::uint8_t { Enabled, Disabled, Legacy };

// worldgen/noise/*.json:  {base_octave, base_amplitude?, octave_count?, amplitude_modifiers?, normalize?}
struct NoiseParameters {
    int baseOctave = 0;
    int octaveCount = 1;
    double baseAmplitude = 1.0;
    std::vector<double> amplitudeModifiers;  // empty = all 1.0
    NoiseNormalize normalize = NoiseNormalize::Enabled;
};

[[nodiscard]] bool parseNoiseParameters(const JsonValue& json, NoiseParameters& out, std::string& error);
[[nodiscard]] bool loadNoiseParameters(const std::filesystem::path& file, NoiseParameters& out, std::string& error);

class NormalNoise {
public:
    NormalNoise() = default;
    // NormalNoise.create(RandomSource): `random` is root.fromHashOf("ns:<name>") for a world's noise.
    // It forks two positional factories and builds, per octave, a first and a second PerlinNoise from "octave_<n>".
    [[nodiscard]] static NormalNoise create(RandomSource& random, const NoiseParameters& params);
    // NormalNoise.createForLegacyNetherBiome: the old way of making a Perlin stack (one noise per octave drawn in turn from the same random source, 262 values skipped for an
    // octave that is not used), twice, the second at 1.0181268882175227 times the frequency. The Nether's temperature and vegetation noises are made this way.
    [[nodiscard]] static NormalNoise createForLegacyNetherBiome(RandomSource& random, const NoiseParameters& params);

    [[nodiscard]] float get(double x, double y, double z) const;
    [[nodiscard]] float get(double x, double z) const;
    // get(x, y, z) for a column of y: `layers` holds layerCount() of them, filled once for the column's x and z.
    void column(double x, double z, PerlinNoise::Column* layers) const;
    [[nodiscard]] float get(const PerlinNoise::Column* layers, double y) const;
    // The same with the y half worked out once too, for heights that come back column after column.
    void heights(double y, PerlinNoise::Height* layers) const;
    [[nodiscard]] float get(const PerlinNoise::Column* layers, const PerlinNoise::Height* heights) const;

    // The least and the most get() is at the blocks of a box, both ends of each axis among them.
    void range(double x0, double x1, double y0, double y1, double z0, double z1, float& lo, float& hi) const;

    struct OctaveInfo {
        int octave;
        double frequency;
        double amplitude;
    };
    [[nodiscard]] double normalizationFactor() const { return normalizationFactor_; }
    [[nodiscard]] const std::vector<OctaveInfo>& octaves() const { return octaves_; }
    // The furthest from 0 it can be; from `first` on, what the layers from that one can still add.
    [[nodiscard]] float bound(std::size_t first = 0) const {
        float sum = 0.0f;
        for (std::size_t i = first; i < layers_.size(); ++i) sum += std::fabs(layers_[i].amplitude);
        return sum * PerlinNoise::kMost;
    }
    // The layers, in evaluation order (first, second, first, second ...): their frequency and float amplitude.
    [[nodiscard]] std::size_t layerCount() const { return layers_.size(); }
    [[nodiscard]] double layerFrequency(std::size_t i) const { return layers_[i].frequency; }
    [[nodiscard]] float layerAmplitude(std::size_t i) const { return layers_[i].amplitude; }
    [[nodiscard]] const PerlinNoise& layerNoise(std::size_t i) const { return layers_[i].noise; }

private:
    struct Layer {
        PerlinNoise noise;
        double frequency;
        float amplitude;
    };
    std::vector<Layer> layers_;
    std::vector<OctaveInfo> octaves_;
    double normalizationFactor_ = 0.0;
};

// ---------------------------------------------------------------------------------------------------------------
// ns:old_blended_noise {xz_scale, y_scale, xz_factor, y_factor, smear_scale_multiplier}
struct BlendedNoiseParams {
    double xzScale = 0.25;
    double yScale = 0.125;
    double xzFactor = 80.0;
    double yFactor = 160.0;
    double smearScaleMultiplier = 8.0;
};

[[nodiscard]] bool parseBlendedNoiseParams(const JsonValue& json, BlendedNoiseParams& out, std::string& error);

class BlendedNoise {
public:
    // `random` is root.fromHashOf("ns:terrain"); it is consumed in order: min limit, max limit, main.
    BlendedNoise(const BlendedNoiseParams& params, RandomSource& random);

    // What the last samples worked out of their column and of their heights: the cell corners of a chunk are 25 columns by the same 49 heights, and
    // each sample sums up to 40 octaves. One per caller (not thread-safe), for one noise.
    struct Memo {
        static constexpr std::size_t kHeights = 64;
        struct StackPart {
            std::vector<PerlinNoise::Column> columns;
            std::vector<PerlinNoise::Height> heights;  // kHeights x the layers
            std::array<std::int32_t, kHeights> heightY{};
            std::array<bool, kHeights> heightValid{};
            std::int32_t x = 0, z = 0;
            bool valid = false;
        };
        StackPart min, max, main;
    };
    // The same for many heights of one column at once: out[r] for every r of `rows`, at y = bottom + r * step.
    static constexpr std::size_t kMostRows = 56;
    struct RowMemo {
        std::vector<PerlinNoise::Column> columns;  // main, min, max: a layer each
        std::vector<PerlinNoise::Height> heights;  // kMostRows a layer
        std::array<bool, 3> known{};               // the columns, for the x and z they were last asked at
        std::int32_t bottom = 0, step = 0;
    };
    void sampleRows(std::int32_t x, std::int32_t z, std::int32_t bottom, std::int32_t step, std::uint64_t rows, float* out, RowMemo& memo) const;
    [[nodiscard]] std::size_t layerCount() const { return main_.size() + minLimit_.size() + maxLimit_.size(); }
    // The furthest from 0 it can be (as PerlinNoise::kMost, but 1.5353 a layer and 0.12 between the steps: the fudged y is not the one the smoothing uses).
    [[nodiscard]] float bound() const {
        float lo = 0.0f, hi = 0.0f;
        for (const Layer& l : minLimit_) lo += std::fabs(l.amplitude);
        for (const Layer& l : maxLimit_) hi += std::fabs(l.amplitude);
        return std::max(lo, hi) * 1.7f;
    }
    // The density at a block position.
    [[nodiscard]] float sample(std::int32_t x, std::int32_t y, std::int32_t z, Memo& memo) const;
    [[nodiscard]] float sample(std::int32_t x, std::int32_t y, std::int32_t z) const {
        Memo memo;
        return sample(x, y, z, memo);
    }

private:
    struct Layer {
        SmearedPerlinNoise noise;
        double frequency;
        float amplitude;
    };
    using Stack = std::vector<Layer>;
    [[nodiscard]] static Stack createFbm(RandomSource& random, int firstOctave, double fudgeYScale, double amplitudeParam);
    [[nodiscard]] static float stackGet(const Stack& s, Memo::StackPart& part, std::int32_t x, std::int32_t y, std::int32_t z, double xzMult, double yMult);

    Stack minLimit_, maxLimit_, main_;
    double xzMult_ = 0.0, yMult_ = 0.0, xzMainMult_ = 0.0, yMainMult_ = 0.0;
};

}  // namespace falcon::worldgen
