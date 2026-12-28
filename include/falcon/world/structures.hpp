#pragma once

// The game's structures (docs/horizon-parity-gaps.md §1.5): structure sets and their placement, the starts each structure makes
// in a chunk, and their pieces, placed chunk by chunk in the decoration steps before the features (ChunkGenerator
// .applyBiomeDecoration). Horizon is a behaviour reference only (LGPL): nothing here is translated from it.

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/json_tree.hpp"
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
class BlockTags;
class CollisionShapes;
class DecorationRegion;
class WorldgenRandom;

// BoundingBox: inclusive corners.
struct BoundingBox {
    int minX = 0, minY = 0, minZ = 0, maxX = 0, maxY = 0, maxZ = 0;
    [[nodiscard]] static BoundingBox fromCorners(int ax, int ay, int az, int bx, int by, int bz);
    [[nodiscard]] bool intersects(const BoundingBox& o) const {
        return maxX >= o.minX && minX <= o.maxX && maxZ >= o.minZ && minZ <= o.maxZ && maxY >= o.minY && minY <= o.maxY;
    }
    [[nodiscard]] bool isInside(int x, int y, int z) const { return x >= minX && x <= maxX && z >= minZ && z <= maxZ && y >= minY && y <= maxY; }
    void encapsulate(const BoundingBox& o);
    [[nodiscard]] BoundingBox moved(int dx, int dy, int dz) const { return {minX + dx, minY + dy, minZ + dz, maxX + dx, maxY + dy, maxZ + dz}; }
    [[nodiscard]] std::array<int, 3> span() const { return {maxX - minX + 1, maxY - minY + 1, maxZ - minZ + 1}; }
    [[nodiscard]] std::array<int, 3> center() const {
        return {minX + (maxX - minX + 1) / 2, minY + (maxY - minY + 1) / 2, minZ + (maxZ - minZ + 1) / 2};
    }
};

// What a structure start reads of the world before its chunks exist.
class StructureContext {
public:
    virtual ~StructureContext() = default;
    // BiomeSource.getNoiseBiome (quart coordinates, not zoomed).
    [[nodiscard]] virtual worldgen::BiomeId noiseBiome(int qx, int qy, int qz) = 0;
    // ChunkGenerator.getBaseHeight: the y above the top block of the plain terrain; `oceanFloor` counts solid blocks only,
    // otherwise fluids count too (WORLD_SURFACE_WG).
    [[nodiscard]] virtual int baseHeight(int x, int z, bool oceanFloor) = 0;
    // ChunkGenerator.getBaseColumn: whether the plain terrain's block at y counts for that heightmap (oceanFloor: solid;
    // otherwise solid or fluid).
    [[nodiscard]] virtual bool baseSolid(int x, int y, int z, bool oceanFloor) = 0;
    // The dimension's final density at a block, sampled by itself (corner_constraint).
    [[nodiscard]] virtual float finalDensity(int x, int y, int z) = 0;
    // The dimension's height range (LevelHeightAccessor) and sea level.
    int minY = -64, maxY = 320, seaLevel = 63;
    // /place structure: every biome passes (Structure.GenerationContext.validBiome).
    bool anyBiome = false;
};

// One placed piece of a start.
class StructurePiece {
public:
    virtual ~StructurePiece() = default;
    [[nodiscard]] virtual const char* id() const = 0;  // the game's piece type ("minecraft:msroom")
    BoundingBox box;
};

struct StructureStart {
    int structure = -1;  // index in StructureSystem's structures (by name)
    int chunkX = 0, chunkZ = 0;
    BoundingBox box;     // all the pieces
    std::vector<std::unique_ptr<StructurePiece>> pieces;
};

// The order the game places several starts of one structure in, for a chunk they all reach: indices into `chunks` (each start's chunk x, z).
[[nodiscard]] std::vector<std::size_t> startOrder(const std::vector<std::array<int, 2>>& chunks);

class StructureSystem {
public:
    // `dataDir`: the game's data folder (data/minecraft/worldgen, data/minecraft/structure, ...) and the launcher export
    // (worldgen/blocks/structure-blocks.json). Null and `error` when it cannot be read.
    [[nodiscard]] static std::unique_ptr<StructureSystem> load(const std::filesystem::path& dataDir, const worldgen::BiomeRegistry& biomes,
                                                               const BlockRegistry& registry, const BlockTags& tags, const CollisionShapes& shapes,
                                                               std::int64_t seed, std::string& error,
                                                               const std::vector<worldgen::BiomeId>* possibleBiomes = nullptr);
    ~StructureSystem();
    void setSupport(const BlockSupport& support);  // what fences and stairs join; must outlive this

    // ChunkGenerator.createStructures for one chunk: the starts of every structure set that places one there.
    [[nodiscard]] std::vector<std::shared_ptr<const StructureStart>> createStarts(int chunkX, int chunkZ, StructureContext& context) const;

    // The pieces of `starts` (those whose box reaches the region's middle chunk) for one decoration step, each structure with
    // the random set to its index in the step (call it first in each step, before the features).
    // `placeFeature`: a placed feature by name at a position with the given random (feature pool elements), for instance
    // FeatureSet::placeNamed.
    void placeStep(int step, DecorationRegion& region, WorldgenRandom& random, std::int64_t decorationSeed,
                   const std::vector<std::shared_ptr<const StructureStart>>& starts,
                   const std::function<worldgen::BiomeId(int, int, int)>& biomeAt,
                   const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)>& placeFeature = {}) const;

    // The features that place templates (`fossil`, `template`): the feature's configuration made ready, null for any other feature.
    [[nodiscard]] std::shared_ptr<const void> prepareFeature(const worldgen::JsonValue& feature) const;
    // Feature.place for a prepared one, at (x, y, z) in the region's middle chunk, with the feature's random.
    bool placeFeature(const void* prepared, DecorationRegion& region, WorldgenRandom& random, int x, int y, int z) const;

    // Beardifier: the terrain adaptation of `starts` (those near the chunk) added to a chunk's final density (index
    // height * (x + 16 * z) + (y - minY)). Returns the first and the last y it can change (a last under the first: none); with a null density that is all it does.
    std::pair<int, int> beardify(float* density, int chunkX, int chunkZ, int minY, int height, const std::vector<std::shared_ptr<const StructureStart>>& starts) const;

    // The structures an id ("minecraft:village_plains") or a structure tag ("#minecraft:village") names; empty when none.
    [[nodiscard]] std::vector<int> structuresNamed(const std::string& idOrTag) const;
    // ChunkGenerator.findNearestMapStructure: the nearest start of one of `wanted` from block (x, y, z): the concentric rings, then
    // the random spread grids ring by ring out to `radius` cells. The position is the start chunk's corner plus the set's locate offset.
    struct Located {
        int x = 0, y = 0, z = 0;
        int structure = -1;
    };
    // `skip`: starts that do not count (an explorer map leaves out those another map already leads to).
    [[nodiscard]] std::optional<Located> locate(const std::vector<int>& wanted, int x, int y, int z, StructureContext& context, int radius = 100,
                                                const std::function<bool(const Located&)>& skip = {}) const;
    // Structure.generate as /place structure does it: a start of `structure` at the chunk whatever the placement says (set
    // context.anyBiome to skip its biome check too). Null when it cannot stand there.
    [[nodiscard]] std::shared_ptr<const StructureStart> generateStart(int structure, int chunkX, int chunkZ, StructureContext& context) const;
    // /place jigsaw: the pieces laid out from a template pool, its jigsaw block named `target` at `at`. Null when the pool has none.
    [[nodiscard]] std::shared_ptr<const StructureStart> jigsawAt(const std::string& pool, const std::string& target, int depth, const std::array<int, 3>& at, StructureContext& context, bool keepJigsaws = false) const;
    // /place template: one template with its corner at `at`; rotation in quarter turns, mirror 0 none, 1 left-right, 2 front-back. Null: no such template.
    [[nodiscard]] std::shared_ptr<const StructureStart> templateAt(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, float integrity) const;
    // The templates a world has of its own (<world>/generated/<namespace>/structures), found before the game's; one written anew is forgotten here first.
    void useWorldTemplates(const std::filesystem::path& generated) const;
    void forgetTemplate(const std::string& name) const;
    [[nodiscard]] std::optional<std::array<int, 3>> templateSize(const std::string& name) const;  // (none: no such template)
    // The data of the template's block entities and its entities, each at the place it has when the template lies at `at`.
    void templateData(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, const std::function<void(const std::array<int, 3>&, const NbtTag&)>& block,
                      const std::function<void(const std::array<double, 3>&, const NbtTag&)>& entity) const;
    // The pieces of one start that reach the region's middle chunk, whatever their decoration step.
    void placeStart(const StructureStart& start, DecorationRegion& region, WorldgenRandom& random, const std::function<worldgen::BiomeId(int, int, int)>& biomeAt,
                    const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)>& placeFeature) const;
    [[nodiscard]] const std::string& structureName(int structure) const;
    [[nodiscard]] std::size_t structureCount() const;
    [[nodiscard]] std::vector<std::string> unsupported() const;  // the structures whose type this build cannot make yet
    [[nodiscard]] int maxReach() const;
    // The chunks of a concentric_rings set ("minecraft:strongholds"), empty for any other set.
    [[nodiscard]] std::vector<std::pair<int, int>> ringChunks(const std::string& set, StructureContext& context) const;  // how many chunks a start's pieces can reach from its chunk (the chunks to look in)

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
