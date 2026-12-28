#pragma once

#include "falcon/assets/nbt.hpp"

// The game's placed features, read from its data and run with its seeding (docs/decoration-pipeline.md). Phases 1 to 4 are done:
// every overworld feature but the three that place structure templates (fossils, the desert well). A placed feature whose modifiers
// are not all done yet is skipped (each placed feature has a random of its own, so skipping one changes nothing for the others); a
// feature type not done yet places nothing.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/random.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

class BlockSupport;
class StructureSystem;
class BlockTags;
class CollisionShapes;

// WorldgenRandom over a Xoroshiro source: java.util.Random's methods made from next(bits), which takes the top bits of the
// source's nextLong (BitRandomSource), and LegacyRandomSource's Gaussian (which, as in the game, setSeed does not reset).
class WorldgenRandom {
public:
    void setSeed(std::int64_t seed) {
        const worldgen::Seed128 s = worldgen::upgradeSeedTo128bit(seed);
        gen_ = worldgen::Xoroshiro128PlusPlus(s.lo, s.hi);
    }
    [[nodiscard]] std::int32_t next(int bits) { return static_cast<std::int32_t>(gen_.nextLong() >> (64 - bits)); }
    [[nodiscard]] std::int32_t nextInt() { return next(32); }
    [[nodiscard]] std::int32_t nextInt(std::int32_t bound);
    [[nodiscard]] std::int64_t nextLong() {
        const std::int64_t hi = next(32), lo = next(32);
        return static_cast<std::int64_t>(static_cast<std::uint64_t>(hi) << 32) + lo;
    }
    [[nodiscard]] bool nextBoolean() { return next(1) != 0; }
    [[nodiscard]] float nextFloat() { return static_cast<float>(next(24)) * 5.9604645E-8f; }
    [[nodiscard]] double nextDouble() {
        const std::int64_t high = next(26);  // (two statements: C++ leaves the order of a + b's draws open, Java does not)
        const std::int64_t l = (high << 27) + next(27);
        return static_cast<double>(l) * static_cast<double>(1.110223E-16f);  // (the game's DOUBLE_MULTIPLIER is a float constant)
    }
    [[nodiscard]] double nextGaussian();
    [[nodiscard]] std::int32_t nextIntBetweenInclusive(std::int32_t lo, std::int32_t hi) { return nextInt(hi - lo + 1) + lo; }
    // WorldgenRandom.setDecorationSeed / setFeatureSeed.
    std::int64_t setDecorationSeed(std::int64_t worldSeed, std::int32_t minX, std::int32_t minZ);
    void setFeatureSeed(std::int64_t decorationSeed, std::int32_t index, std::int32_t step);

private:
    worldgen::Xoroshiro128PlusPlus gen_;
    bool haveNextGaussian_ = false;
    double nextGaussian_ = 0.0;
};

// The heightmaps features read: the two of the worldgen stages (as the terrain left them) and the four the feature step keeps up to
// date as blocks are placed.
enum class Heightmap : std::uint8_t { WorldSurfaceWG, OceanFloorWG, WorldSurface, OceanFloor, MotionBlocking, MotionBlockingNoLeaves };

// The blocks of the 3 x 3 chunks a feature run can reach (the one being decorated in the middle), and the run's own writes.
class DecorationRegion {
public:
    static constexpr int kSpan = 48;
    static constexpr std::size_t kBlocks = static_cast<std::size_t>(kSpan) * kSpan * kWorldHeight;
    DecorationRegion() = default;
    DecorationRegion(const DecorationRegion&) = delete;
    DecorationRegion& operator=(const DecorationRegion&) = delete;
    void keepBlocksIn(Block* room) { blocks_ = room; }  // (kBlocks of them, someone else's, instead of its own)
    // `chunks[(dx + 1) + 3 * (dz + 1)]`: each chunk's blocks, index ((y - kMinY) * 16 + z) * 16 + x; null: air. `worldSurface` and
    // `oceanFloor`: the terrain's WORLD_SURFACE_WG and OCEAN_FLOOR_WG per column (the y above the top block), index x + 16 * z.
    void load(int chunkX, int chunkZ, const std::array<const Block*, 9>& chunks, const std::array<const std::int16_t*, 9>& worldSurface,
              const std::array<const std::int16_t*, 9>& oceanFloor);
    // The same from the chunks themselves (null: air), read straight out of their sections: no 1.8 MB copy of the 3 x 3 in between.
    void loadSections(int chunkX, int chunkZ, const std::array<const Chunk*, 9>& chunks, const std::array<const std::int16_t*, 9>& worldSurface,
                      const std::array<const std::int16_t*, 9>& oceanFloor);
    [[nodiscard]] std::int64_t worldSeed() const { return worldSeed_; }  // (set by FeatureSet::decorate; geodes' noise uses it)
    void setWorldSeed(std::int64_t seed) { worldSeed_ = seed; }
    // The chunk's own random (WorldGenRegion.getRandom), one for all its features: apart from the one each feature is given.
    [[nodiscard]] worldgen::XoroshiroRandomSource& regionRandom() {
        if (!regionRandom_) {
            regionRandom_ = worldgen::XoroshiroRandomSource(worldSeed_).forkPositionalValue().makeFromHashOf("minecraft:worldgen_region_random").forkPositionalValue().makeAt(chunkX_ * 16, 0, chunkZ_ * 16);
        }
        return *regionRandom_;
    }
    [[nodiscard]] int chunkX() const { return chunkX_; }
    [[nodiscard]] int chunkZ() const { return chunkZ_; }
    [[nodiscard]] bool inside(int x, int y, int z) const {
        return x >= minX_ && x < minX_ + kSpan && z >= minZ_ && z < minZ_ + kSpan && y >= kMinY && y < kMaxY;
    }
    [[nodiscard]] bool insideColumns(int x, int z) const { return x >= minX_ && x < minX_ + kSpan && z >= minZ_ && z < minZ_ + kSpan; }
    // Air outside the build height (BulkSectionAccess) and outside the region.
    [[nodiscard]] Block get(int x, int y, int z) const { return inside(x, y, z) ? blocks_[index(x, y, z)] : Block::Air; }
    // What another chunk's features put here before this one's turn (not one of writes(); before the first of them).
    void setBefore(int x, int y, int z, Block b) {
        if (inside(x, y, z)) blocks_[index(x, y, z)] = b;
    }
    void set(int x, int y, int z, Block b);  // (outside the region: ignored, as WorldGenRegion.ensureCanWrite refuses it)

    struct Write {
        std::int32_t x, y, z;
        Block block;
    };
    [[nodiscard]] const std::vector<Write>& writes() const { return writes_; }
    // A container placed with a loot table (RandomizableContainer.setBlockEntityLootTable): "chests/simple_dungeon". Kept only inside
    // the region; the game fills it when its chunk is in (if the block there is still a container by then).
    struct Loot {
        std::int32_t x, y, z;
        std::string table;
        std::shared_ptr<const NbtTag> entity;  // set: not a container but an entity of a template standing here (its NBT; table empty)
    };
    void addLoot(int x, int y, int z, std::string table) {
        if (!inside(x, y, z)) return;
        // (what is put there last counts, as its block entity does in the game: a pack's dungeon over the plain one)
        std::erase_if(loot_, [&](const Loot& l) { return l.x == x && l.y == y && l.z == z && l.entity == nullptr; });
        loot_.push_back({x, y, z, std::move(table), nullptr});
    }
    void addEntity(int x, int y, int z, std::shared_ptr<const NbtTag> nbt) {
        if (inside(x, y, z)) loot_.push_back({x, y, z, std::string(), std::move(nbt)});
    }
    [[nodiscard]] const std::vector<Loot>& loot() const { return loot_; }
    // An end_gateway placed with a saved exit (the feature's "exit" and "exact": TheEndGatewayBlockEntity's own data, which the game
    // keeps in the block entity and Falcon in the chunk's extras).
    struct Gateway {
        std::int32_t x, y, z;
        std::array<std::int32_t, 3> exit;
        bool exact;
    };
    void addGateway(int x, int y, int z, const std::array<std::int32_t, 3>& exit, bool exact) {
        if (inside(x, y, z)) gateways_.push_back({x, y, z, exit, exact});
    }
    [[nodiscard]] const std::vector<Gateway>& gateways() const { return gateways_; }
    // A template's fence, wall, pane or stairs at the chunk's border: it joins what the next chunk's run puts there (WorldPipeline::generate).
    void addBorderJoin(int x, int y, int z) { borderJoins_.push_back({x, y, z}); }
    [[nodiscard]] const std::vector<std::array<int, 3>>& borderJoins() const { return borderJoins_; }

    // For FeatureSet: the stored worldgen heightmaps, and the cache of the live ones (kUnknown until worked out, cleared by a write).
    static constexpr std::int16_t kUnknown = -32768;
    [[nodiscard]] int storedHeight(Heightmap h, int x, int z) const;
    [[nodiscard]] std::int16_t& liveHeight(Heightmap h, int x, int z) const {  // (a cache: a read may fill it)
        return live_[static_cast<std::size_t>(h) - 2][static_cast<std::size_t>((z - minZ_) * kSpan + (x - minX_))];
    }

private:
    [[nodiscard]] std::size_t index(int x, int y, int z) const {
        return (static_cast<std::size_t>(y - kMinY) * kSpan + static_cast<std::size_t>(z - minZ_)) * kSpan + static_cast<std::size_t>(x - minX_);
    }
    int chunkX_ = 0, chunkZ_ = 0, minX_ = 0, minZ_ = 0;
    std::int64_t worldSeed_ = 0;
    std::optional<worldgen::XoroshiroRandomSource> regionRandom_;
    void begin(int chunkX, int chunkZ, const std::array<const Block*, 9>& chunks, const std::array<const std::int16_t*, 9>& worldSurface,
               const std::array<const std::int16_t*, 9>& oceanFloor, bool clear);  // (`clear`: to air first; else the caller writes every block)
    std::vector<Block> own_;
    Block* blocks_ = nullptr;
    std::array<std::int16_t, kSpan * kSpan> worldSurface_{}, oceanFloor_{};
    mutable std::array<std::array<std::int16_t, kSpan * kSpan>, 4> live_{};
    std::vector<Write> writes_;
    std::vector<Loot> loot_;
    std::vector<Gateway> gateways_;
    std::vector<std::array<int, 3>> borderJoins_;
};

// By state id, bit d (Direction.values(): down, up, north, south, west, east) set when the state's collision shape covers the
// whole face toward d. ponytail: the collision shape stands in for the support and occlusion shapes; they differ for a few blocks.
[[nodiscard]] std::vector<std::uint8_t> buildFaceFullTable(const BlockRegistry& registry, const CollisionShapes& shapes);

// The dimension a feature set is for: its build height (LevelHeightAccessor), its generation height (WorldGenerationContext: what
// the height anchors resolve against) and its sea level. The defaults are the Overworld's.
struct FeatureDimension {
    int levelMinY = -64, levelHeight = 384;
    int genMinY = -64, genHeight = 384;
    int seaLevel = 63;
};

// Every placed feature of a dimension, in the game's order per step, ready to run.
class FeatureSet {
public:
    // `dataDir` is the game's data folder (with data/minecraft/worldgen); `possibleBiomes` the biome source's biomes in its own order
    // (the order the game builds the feature order from). `shapes`: what is solid (BlockStateBase.isSolid, from the collision shape);
    // `support`: which plants may stand where. Null and `error` when the data cannot be read.
    [[nodiscard]] static std::unique_ptr<FeatureSet> load(const std::filesystem::path& dataDir, const worldgen::BiomeRegistry& biomes,
                                                          const std::vector<worldgen::BiomeId>& possibleBiomes, const BlockRegistry& registry,
                                                          const BlockTags& tags, const CollisionShapes& shapes, const BlockSupport& support,
                                                          std::string& error, const StructureSystem* structures = nullptr,
                                                          const FeatureDimension& dimension = {});
    ~FeatureSet();

    // ChunkGenerator.applyBiomeDecoration for the region's middle chunk: `biomesNearby` the biomes of its 3 x 3 chunks, `biomeAt` the
    // (zoomed) biome of a block. The writes land in the region.
    // `beforeStep` (optional): called at the start of each step with the random and the decoration seed, for the structures,
    // which the game places before the step's features.
    void decorate(DecorationRegion& region, std::int64_t worldSeed, const std::vector<worldgen::BiomeId>& biomesNearby,
                  const std::function<worldgen::BiomeId(int, int, int)>& biomeAt,
                  const std::function<void(int step, WorldgenRandom& random, std::int64_t decorationSeed)>& beforeStep = {}) const;

    // PlacedFeature.place for any placed feature of the game's data by name ("minecraft:pile_hay"), at a position with the given
    // random (structures' feature pieces). False when it places nothing or is not known.
    bool placeNamed(const std::string& name, DecorationRegion& region, WorldgenRandom& random, int x, int y, int z,
                    const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const;

    // ConfiguredFeature.place for a configured feature of the game's data by name ("minecraft:oak"), as /place feature does. False
    // when it places nothing or is not known (or not runnable).
    bool placeConfigured(const std::string& name, DecorationRegion& region, WorldgenRandom& random, int x, int y, int z,
                         const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const;

    [[nodiscard]] std::size_t stepCount() const;
    [[nodiscard]] std::size_t featureCount() const;
    [[nodiscard]] std::size_t runnableCount() const;  // how many of them this build can run (their placement fully understood)
    [[nodiscard]] std::vector<std::string> notRunnable() const;  // the others: "name (feature type)"

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
