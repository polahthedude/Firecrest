#pragma once

// What the material system is made of inside (material.cpp): the nodes the rules and conditions compile to, and the private parts of MaterialSystem.
#include "falcon/worldgen/material.hpp"
#include "falcon/worldgen/java_math.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <functional>
#include <limits>
#include <map>
#include <set>

namespace falcon::worldgen {
namespace material_detail {

constexpr std::uint16_t kNoBlock = 0xFFFF;
constexpr Block kNone = static_cast<Block>(kNoBlock);
constexpr int kBandCount = 192;
constexpr int kWayBelowMinY = -32512;

enum class RuleKind : std::uint8_t { Sequence, Condition, BlockResult, Bandlands, OreVein };
struct RuleNode {
    RuleKind kind = RuleKind::BlockResult;
    std::int32_t a = 0;  // Sequence: first child in childIndex; Condition: condition index; OreVein: vein index
    std::int32_t b = 0;  // Sequence: child count; Condition: rule index
    Block block = Block::Air;
};

enum class CondKind : std::uint8_t { Biome, StoneDepth, YAbove, Water, VerticalGradient, NoiseThreshold, Not, Steep, Hole, AbovePreliminarySurface, Temperature };
struct CondNode {
    CondKind kind = CondKind::Steep;
    bool flagA = false;  // StoneDepth: add_surface_depth; YAbove/Water: add_stone_depth; NoiseThreshold: is_3d
    bool flagB = false;  // StoneDepth: ceiling
    std::int32_t i0 = 0, i1 = 0;
    double d0 = 0.0, d1 = 0.0;
    const NormalNoise* noise = nullptr;
    AnyPositionalFactory factory;
    std::array<std::uint64_t, 4> biomes{};
    std::int32_t child = -1;    // Not: the condition; NoiseThreshold: the one that keeps the noise's value (the first that asks this noise; -1 itself)
};

// A density function evaluated over (a y-range of) the chunk volume. Outside the vein's y-range its density function is
// a constant <= 0, so only that range is computed; the range starts on a multiple of 16 so every interpolation cell is
// whole and the values are bit-identical to the full-height volume the game samples.
struct VolumeSlot {
    DensityFunction fn;
    int yLo = 0, yHi = 0;  // inclusive world y range that is ever read
    int base = 0, size = 0;  // the evaluated range: [base, base + size)
};

struct OreVein {
    std::int32_t densitySlot = 0;
    // Worked out only where it is read (a block the vein's density lets through: a few a chunk), not as a volume: it was a third of the veins'
    // time (the Wii: ~14 ms a chunk) for values almost never looked at. ponytail: the point path differs from the volume's in a float's last bit
    // now and then, so ore or filler flips about once in 16 million vein blocks.
    DensityFunction richness;
    int yLo = 0, yHi = 0;  // inclusive: outside it the density is a constant <= 0 (no vein)
    DensityFunction gap;
    Block ore = Block::Air, raw = Block::Air, filler = Block::Air;
    float rawChance = 0.0f;
    AnyPositionalFactory factory;
};

[[nodiscard]] inline double lerpD(double t, double a, double b) { return a + t * (b - a); }
[[nodiscard]] inline double mapD(double v, double a, double b, double c, double d) { return lerpD((v - a) / (b - a), c, d); }

std::string stripNs(const std::string& s) {
    constexpr const char* kPrefix = "minecraft:";
    return s.compare(0, 10, kPrefix) == 0 ? s.substr(10) : s;
}

std::atomic<std::uint64_t> g_nextSystemId{1};

// What the rules come to at one y where they mostly hang on y alone: what to try in turn, then one block (or none). Of two zones, most of a chunk: under a
// column's preliminary surface; and over it but further from the open above and below than any of the rules' stone depths reaches (`buried`). `known` is false where something else is asked (a cave biome that the chunk may hold).
struct DeepStep {
    std::int16_t vein = -1;  // an ore vein, or:
    std::int16_t gate = -1;  // `block` where this condition is `when`: a gradient, in the layers where bedrock and deepslate mix; or a noise asked at every block (data packs)
    bool when = true;
    Block block = kNone;
    bool operator==(const DeepStep&) const = default;
};
struct DeepRule {
    bool known = false;
    std::uint8_t count = 0;
    std::array<DeepStep, 10> steps{};  // (Terralith: two veins, six patches of other stones, a gradient)
    Block block = kNone;
    bool operator==(const DeepRule&) const = default;
};
// The same for eight y at once (a layer of the density's cells in the Overworld and the Nether): `known` where each comes to the same veins and the same block.
constexpr int kLayer = 8;
struct DeepLayer {
    bool known = false;
    DeepRule rule;
};
struct DeepZone {
    std::vector<DeepRule> at;       // by y - minY
    std::vector<DeepLayer> layers;  // of `at`
};

// Per sequence child: the y it can give a block at, at most, from the vertical gradients, ore veins and
// above_preliminary_surface in it. A block outside skips it (it would give kNone): ~60k stone blocks a chunk went through every one.
struct Reach {
    int lo = std::numeric_limits<int>::min(), hi = std::numeric_limits<int>::max();
    bool abovePreliminary = false;  // and only at or over the column's preliminary surface
};
// A child of a sequence that can give a block in this chunk.
struct LiveChild {
    std::int32_t rule = -1;
    Reach reach;
};

}  // namespace material_detail
using namespace material_detail;

// ---------------------------------------------------------------------------------------------------------------
struct MaterialSystem::Workspace::Impl {
    std::uint64_t systemId = 0;
    std::vector<std::vector<float>> volumes;  // ore-vein density/richness over the chunk volume, one buffer per slot
    std::vector<std::uint8_t> condPossible;   // per condition: false for a biome condition that cannot match anywhere in this chunk
    std::vector<std::uint32_t> condStamp;     // per condition: stamp of the cached noise value
    std::vector<double> condValue;
    // A noise asked at every block (is_3d): the half of its work that is one for a whole column, and the half that is one for a height (kept: a height is the
    // same in every chunk). Sulfur caves ask one all the way down: 14 % of the worker's time there (test Dolphin, 2026-12-22).
    struct BlockNoise {
        std::uint32_t stamp = 0;                          // the column `column` is of
        std::vector<PerlinNoise::Column> column;          // a layer each
        std::vector<PerlinNoise::Height> heights;         // [layer * height + y - minY]
        int runRow = -1;                                  // the layer of kLayer blocks of the column that `run` is of
        std::array<float, static_cast<std::size_t>(kLayer)> run{};
        std::vector<std::array<float, 2>> boxes;          // the least and the most in each box of 4 x kLayer x 4 blocks of the chunk (the least NaN: not asked yet)
    };
    std::vector<BlockNoise> blockNoises;                  // per condition
    DeepZone deep, buried;                      // for the condPossible they were made with
    std::vector<std::int32_t> depths;           // the stone depth conditions that `buried` counts as not met
    std::vector<std::uint8_t> deepFor;
    // The children of every sequence without those that wait for a biome the chunk has not got (each block asked them all), for the same
    // condPossible: a sequence's start where they start in childIndex, and `liveCount` says how many are left, by rule.
    std::vector<LiveChild> live;
    std::vector<std::int32_t> liveCount;
    std::vector<DensityCells> volumeCells;      // by volume: its cells without a vein (their values are not written)
    std::vector<std::uint8_t> filled;  // (per slot: made for this chunk)
};

struct MaterialSystem::Impl {
    // ---- settings
    int minY = -64, height = 384, seaLevel = 63;
    const NoiseRouter* router = nullptr;
    const BlockRegistry* blocks = nullptr;
    const BlockFacts* facts = nullptr;
    std::shared_ptr<const BiomeRegistry> biomeRegistry;
    std::uint64_t id = 0;
    std::filesystem::path worldgenDir;

    // ---- random sources and noises
    AnyPositionalFactory root;                 // RandomState.random, of whichever kind the settings use
    XoroshiroPositionalRandomFactory rootX;    // (the clay bands of the badlands, which only the Overworld has, need the Xoroshiro one)
    const NormalNoise *surfaceNoise = nullptr, *secondaryNoise = nullptr, *clayOffsetNoise = nullptr;
    const NormalNoise *badlandsSurface = nullptr, *badlandsPillar = nullptr, *badlandsRoof = nullptr;
    const NormalNoise *icebergSurface = nullptr, *icebergPillar = nullptr, *icebergRoof = nullptr;
    std::array<Block, kBandCount> bands{};
    Block defaultBlock = Block::Air, snowBlock = Block::Air, packedIce = Block::Air;
    int defaultBlockType = -1, waterBlockType = -1, dirtType = -1, bedrockType = -1;
    BiomeId erodedBadlands = kNoBiome, frozenOcean = kNoBiome, deepFrozenOcean = kNoBiome;

    // ---- the compiled rule tree
    std::vector<RuleNode> rules;
    std::vector<CondNode> conds;
    std::vector<std::int32_t> childIndex;
    std::vector<OreVein> veins;
    std::vector<VolumeSlot> volumeSlots;  // unique density functions evaluated over (part of) the chunk volume
    std::int32_t rootRule = -1;
    std::vector<Reach> childReach;  // (parallel to childIndex)
    enum class Flat { NoBlock, Gives, Unknown };
    // `depths`: null under the preliminary surface; else the zone is `buried`, and it takes the stone depth conditions met.
    [[nodiscard]] Flat flattenDeep(std::int32_t ri, int y, const std::vector<std::uint8_t>& condPossible, DeepRule& out, std::vector<std::int32_t>* depths) const {
        const RuleNode& r = rules[static_cast<std::size_t>(ri)];
        switch (r.kind) {
            case RuleKind::BlockResult: out.block = r.block; return Flat::Gives;
            case RuleKind::OreVein: {
                const OreVein& v = veins[static_cast<std::size_t>(r.a)];
                if (y < v.yLo || y > v.yHi) return Flat::NoBlock;
                if (out.count == out.steps.size() || r.a > 32767) return Flat::Unknown;
                out.steps[out.count++] = {.vein = static_cast<std::int16_t>(r.a)};
                return Flat::NoBlock;
            }
            case RuleKind::Sequence:
                for (std::int32_t i = 0; i < r.b; ++i) {
                    const Reach& reach = childReach[static_cast<std::size_t>(r.a + i)];
                    if (y < reach.lo || y > reach.hi || (reach.abovePreliminary && depths == nullptr)) continue;
                    if (const Flat f = flattenDeep(childIndex[static_cast<std::size_t>(r.a + i)], y, condPossible, out, depths); f != Flat::NoBlock) return f;
                }
                return Flat::NoBlock;
            case RuleKind::Condition: {
                const CondNode* n = &conds[static_cast<std::size_t>(r.a)];
                bool want = true;
                for (; n->kind == CondKind::Not; n = &conds[static_cast<std::size_t>(n->child)]) want = !want;
                bool value;
                if (n->kind == CondKind::AbovePreliminarySurface) value = depths != nullptr;
                else if (n->kind == CondKind::StoneDepth && depths != nullptr) {
                    value = false;
                    const auto ci = static_cast<std::int32_t>(n - conds.data());
                    if (std::find(depths->begin(), depths->end(), ci) == depths->end()) depths->push_back(ci);
                }
                else if (n->kind == CondKind::Biome && !condPossible[static_cast<std::size_t>(n - conds.data())]) value = false;
                else if (n->kind == CondKind::YAbove && !n->flagA && n->i1 == 0) value = y >= n->i0;
                else if (n->kind == CondKind::VerticalGradient && y <= n->i0) value = true;
                else if (n->kind == CondKind::VerticalGradient && y >= n->i1) value = false;
                else {  // (its answer does not matter where nothing under it can give a block)
                    DeepRule inside;
                    const Flat f = flattenDeep(r.b, y, condPossible, inside, depths);
                    if (f == Flat::NoBlock && inside.count == 0) return Flat::NoBlock;
                    if ((n->kind != CondKind::VerticalGradient && !(n->kind == CondKind::NoiseThreshold && n->flagA)) || f != Flat::Gives || inside.count != 0 || out.count == out.steps.size() || n - conds.data() > 32767) return Flat::Unknown;
                    out.steps[out.count++] = {.gate = static_cast<std::int16_t>(n - conds.data()), .when = want, .block = inside.block};
                    return Flat::NoBlock;
                }
                return value == want ? flattenDeep(r.b, y, condPossible, out, depths) : Flat::NoBlock;
            }
            case RuleKind::Bandlands: break;
        }
        return Flat::Unknown;
    }

    // ---- per-column / per-block evaluation context
    struct Ctx {
        const Impl* m = nullptr;
        Workspace::Impl* ws = nullptr;
        const SurfaceTarget* t = nullptr;
        // column
        int lx = 0, lz = 0, x = 0, z = 0;
        int surfaceDepth = 0, gradX = 0, gradZ = 0, minSurface = 0;
        double secondary = 0.0;
        bool secondaryValid = false;
        std::uint32_t columnStamp = 0;
        // block
        int y = 0, above = 0, below = 0, waterHeight = std::numeric_limits<int>::min();
        BiomeId biome = 0;
        bool biomeValid = false;
        std::uint32_t blockStamp = 0;

        BiomeId getBiome() {
            if (!biomeValid) {
                biome = t->biomes->biomeAt(x, y, z);
                biomeValid = true;
            }
            return biome;
        }
        double getSecondary() {
            if (!secondaryValid) {
                secondary = static_cast<double>(m->secondaryNoise->get(static_cast<double>(x), 0.0, static_cast<double>(z)));
                secondaryValid = true;
            }
            return secondary;
        }
    };

    [[nodiscard]] Block bandAt(int x, int y, int z) const {
        // Math.round(noise * 4.0f): a float multiply, rounded half up
        const float scaled = clayOffsetNoise->get(static_cast<double>(x), 0.0, static_cast<double>(z)) * 4.0f;
        const int off = static_cast<int>(std::floor(static_cast<double>(scaled) + 0.5));
        return bands[static_cast<std::size_t>(floorMod(y + off + kBandCount, kBandCount))];
    }

    [[nodiscard]] float biomeTemperature(BiomeId b, int x, int y, int z) const {
        const BiomeInfo& info = biomeRegistry->info(b);
        const BiomeTemperatureNoise& noise = BiomeTemperatureNoise::instance();
        const float base = info.temperatureModifier == TemperatureModifier::Frozen ? noise.frozen(x, z, info.temperature) : info.temperature;
        return noise.lapse(base, x, y, z, seaLevel);
    }

    // noise.get(c.x, c.y, c.z), with what is known of the column and the height.
    [[nodiscard]] float blockNoise(const NormalNoise& noise, Workspace::Impl::BlockNoise& b, const Ctx& c) const {
        const std::size_t layers = noise.layerCount();
        if (b.column.empty()) {
            b.column.resize(layers);
            b.heights.resize(layers * static_cast<std::size_t>(height));
            for (std::size_t l = 0; l < layers; ++l) {
                for (int i = 0; i < height; ++i) b.heights[l * static_cast<std::size_t>(height) + static_cast<std::size_t>(i)] = noise.layerNoise(l).height(static_cast<double>(minY + i) * noise.layerFrequency(l));
            }
        }
        if (b.stamp != c.columnStamp) {
            noise.column(static_cast<double>(c.x), static_cast<double>(c.z), b.column.data());
            b.stamp = c.columnStamp;
            b.runRow = -1;
        }
        if (c.y < minY || c.y >= minY + height) return noise.get(b.column.data(), static_cast<double>(c.y));
        // (the blocks of a layer together: who asks at one block mostly asks at the ones under it)
        const int at = c.y - minY, row = at / kLayer, count = std::min(kLayer, height - row * kLayer);
        if (b.runRow != row) {
            b.runRow = row;
            b.run.fill(0.0f);
            for (std::size_t l = 0; l < layers; ++l) {
                noise.layerNoise(l).addRows(b.column[l], &b.heights[l * static_cast<std::size_t>(height) + static_cast<std::size_t>(row * kLayer)], (1u << count) - 1, noise.layerAmplitude(l), b.run.data());
            }
        }
        return b.run[static_cast<std::size_t>(at - row * kLayer)];
    }

    // The least and the most of such a noise in the block's box: most conditions on it are settled by that.
    [[nodiscard]] const std::array<float, 2>& boxOf(const NormalNoise& noise, Workspace::Impl::BlockNoise& b, const Ctx& c, int y) const {
        const int row = (y - minY) / kLayer;
        std::array<float, 2>& box = b.boxes[static_cast<std::size_t>((c.lx >> 2) + 4 * (c.lz >> 2) + 16 * row)];
        if (box[0] != box[0]) {
            const int x = c.x & ~3, z = c.z & ~3, bottom = minY + row * kLayer;
            noise.range(x, x + 3, bottom, bottom + kLayer - 1, z, z + 3, box[0], box[1]);
        }
        return box;
    }
    // Whether such a condition holds in all of the block's box (1), in none of it (-1), or it has to be asked at the block (0).
    [[nodiscard]] int inBox(std::int32_t ci, const Ctx& c, int y) const {
        const CondNode& n = conds[static_cast<std::size_t>(ci)];
        if (y < minY || y >= minY + height) return 0;
        const std::array<float, 2>& box = boxOf(*n.noise, c.ws->blockNoises[static_cast<std::size_t>(n.child < 0 ? ci : n.child)], c, y);
        if (static_cast<double>(box[1]) < n.d0 || static_cast<double>(box[0]) > n.d1) return -1;
        return static_cast<double>(box[0]) >= n.d0 && static_cast<double>(box[1]) <= n.d1 ? 1 : 0;
    }

    // The stone depth up to which such a condition holds in the column.
    [[nodiscard]] int depthOf(const CondNode& n, Ctx& c) const {
        const int secondary = n.i1 == 0 ? 0 : javaD2I(mapD(c.getSecondary(), -1.0, 1.0, 0.0, static_cast<double>(n.i1)));
        return 1 + n.i0 + (n.flagA ? c.surfaceDepth : 0) + secondary;
    }

    [[nodiscard]] bool test(std::int32_t ci, Ctx& c) const {
        const CondNode& n = conds[static_cast<std::size_t>(ci)];
        switch (n.kind) {
            case CondKind::Biome: {
                if (!c.ws->condPossible[static_cast<std::size_t>(ci)]) return false;
                const BiomeId b = c.getBiome();
                return b < 256 && ((n.biomes[b >> 6] >> (b & 63)) & 1u) != 0;
            }
            case CondKind::StoneDepth: return (n.flagB ? c.below : c.above) <= depthOf(n, c);
            case CondKind::YAbove: return c.y + (n.flagA ? c.above : 0) >= n.i0 + c.surfaceDepth * n.i1;
            case CondKind::Water:
                return c.waterHeight == std::numeric_limits<int>::min() || c.y + (n.flagA ? c.above : 0) >= c.waterHeight + n.i0 + c.surfaceDepth * n.i1;
            case CondKind::VerticalGradient: {
                if (c.y <= n.i0) return true;
                if (c.y >= n.i1) return false;
                const double t = mapD(static_cast<double>(c.y), static_cast<double>(n.i0), static_cast<double>(n.i1), 1.0, 0.0);
                AnyRandom r = n.factory.makeAt(c.x, c.y, c.z);
                return static_cast<double>(r.nextFloat()) < t;
            }
            case CondKind::NoiseThreshold: {
                if (n.flagA) {
                    if (const int all = inBox(ci, c, c.y); all != 0) return all > 0;
                }
                double v;
                const auto keeper = static_cast<std::size_t>(n.child < 0 ? ci : n.child);  // (the sulfur caves' bands ask one noise three times a block)
                std::uint32_t& stamp = c.ws->condStamp[keeper];
                const std::uint32_t want = n.flagA ? c.blockStamp : c.columnStamp;
                if (stamp == want) {
                    v = c.ws->condValue[keeper];
                } else {
                    v = static_cast<double>(n.flagA ? blockNoise(*n.noise, c.ws->blockNoises[keeper], c) : n.noise->get(static_cast<double>(c.x), 0.0, static_cast<double>(c.z)));
                    stamp = want;
                    c.ws->condValue[keeper] = v;
                }
                return v >= n.d0 && v <= n.d1;
            }
            case CondKind::Not: return !test(n.child, c);
            case CondKind::Steep: return c.gradX <= -4 || c.gradZ >= 4;
            case CondKind::Hole: return c.surfaceDepth <= 0;
            case CondKind::AbovePreliminarySurface: return c.y >= c.minSurface;
            case CondKind::Temperature: return !(biomeTemperature(c.getBiome(), c.x, c.y, c.z) >= 0.15f);  // coldEnoughToSnow
        }
        return false;
    }

    // Whether a volume's cell with that block (from its corner) is below 0 throughout.
    [[nodiscard]] static bool noVein(const DensityCells& cells, int x, int y, int z) {
        return cells.known && (cells.empty[cells.column(x, z)] >> (y >> cells.shiftY) & 1u) != 0;
    }
    // A vein's density over the chunk (the game reads its buffered volume sample inside the chunk): only the y range a vein
    // can exist in, and only once something asks.
    const DensityCells& volumeOf(std::size_t slot, Workspace::Impl& w, const SurfaceTarget& t) const {
        const VolumeSlot& s = volumeSlots[slot];
        if (!w.filled[slot] && s.size > 0) {
            w.filled[slot] = 1;
            DensityVolume vol;
            vol.sizeX = 16;
            vol.sizeY = s.size;
            vol.sizeZ = 16;
            vol.minX = t.chunkX * 16;
            vol.minY = s.base;
            vol.minZ = t.chunkZ * 16;
            w.volumes[slot].resize(vol.size());
            s.fn.fillVolume(vol, w.volumes[slot].data(), DensityWant{.emptyFrom = s.base, .cells = &(w.volumeCells[slot] = DensityCells{})});  // (a vein is where it is above 0)
        }
        return w.volumeCells[slot];
    }
    [[nodiscard]] Block applyOre(const OreVein& v, Ctx& c) const {
        if (c.y < v.yLo || c.y > v.yHi) return kNone;  // the density is a constant <= 0 out there
        const VolumeSlot& ds = volumeSlots[static_cast<std::size_t>(v.densitySlot)];
        if (noVein(volumeOf(static_cast<std::size_t>(v.densitySlot), *c.ws, *c.t), c.lx, c.y - ds.base, c.lz)) return kNone;
        const std::size_t column = static_cast<std::size_t>(c.lx) + 16u * static_cast<std::size_t>(c.lz);
        const float solid = c.ws->volumes[static_cast<std::size_t>(v.densitySlot)][static_cast<std::size_t>(c.y - ds.base) + static_cast<std::size_t>(ds.size) * column];
        if (solid <= 0.0f) return kNone;
        AnyRandom r = v.factory.makeAt(c.x, c.y, c.z);
        if (r.nextFloat() > solid) return kNone;
        const float rich = v.richness.compute(c.x, c.y, c.z);
        if (r.nextFloat() < rich && v.gap.compute(c.x, c.y, c.z) < 0.0f) return r.nextFloat() < v.rawChance ? v.raw : v.ore;
        return v.filler;
    }

    // Whether a rule can give a block anywhere in a chunk with those biomes.
    [[nodiscard]] bool canGive(std::int32_t ri, const std::vector<std::uint8_t>& condPossible) const {
        const RuleNode& r = rules[static_cast<std::size_t>(ri)];
        if (r.kind == RuleKind::Condition) return condPossible[static_cast<std::size_t>(r.a)] != 0 && canGive(r.b, condPossible);
        if (r.kind != RuleKind::Sequence) return true;
        for (std::int32_t i = 0; i < r.b; ++i) {
            if (canGive(childIndex[static_cast<std::size_t>(r.a + i)], condPossible)) return true;
        }
        return false;
    }
    void findLive(Workspace::Impl& w) const {
        w.live.resize(childIndex.size());
        w.liveCount.assign(rules.size(), 0);
        for (std::size_t ri = 0; ri < rules.size(); ++ri) {
            const RuleNode& r = rules[ri];
            if (r.kind != RuleKind::Sequence) continue;
            std::int32_t& n = w.liveCount[ri];
            for (std::int32_t i = r.a; i < r.a + r.b; ++i) {
                if (canGive(childIndex[static_cast<std::size_t>(i)], w.condPossible)) w.live[static_cast<std::size_t>(r.a + n++)] = {childIndex[static_cast<std::size_t>(i)], childReach[static_cast<std::size_t>(i)]};
            }
        }
    }

    [[nodiscard]] Block apply(std::int32_t ri, Ctx& c) const {
        const RuleNode& r = rules[static_cast<std::size_t>(ri)];
        switch (r.kind) {
            case RuleKind::Sequence: {
                const LiveChild* kid = c.ws->live.data() + r.a;
                for (const LiveChild* const end = kid + c.ws->liveCount[static_cast<std::size_t>(ri)]; kid != end; ++kid) {
                    if (c.y < kid->reach.lo || c.y > kid->reach.hi || (kid->reach.abovePreliminary && c.y < c.minSurface)) continue;
                    const Block b = apply(kid->rule, c);
                    if (b != kNone) return b;
                }
                return kNone;
            }
            case RuleKind::Condition: return test(r.a, c) ? apply(r.b, c) : kNone;
            case RuleKind::BlockResult: return r.block;
            case RuleKind::Bandlands: return bandAt(c.x, c.y, c.z);
            case RuleKind::OreVein: return applyOre(veins[static_cast<std::size_t>(r.a)], c);
        }
        return kNone;
    }

    // ---- block access helpers over the dense chunk array
    [[nodiscard]] bool isAirAt(const SurfaceTarget& t, int lx, int lz, int y) const {
        if (y < minY || y >= minY + height) return true;  // outside the chunk: void air
        return facts->isAir(t.blocks[static_cast<std::size_t>(y - minY) + static_cast<std::size_t>(height) * (static_cast<std::size_t>(lx) + 16u * static_cast<std::size_t>(lz))]);
    }
    [[nodiscard]] Block blockAt(const SurfaceTarget& t, int lx, int lz, int y) const {
        if (y < minY || y >= minY + height) return Block::Air;
        return t.blocks[static_cast<std::size_t>(y - minY) + static_cast<std::size_t>(height) * (static_cast<std::size_t>(lx) + 16u * static_cast<std::size_t>(lz))];
    }
    [[nodiscard]] bool isStone(Block b) const { return !facts->isAir(b) && !facts->isFluid(b); }
    [[nodiscard]] bool isWater(Block b) const { return blocks->state(b).block == waterBlockType; }
    [[nodiscard]] bool isDefaultBlock(Block b) const { return blocks->state(b).block == defaultBlockType; }

    // ChunkAccess.setBlockState for a ProtoChunk, with the live WORLD_SURFACE_WG heightmap update (Heightmap.update).
    void setBlock(const SurfaceTarget& t, int lx, int lz, int y, Block b) const {
        if (y < minY || y >= minY + height) return;
        Block* col = t.blocks + static_cast<std::size_t>(height) * (static_cast<std::size_t>(lx) + 16u * static_cast<std::size_t>(lz));
        col[y - minY] = b;
        std::int16_t& first = t.worldSurface[lx + 16 * lz];
        const int i = first;
        if (y <= i - 2) return;
        if (!facts->isAir(b)) {
            if (y >= i) first = static_cast<std::int16_t>(y + 1);
        } else if (i - 1 == y) {
            for (int j = y - 1; j >= minY; --j) {
                if (!facts->isAir(col[j - minY])) {
                    first = static_cast<std::int16_t>(j + 1);
                    return;
                }
            }
            first = static_cast<std::int16_t>(minY);
        }
    }

    // ---- eroded badlands pillars
    void erodedBadlandsExtension(const SurfaceTarget& t, int lx, int lz, int x, int z, int heightAbove) const {
        const double surf = std::fabs(static_cast<double>(badlandsSurface->get(static_cast<double>(x), 0.0, static_cast<double>(z))) * 8.25);
        const double pill = static_cast<double>(badlandsPillar->get(static_cast<double>(x) * 0.2, 0.0, static_cast<double>(z) * 0.2) * 15.0f);
        const double d1 = std::min(surf, pill);
        if (d1 <= 0.0) return;
        const double roof = std::fabs(static_cast<double>(badlandsRoof->get(static_cast<double>(x) * 0.75, 0.0, static_cast<double>(z) * 0.75)) * 1.5);
        const double d5 = 64.0 + std::min(d1 * d1 * 2.5, std::ceil(roof * 50.0) + 24.0);
        const int top = javaFloor(d5);
        if (heightAbove > top) return;
        for (int y = top; y >= minY; --y) {
            const Block s = blockAt(t, lx, lz, y);
            if (isDefaultBlock(s)) break;
            if (isWater(s)) return;
        }
        for (int y = top; y >= minY && isAirAt(t, lx, lz, y); --y) setBlock(t, lx, lz, y, defaultBlock);
    }

    // ---- frozen ocean icebergs
    void frozenOceanExtension(const SurfaceTarget& t, int minSurfaceLevel, BiomeId biome, int lx, int lz, int x, int z, int heightAbove) const {
        const double surf = std::fabs(static_cast<double>(icebergSurface->get(static_cast<double>(x), 0.0, static_cast<double>(z))) * 8.25);
        const double pill = static_cast<double>(icebergPillar->get(static_cast<double>(x) * 1.28, 0.0, static_cast<double>(z) * 1.28) * 15.0f);
        const double d1 = std::min(surf, pill);
        if (d1 <= 1.8) return;
        const double roof = std::fabs(static_cast<double>(icebergRoof->get(static_cast<double>(x) * 1.17, 0.0, static_cast<double>(z) * 1.17)) * 1.5);
        double top = std::min(d1 * d1 * 1.2, std::ceil(roof * 40.0) + 14.0);
        if (biomeTemperature(biome, x, seaLevel, z) > 0.1f) top -= 2.0;  // shouldMeltFrozenOceanIcebergSlightly
        if (top <= 2.0) return;
        const double water = static_cast<double>(seaLevel) - top - 7.0;
        top += static_cast<double>(seaLevel);
        const double topCopy = top;
        AnyRandom r = root.makeAt(x, 0, z);
        const int snowRun = 2 + r.nextInt(4);
        const int snowStart = seaLevel + 18 + r.nextInt(10);
        int k = 0;
        for (int y = std::max(heightAbove, javaD2I(topCopy) + 1); y >= minSurfaceLevel; --y) {
            const Block b = blockAt(t, lx, lz, y);
            const bool place = (facts->isAir(b) && y < javaD2I(topCopy) && r.nextDouble() > 0.01) ||
                               (isWater(b) && y > javaD2I(water) && y < seaLevel && r.nextDouble() > 0.15);
            if (place) {
                const bool cut = t.carved != nullptr && y < minY + height && t.carved->at(t.carved->index(lx, y, lz));  // (a carved cell stays as it is)
                if (k <= snowRun && y > snowStart) {
                    if (!cut) setBlock(t, lx, lz, y, snowBlock);
                    ++k;
                } else if (!cut) {
                    setBlock(t, lx, lz, y, packedIce);
                }
            }
        }
    }
};

// ===============================================================================================================
// Compilation of the JSON rule tree

}  // namespace falcon::worldgen
