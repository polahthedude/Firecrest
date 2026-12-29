#pragma once

// Biomes (26.3), bit for bit:
//   * BiomeRegistry   data/<namespace>/worldgen/biome/*.json  -> compact ids, climate and colour facts for tints
//   * climate::       the multi-noise parameter list (biome-parameters/overworld.json), its quantisation, the 19-way
//                     R-tree the game searches (with its per-thread "last result" cache)
//   * ClimateSampler  the six climate density functions of the noise router at a quart position
//   * BiomeSource     quart-resolution biomes (what a chunk stores) and BiomeManager's zoomed block-resolution biomes
//                     (fiddled-distance LCG seeded with SHA-256 of the world seed)
//
// Everything reads the game's JSON at runtime; only algorithms are code.

#include "falcon/util/packed_key_hash.hpp"
#include "falcon/worldgen/noise_router.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon::worldgen {

// ---------------------------------------------------------------------------------------------------------------
// SHA-256 (FIPS 180-4) and BiomeManager.obfuscateSeed
[[nodiscard]] std::array<std::uint8_t, 32> sha256(const void* data, std::size_t size);
// Guava Hashing.sha256().hashLong(seed).asLong(): the digest of the 8 little-endian bytes of the seed, its first 8
// bytes read little-endian. This is the seed of the biome zoom (and the game sends it to clients).
[[nodiscard]] std::int64_t obfuscateSeed(std::int64_t seed);

// ---------------------------------------------------------------------------------------------------------------
// Biome registry
using BiomeId = std::uint16_t;
inline constexpr BiomeId kNoBiome = 0xFFFF;

enum class TemperatureModifier : std::uint8_t { None, Frozen };
enum class GrassColorModifier : std::uint8_t { None, DarkForest, Swamp };

struct BiomeInfo {
    std::string name;  // "ns:plains"
    float temperature = 0.5f;
    float downfall = 0.5f;
    TemperatureModifier temperatureModifier = TemperatureModifier::None;
    bool hasPrecipitation = true;
    // 0xRRGGBB colour overrides; unset means "derive from the colour maps" (grass, foliage) or the game's default.
    std::optional<std::uint32_t> waterColor, foliageColor, dryFoliageColor, grassColor;
    std::optional<std::uint32_t> skyColor, fogColor, waterFogColor;
    GrassColorModifier grassColorModifier = GrassColorModifier::None;
    std::vector<std::string> carvers;   // its carvers, in the order that gives each its random numbers
    std::vector<std::string> features;  // its placed features, every generation step together ("patch_pumpkin": without "minecraft:")
    std::vector<std::vector<std::string>> featureSteps;  // the same by generation step, in the file's order (what the game's feature order is built from)
};

class BiomeRegistry {
public:
    // Reads every <biomeDir>/*.json. Ids are assigned in sorted-name order (stable for a given data set), 0..size()-1.
    // nullptr and `error` on failure (also when there are more than 255 biomes: chunk storage uses one byte per cell).
    [[nodiscard]] static std::shared_ptr<const BiomeRegistry> load(const std::filesystem::path& biomeDir, std::string& error);

    [[nodiscard]] std::size_t size() const { return biomes_.size(); }
    [[nodiscard]] const BiomeInfo& info(BiomeId id) const { return biomes_[id < biomes_.size() ? id : 0]; }
    [[nodiscard]] const std::string& name(BiomeId id) const { return info(id).name; }
    // "ns:plains" or "plains"; kNoBiome when unknown.
    [[nodiscard]] BiomeId find(std::string_view name) const;

private:
    std::vector<BiomeInfo> biomes_;
    std::vector<std::pair<std::string, BiomeId>> byName_;  // sorted by name
};
// Every biome's name, in the order of the ids (WorldEdits::nameBiomes).
[[nodiscard]] inline std::vector<std::string> biomeNamesOf(const BiomeRegistry& biomes) {
    std::vector<std::string> names;
    for (std::size_t i = 0; i < biomes.size(); ++i) names.push_back(biomes.name(static_cast<BiomeId>(i)));
    return names;
}

// ---------------------------------------------------------------------------------------------------------------
// Multi-noise climate: parameters, quantisation, search
namespace climate {

inline constexpr int kDims = 7;  // temperature, humidity, continentalness, erosion, depth, weirdness, offset
inline constexpr int kDepthDim = 4;

// Climate.quantizeCoord: (long)(f * 10000.0f), the multiply rounded to float.
[[nodiscard]] std::int64_t quantize(float f);

struct Parameter {
    std::int64_t min = 0;
    std::int64_t max = 0;
    // Since 26.4.1 the upper end is outside the range: a value at it is 1 away, also where min is max.
    [[nodiscard]] std::int64_t distance(std::int64_t v) const {
        const std::int64_t d1 = v - max + 1;
        const std::int64_t d2 = min - v;
        return d1 > 0 ? d1 : (d2 > 0 ? d2 : 0);
    }
};

struct ParameterPoint {
    Parameter space[kDims];  // T, H, C, E, D, W, offset
};

struct TargetPoint {
    std::int64_t temperature = 0, humidity = 0, continentalness = 0, erosion = 0, depth = 0, weirdness = 0;
    [[nodiscard]] std::array<std::int64_t, kDims> toArray() const { return {temperature, humidity, continentalness, erosion, depth, weirdness, 0}; }
    bool operator==(const TargetPoint&) const = default;
};

// ParameterPoint.fitness: the sum of the squared per-axis distances.
[[nodiscard]] std::int64_t fitness(const ParameterPoint& p, const TargetPoint& t);

struct ParameterList {
    std::vector<ParameterPoint> points;
    std::vector<BiomeId> biomes;  // same order as the file
};

// biome-parameters/<preset>.json: {"biomes": [{"biome": id, "parameters": {temperature, humidity, ...}}]}
[[nodiscard]] bool parseParameterList(const JsonValue& json, const BiomeRegistry& registry, ParameterList& out, std::string& error);
[[nodiscard]] bool loadParameterList(const std::filesystem::path& file, const BiomeRegistry& registry, ParameterList& out, std::string& error);

// Climate.RTree (19 children per node). search() mirrors the game: the previous result of the calling thread seeds the
// search and wins exact fitness ties, so the caller owns that state (RTreeCache) and passes it in.
struct RTreeCache {
    std::int32_t lastLeaf = -1;
    std::array<std::int32_t, 8> groupLeaf = {-1, -1, -1, -1, -1, -1, -1, -1};  // searchColumn's: the last column's best leaf of each depth group
};

class RTree {
public:
    static constexpr int kChildrenPerNode = 19;
    RTree() = default;
    explicit RTree(const ParameterList& list);

    // The game's search: the biome of the best leaf, seeded with (and updating) the thread's previous result. On an exact
    // fitness tie the previous result, or else the leaf met first in depth-first order, wins, so the answer for a tie
    // depends on the order of the queries (the game itself is not deterministic there). Thread-safe with one cache per thread.
    [[nodiscard]] BiomeId search(const TargetPoint& t, RTreeCache& cache) const;
    // The leaf (index into the list the tree was built from) instead of its biome.
    [[nodiscard]] std::int32_t searchLeaf(const TargetPoint& t, RTreeCache& cache) const;
    // The same minimum-fitness leaf wherever the fitness is unique, but exact ties go to the leaf met first in depth-first
    // order whatever the previous query was: a pure function of the target (the cache only makes it faster). This is what
    // BiomeSource uses, so a chunk comes out the same however often or in whatever order it is generated.
    [[nodiscard]] std::int32_t searchLeafCanonical(const TargetPoint& t, RTreeCache& cache) const;
    [[nodiscard]] BiomeId searchCanonical(const TargetPoint& t, RTreeCache& cache) const;
    // searchCanonical for `count` targets that differ only in depth (a column of the world): the same answers. The leaves have only a few different
    // depth ranges (the Overworld: the surface, the ground under it, the caves ...), so one walk of the tree finds the best leaf of each range by
    // the other parameters, and a target's answer is the best of those few once its depth is added.
    void searchColumn(const TargetPoint& t, const std::int64_t* depths, int count, BiomeId* out, RTreeCache& cache) const;
    [[nodiscard]] BiomeId biomeOfLeaf(std::int32_t leaf) const { return leaf < 0 ? kNoBiome : nodes_[static_cast<std::size_t>(leaf)].biome; }
    // Index of the first leaf with the minimum fitness (Climate.ParameterList.findValueBruteForce); tests and tie checks.
    [[nodiscard]] static std::int32_t bruteForce(const ParameterList& list, const TargetPoint& t);

    [[nodiscard]] std::size_t leafCount() const { return leafCount_; }
    [[nodiscard]] int depth() const { return depth_; }
    [[nodiscard]] std::size_t memoryBytes() const;

private:
    // The search runs in doubles: the bounds and targets are whole numbers far below 2^24 (climate values times 10000), so every
    // difference, square and sum is exact and the answers are the int64 ones; a 32-bit CPU (the Wii's) does doubles much faster.
    struct Node {
        float lo[kDims];  // (the parameters are whole numbers within +-2^24, which a float holds exactly: the same distances as
        float hi[kDims];  // doubles, at 72 bytes a node instead of 128)
        std::int32_t first = 0;    // children: childIndex_[first .. first + count)
        std::int32_t count = 0;    // 0: a leaf
        std::int32_t minRank = 0;  // the lowest depth-first rank among the leaves below (a leaf: its own rank)
        BiomeId biome = kNoBiome;
    };
    [[nodiscard]] static double distance(const Node& n, const double* t);
    // The same, but it may stop as soon as the sum is past `limit` (returning a value past it): a box that far can neither win nor tie.
    [[nodiscard]] static double distanceUpTo(const Node& n, const double* t, double limit);
    [[nodiscard]] std::int32_t searchNode(std::int32_t node, const double* t, std::int32_t best) const;
    void descendCanonical(std::int32_t node, const double* t, std::int32_t& best, double& bestDist) const;
    struct GroupBest {
        std::array<std::int32_t, 8> leaf;
        std::array<double, 8> dist;
    };
    void descendColumn(std::int32_t node, const double* t, GroupBest& best) const;

    struct DepthRange {
        float lo, hi;
        bool operator==(const DepthRange&) const = default;
    };
    std::vector<DepthRange> depthGroups_;   // the leaves' different depth ranges; empty when there are more than 8 (searchColumn searches each target)
    std::vector<std::uint8_t> groupMask_;   // per node: the groups of the leaves below it, a bit each
    std::vector<Node> nodes_;               // leaves first (in list order), then sub-trees
    std::vector<std::int32_t> childIndex_;
    std::int32_t root_ = -1;
    std::size_t leafCount_ = 0;
    int depth_ = 0;
};

}  // namespace climate

// ---------------------------------------------------------------------------------------------------------------
// The six climate density functions of a router, evaluated together at a quart position (one evaluator, so the
// noises shared between them are computed once). Not thread-safe: one sampler per thread.
class ClimateSampler {
public:
    explicit ClimateSampler(const NoiseRouter& router);
    // Climate.Sampler.sample(qx, qy, qz): the functions at block (qx*4, qy*4, qz*4), each quantised.
    [[nodiscard]] climate::TargetPoint sample(int qx, int qy, int qz);
    // The same for `count` quarts of a column from qy up, worked out together.
    void sampleColumn(int qx, int qy, int qz, int count, climate::TargetPoint* out);
    // Same, but the six raw float values (T, H, C, E, D, W) at a block position.
    void sampleFloats(int x, int y, int z, float out[6]);

private:
    const NoiseRouter* router_;
    DensityEvaluator evaluator_;
    std::vector<float> column_;
};

// ---------------------------------------------------------------------------------------------------------------
// The biomes a chunk stores: one id per 4x4x4-block cell, 4 x 96 x 4 cells for a 16 x 384 x 16 chunk.
struct ChunkBiomes {
    static constexpr int kQuartsXZ = 4;
    static constexpr int kQuartsY = 96;
    static constexpr int kMinQuartY = -16;  // quart y of the bottom cell (block y -64)
    static constexpr std::size_t kCells = static_cast<std::size_t>(kQuartsXZ) * kQuartsXZ * kQuartsY;
    std::array<std::uint8_t, kCells> ids{};  // index ((qz * 4 + qx) * 96 + qyIndex): vertical runs are contiguous

    [[nodiscard]] static constexpr std::size_t index(int qx, int qyIndex, int qz) { return (static_cast<std::size_t>(qz) * kQuartsXZ + static_cast<std::size_t>(qx)) * kQuartsY + static_cast<std::size_t>(qyIndex); }
    // Chunk-local quart x/z (0..3) and world quart y (-16..79; values outside are clamped, as the game does).
    [[nodiscard]] BiomeId at(int qx, int quartY, int qz) const {
        int qy = quartY - kMinQuartY;
        qy = qy < 0 ? 0 : (qy >= kQuartsY ? kQuartsY - 1 : qy);
        return ids[index(qx, qy, qz)];
    }
    // The cell holding chunk-local block x, z and world block y (no zoom).
    [[nodiscard]] BiomeId atBlock(int localX, int y, int localZ) const { return at(localX >> 2, y >> 2, localZ >> 2); }
};

// ---------------------------------------------------------------------------------------------------------------
class BiomeSource {
public:
    // Per-thread state: the climate sampler and the R-tree's last result. Create one per thread that queries.
    class Context {
    public:
        explicit Context(const BiomeSource& source);
        [[nodiscard]] std::uint64_t sourceId() const { return sourceId_; }
        [[nodiscard]] climate::RTreeCache& rtreeCache() { return cache_; }

    private:
        friend class BiomeSource;
        std::uint64_t sourceId_;
        std::unique_ptr<ClimateSampler> sampler_;
        climate::RTreeCache cache_;
    };

    // Multi-noise source: `parameterFile` is biome-parameters/overworld.json. `router` must outlive the source.
    [[nodiscard]] static std::unique_ptr<BiomeSource> create(const std::filesystem::path& parameterFile, std::shared_ptr<const BiomeRegistry> registry,
                                                              const NoiseRouter& router, std::int64_t seed, std::string& error);
    // The same from a list a data pack's dimension wrote out.
    [[nodiscard]] static std::unique_ptr<BiomeSource> createListed(std::shared_ptr<const BiomeRegistry> registry, climate::ParameterList list, const NoiseRouter& router,
                                                                    std::int64_t seed);
    // The Nether's biomes (MultiNoiseBiomeSourceParameterList.Preset.NETHER: five points on the temperature and humidity noises of the router) and the End's (TheEndBiomeSource:
    // the island in the middle, then highlands, midlands, small islands and barrens by the router's erosion).
    [[nodiscard]] static std::unique_ptr<BiomeSource> createNether(std::shared_ptr<const BiomeRegistry> registry, const NoiseRouter& router, std::int64_t seed, std::string& error);
    [[nodiscard]] static std::unique_ptr<BiomeSource> createEnd(std::shared_ptr<const BiomeRegistry> registry, const NoiseRouter& router, std::int64_t seed, std::string& error);
    // One biome everywhere (the "single biome" world type / ns:fixed).
    [[nodiscard]] static std::unique_ptr<BiomeSource> createFixed(std::shared_ptr<const BiomeRegistry> registry, BiomeId biome, std::int64_t seed, const NoiseRouter* router = nullptr);

    [[nodiscard]] const BiomeRegistry& registry() const { return *registry_; }
    [[nodiscard]] const std::shared_ptr<const BiomeRegistry>& registryPtr() const { return registry_; }
    [[nodiscard]] bool isFixed() const { return fixed_ != kNoBiome; }
    // A multi-noise source (the Overworld's, the Nether's): every quart cell from the climate search, so whole columns can be kept.
    [[nodiscard]] bool isMultiNoise() const { return fixed_ == kNoBiome && !end_; }
    // The biomes of quart column (qx, qz), from ChunkBiomes::kMinQuartY up (multi-noise sources only), into out[kQuartsY]. Kept by the
    // source for every context: the generator's and the decoration's are two on the same thread, and each worked out the columns again.
    void column(Context& ctx, int qx, int qz, std::uint8_t* out) const;
    [[nodiscard]] std::int64_t seed() const { return seed_; }
    [[nodiscard]] std::int64_t zoomSeed() const { return zoomSeed_; }
    [[nodiscard]] const climate::ParameterList& parameters() const { return list_; }
    // BiomeSource.possibleBiomes, in the source's own order (the order the game sorts the features by).
    [[nodiscard]] std::vector<BiomeId> possibleBiomes() const;
    [[nodiscard]] const climate::RTree& tree() const { return *tree_; }

    // ---- quart resolution (the biome a chunk stores for a 4x4x4 cell) -------------------------------------------
    // A pure function of the seed and the position: the R-tree answer, with exact fitness ties going to the first leaf in depth-first
    // order (RTree::searchCanonical) so chunks do not depend on generation order; the game itself answers ties by history.
    // The quart y is clamped to -16..79.
    [[nodiscard]] BiomeId noiseBiome(Context& ctx, int qx, int qy, int qz) const;
    [[nodiscard]] BiomeId noiseBiome(int qx, int qy, int qz) const;  // thread-local context
    [[nodiscard]] climate::TargetPoint sampleClimate(Context& ctx, int qx, int qy, int qz) const;
    // All 4 x 96 x 4 cells of a chunk (what NoiseBasedChunkGenerator.doCreateBiomes stores).
    void fillChunk(Context& ctx, int chunkX, int chunkZ, ChunkBiomes& out) const;

    // ---- block resolution (BiomeManager.getBiome: the zoom) ------------------------------------------------------
    struct QuartPos {
        int x, y, z;
    };
    // The quart cell BiomeManager.getBiome picks for a block position (before clamping y).
    [[nodiscard]] static QuartPos zoom(std::int64_t zoomSeed, int x, int y, int z);
    [[nodiscard]] QuartPos zoom(int x, int y, int z) const { return zoom(zoomSeed_, x, y, z); }
    // The same in two steps, for who asks about many blocks: a cell's random offsets (never 0), then the pick among the 8 cells from
    // ((x - 2) >> 2, (y - 2) >> 2, (z - 2) >> 2) on; corners[i]: +1 in x for i & 4, in y for i & 2, in z for i & 1.
    [[nodiscard]] static std::uint32_t zoomCorner(std::int64_t zoomSeed, int qx, int qy, int qz);
    [[nodiscard]] std::uint32_t zoomCorner(int qx, int qy, int qz) const { return zoomCorner(zoomSeed_, qx, qy, qz); }
    [[nodiscard]] static QuartPos zoomAmong(const std::uint32_t (&corners)[8], int x, int y, int z);
    [[nodiscard]] BiomeId biomeAt(Context& ctx, int x, int y, int z) const;
    [[nodiscard]] BiomeId biomeAt(int x, int y, int z) const;  // thread-local context
    // The same, through the context's column cache (a whole column of quarts is worked out at once): for many lookups close together,
    // as decoration makes round a chunk whose columns generation has just filled in.
    [[nodiscard]] BiomeId biomeAtNear(int x, int y, int z) const;

    // ---- spawn target --------------------------------------------------------------------------------------------
    // The thread-local context used by the convenience overloads.
    [[nodiscard]] Context& threadContext() const;

private:
    BiomeSource() = default;

    std::shared_ptr<const BiomeRegistry> registry_;
    const NoiseRouter* router_ = nullptr;
    climate::ParameterList list_;
    std::shared_ptr<const climate::RTree> tree_ = std::make_shared<const climate::RTree>();  // (shared: create() reads a file's once per run)
    BiomeId fixed_ = kNoBiome;
    bool end_ = false;  // TheEndBiomeSource
    BiomeId endBiomes_[5] = {kNoBiome, kNoBiome, kNoBiome, kNoBiome, kNoBiome};  // the_end, end_highlands, end_midlands, small_end_islands, end_barrens
    std::int64_t seed_ = 0;
    std::int64_t zoomSeed_ = 0;
    std::uint64_t id_ = 0;
    // Quart columns already worked out (all their cells): a chunk's border columns are its neighbours' own, so each is searched once.
    mutable std::mutex columnsMutex_;
    mutable std::unordered_map<std::uint64_t, std::array<std::uint8_t, ChunkBiomes::kQuartsY>, PackedKeyHash> columns_;
};

}  // namespace falcon::worldgen
