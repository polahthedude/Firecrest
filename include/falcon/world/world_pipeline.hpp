#pragma once

// The game's own decoration and structures in the chunks the player sees (docs/decoration-pipeline.md, phase 5): each chunk is its
// terrain (with the carvers and the structures' terrain adaptation) plus the writes of the feature runs of its 3 x 3 chunks, each
// run made once on the terrain of its own 3 x 3 and what the runs beside it that come first put there (runSees). Thread-safe: the renderer's workers make chunks through it at once.

#include "falcon/world/chunk.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

class BlockRegistry;

// What structure starts read, from a generator's own terrain: the noise biomes and the plain terrain's heights (from the final
// density, a column at a time). One per thread (it keeps the columns it worked out). ponytail: WORLD_SURFACE_WG counts the sea up to
// the sea level but not lakes the aquifers make above it.
class GeneratorStructureContext final : public StructureContext {
public:
    explicit GeneratorStructureContext(const worldgen::OverworldGenerator& generator);
    worldgen::BiomeId noiseBiome(int qx, int qy, int qz) override;
    int baseHeight(int x, int z, bool oceanFloor) override;
    bool baseSolid(int x, int y, int z, bool oceanFloor) override;
    float finalDensity(int x, int y, int z) override;

private:
    const std::uint8_t* columnAt(int x, int z);  // 0 air, 1 solid (the final density), 2 the sea (below the sea level)
    const worldgen::OverworldGenerator& generator_;
    std::map<std::pair<int, int>, std::array<std::uint8_t, kWorldHeight>> columns_;
};

// (see WorldPipeline::draft) Full light from the sky down to `surface` (the y above the top block, x + 16 * z), then a level less for each block down.
[[nodiscard]] std::shared_ptr<const ChunkLight> draftLight(const std::array<std::int16_t, 256>& surface);

// Which of two chunks' feature runs comes first. The game runs them in the order the chunks load and each sees what is there; here the order is the place's
// own, so that a world does not depend on the way it was walked: even x and z first, then odd x, then odd z, then both odd, each seeing the ones before it.
// ponytail: an odd-x chunk and the odd-z one at its corner do not see each other (RunMerge settles those): it would take two rings more of terrain round a
// chunk instead of one.
[[nodiscard]] constexpr int runTurn(int cx, int cz) { return (cx & 1) | (cz & 1) << 1; }
[[nodiscard]] constexpr bool runSees(int cx, int cz, int otherX, int otherZ) {
    const int dx = otherX - cx, dz = otherZ - cz, turn = runTurn(cx, cz), other = runTurn(otherX, otherZ);
    return dx >= -1 && dx <= 1 && dz >= -1 && dz <= 1 && other < turn && !(turn == 2 && other == 1);
}

// How the writes of the feature runs that reach a chunk go into it. Of two runs that did not see each other a block the game only places into an empty cell (a plant, snow, a carpet) does not replace another run's block, and
// leaves do not replace another run's trunk.
// ponytail: one run's plant still keeps the cell from a later run's plant, whichever the game would have made first.
class RunMerge {
public:
    static constexpr std::uint8_t kStructures = 255;  // the chunk's own structures, put back last: they always write
    RunMerge(const BlockRegistry& registry, const CollisionShapes& shapes) : registry_(registry), shapes_(shapes) {}
    // The runs round the chunk see each other as runSees() says (else none does: a world made before 0.26.0).
    void seeing(int chunkX, int chunkZ);
    // Run `run` (1..9) writes `block` at (x, y, z), where `there` is now; `writer` is the run that wrote the cell last (0: none, it is
    // the terrain's). False: left as it is.
    bool write(Block there, std::uint8_t& writer, Block block, std::uint8_t run, int x, int y, int z);

private:
    const BlockRegistry& registry_;
    const CollisionShapes& shapes_;
    std::array<std::uint16_t, 10> sees_{};  // by run: the runs it saw, a bit each
    std::uint32_t refused_ = ~0u;  // the last refused write, packed: a double plant's upper half goes with its lower one
    std::uint32_t refusedBlock_ = 0;
};

class WorldPipeline {
public:
    // Loads the game's placed features and structures for `generator`'s dimension and takes over its density adjustment (the
    // beardifier) and its carver stage (its biomes' carvers; the ores are features). Null and `error` when the data cannot be read; the
    // generator is then left as it was. `generator` must outlive the pipeline.
    // `neighbours`: the runs see each other (runSees). False for the worlds made before 0.26.0: a world keeps only what was changed in it, so what the
    // generator makes there must stay as it was.
    [[nodiscard]] static std::shared_ptr<WorldPipeline> create(worldgen::OverworldGenerator& generator, const BlockRegistry& registry,
                                                               const std::filesystem::path& dataDir, const std::filesystem::path& cacheDir,
                                                               std::int64_t seed, std::string& error, bool neighbours = true);
    ~WorldPipeline();
    WorldPipeline(const WorldPipeline&) = delete;
    WorldPipeline& operator=(const WorldPipeline&) = delete;

    // The finished chunk (terrain, features and structures) and its biomes and heightmaps (those of the terrain).
    [[nodiscard]] std::shared_ptr<Chunk> generate(int chunkX, int chunkZ, worldgen::ChunkExtras& extras) const;

    // Its terrain alone (carvers and the structures' terrain adaptation, no features or structures): the game's "terrain" status.
    [[nodiscard]] std::shared_ptr<const Chunk> terrain(int chunkX, int chunkZ) const;
    // Its bare terrain to draw until the finished chunk is there: null unless a chunk near it already had it made (nothing is made here). With its
    // biomes and a light guessed from the ground's height (draftLight).
    [[nodiscard]] std::shared_ptr<Chunk> draft(int chunkX, int chunkZ) const;
    // Its terrain with its own features and structures alone, nothing from the chunks beside it: the game's "features" status, when those have not got to it.
    [[nodiscard]] std::shared_ptr<const Chunk> featuresAlone(int chunkX, int chunkZ) const;

    // The spawn area is made: the caches shrink to what play keeps using (FALCON_LOW_MEM; nothing elsewhere).
    void settle();
    // structuresAt for the game's tick: with FALCON_LOW_MEM nothing while the starts round there are not made yet (they are made beside the game
    // then: planning the villages near on the main thread stood it still for 4 to 6 s on a New 3DS).
    [[nodiscard]] std::optional<std::vector<std::pair<std::string, bool>>> structuresSoonAt(int x, int y, int z) const;
    void stopAhead();  // (waits for that thread)
    // Another dimension is entered: the caches are let go (to their files on the card with FALCON_LOW_MEM), until settle() when it is back.
    void park();
    void finishParking();  // waits until what park() let go of is written (it may go on beside the game), and its memory free
    // Back in its dimension: what park() let go is read again, before any chunk is made (false: the game's data could not be read).
    bool wake(std::string& error);
    void release();  // (after park(), once the next dimension is ready: its structures and features go too, on FALCON_LOW_MEM)
    // FALCON_LOW_MEM: how much the generation caches wrote to their files and read back ("" counts as 0s when they have none).
    [[nodiscard]] std::string spillReport() const;

    // The commands that ask the world generation (/locate, /place). `read` gives a loaded chunk of the live world, or null.
    using ChunkReader = std::function<const Chunk*(int chunkX, int chunkZ)>;
    [[nodiscard]] const StructureSystem& structures() const;
    // The collision shapes it read (the game's cached-collision), for installCollisionShapes where nothing else loads them (the Wii).
    [[nodiscard]] std::shared_ptr<const CollisionShapes> collisionShapes() const;
    // The structures whose start's box holds (x, y, z), by name ("minecraft:fortress"), and whether one of its pieces' boxes does too
    // (StructureManager.getStructureAt / getStructureWithPieceAt).
    [[nodiscard]] std::vector<std::pair<std::string, bool>> structuresAt(int x, int y, int z) const;
    [[nodiscard]] std::optional<StructureSystem::Located> locate(const std::vector<int>& wanted, int x, int y, int z, int radius = 100,
                                                                   const std::function<bool(const StructureSystem::Located&)>& skip = {}) const;
    // PlaceCommand.placeFeature: the configured feature on the live world; its writes in `out`. False when it placed nothing.
    bool placeFeature(const std::string& name, int x, int y, int z, const ChunkReader& read, std::vector<DecorationRegion::Write>& out) const;
    // Several configured features in the live 3 x 3 chunks round (centerX, centerZ), one after the other on the same blocks, after `before`
    // is set (a sapling taken away for its tree). Their writes in `out` (with `before`'s); how many placed something. The trees of
    // saplings and what bone meal grows.
    struct Placement {
        std::string feature;
        int x, y, z;
    };
    int placeFeatures(int centerX, int centerZ, const std::vector<Placement>& placements, const std::vector<DecorationRegion::Write>& before, const ChunkReader& read,
                      std::vector<DecorationRegion::Write>& out) const;
    // PlaceCommand.placeStructure: a start of `structure` at the chunk of (x, z), any biome, placed in every chunk it covers (all of
    // them must be loaded); its writes in `out`. False and `error` (a translation key) when it cannot.
    bool placeStructure(int structure, int x, int z, const ChunkReader& read, std::vector<DecorationRegion::Write>& out, std::string& error) const;
    // PlaceCommand.placeJigsaw and placeTemplate (StructureSystem::jigsawAt, templateAt).
    bool placeJigsaw(const std::string& pool, const std::string& target, int depth, const std::array<int, 3>& at, const ChunkReader& read, std::vector<DecorationRegion::Write>& out, std::string& error,
                     bool keepJigsaws = false) const;
    bool placeTemplate(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, float integrity, const ChunkReader& read, std::vector<DecorationRegion::Write>& out,
                       std::string& error) const;
    bool placeStarted(const StructureStart& start, const std::shared_ptr<const StructureStart>& stepped, const ChunkReader& read, std::vector<DecorationRegion::Write>& out, std::string& error) const;

    // The far terrain's (render/far_terrain.hpp). A chunk's ground as OverworldGenerator::surfaceHeights gives it, with the structures' terrain adaptation the chunk will
    // have (a village's flattened ground).
    void lodHeights(int chunkX, int chunkZ, std::array<std::int16_t, 256>& heights, std::array<std::int16_t, 256>* layerBottom, std::array<std::int16_t, 256>* under) const;
    // The blocks (not air) of the structures that reach the chunk, placed as the chunk places them but over empty ground at `surface` (the y above the top block, index
    // x + 16 * z), to `block`. ponytail: what a piece reads of the ground (a template's processors, features) sees air.
    void lodStructureBlocks(int chunkX, int chunkZ, const std::array<std::int16_t, 256>& surface, const std::function<void(int, int, int, Block)>& block) const;

    struct Impl;

private:
    WorldPipeline();
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
