#pragma once

#include "falcon/assets/nbt.hpp"

// The Overworld terrain generator (matching the reference game 26.3 bit for bit): biomes, density-function terrain, aquifers, ore
// veins, bedrock/deepslate, surface rules, clay bands, pillars and icebergs. No caves, features, structures or
// carvers yet (those are later stages); what it makes is the "noise" + "surface" status of a proto chunk.
//
//   std::string error;
//   auto gen = OverworldGenerator::create(gameDataDir, blockRegistry, seed, error);   // loads everything once
//   std::shared_ptr<Chunk> chunk = gen->generate(cx, cz);                              // thread-safe
//
// Everything is read from the game's JSON at runtime (noise settings with their material rule tree, biomes, the
// multi-noise parameter list, density functions, noise parameters). `gameDataDir` is the folder that holds
// data/<namespace>/worldgen and biome-parameters, i.e. the parent of the assets root.
//
// Threading: generate() and the query functions are const and thread-safe with no locks in the hot path (per-thread
// scratch memory, a lock-free cache of surface levels shared by the threads).

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/new_world.hpp"
#include "falcon/world/terrain.hpp"
#include "falcon/worldgen/aquifer.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/material.hpp"
#include "falcon/worldgen/noise_router.hpp"

#include <array>
#include <functional>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace falcon::worldgen {

// Which generator settings a world uses: the Default / Large Biomes / Amplified / Single Biome presets differ only
// in these (they come from data/<namespace>/worldgen/world_preset/*.json).
struct GeneratorOptions {
    std::string noiseSettings = "minecraft:overworld";           // noise_settings/<name>.json (amplified, large_biomes ...)
    std::string biomePreset = "minecraft:overworld";             // the multi-noise parameter list (biome-parameters/<name>.json)
    std::string singleBiome;                                     // non-empty: this biome everywhere ("ns:fixed" source)
    std::string biomeListFile;                                   // non-empty: a data pack's dimension, whose biome_source lists the biomes itself
    bool trackFluidUpdates = false;                              // also report the fluid blocks the aquifer wants ticked
};

// The world preset behind a client terrain style or a Create World "World Type" button value ("ns:normal",
// "ns:large_biomes", "ns:amplified", "ns:single_biome_surface"); nullptr for the worlds this
// generator does not make (Superflat / the client's own Flat terrain). Feed it to loadWorldPreset().
[[nodiscard]] const char* worldPresetFor(TerrainStyle style);
[[nodiscard]] const char* worldPresetFor(NewWorldType type);

// Reads the overworld dimension of a world preset ("ns:normal", "ns:amplified", "ns:large_biomes",
// "ns:single_biome_surface") into GeneratorOptions. False and `error` when the preset has no noise overworld.
// A data pack's own dimension (<namespaceDir>/dimension/<name>.json) takes the game's place in `out`; without one `out` is left as it is.
// False and `error` when the pack's is a kind this generator does not make.
[[nodiscard]] bool applyPackDimension(const std::filesystem::path& namespaceDir, std::string_view name, GeneratorOptions& out, std::string& error);
[[nodiscard]] bool loadWorldPreset(const std::filesystem::path& gameDataDir, std::string_view preset, GeneratorOptions& out, std::string& error);

// WORLD_SURFACE / OCEAN_FLOOR / MOTION_BLOCKING of a chunk. Each value is the y of the first free block above the
// highest block that counts (Heightmap.getFirstAvailable), so the top block is value - 1; a column without any is minY
// (-64). Index x + 16 * z with chunk-local x, z.
//   WORLD_SURFACE   any block that is not air
//   OCEAN_FLOOR     blocks that stop motion (full collision cubes)
//   MOTION_BLOCKING those, and fluids
struct ChunkHeightmaps {
    std::array<std::int16_t, 256> worldSurface{};
    std::array<std::int16_t, 256> oceanFloor{};
    std::array<std::int16_t, 256> motionBlocking{};
    [[nodiscard]] static constexpr int index(int x, int z) { return x + 16 * z; }
};

// What a generated chunk carries besides its blocks.
struct ChunkExtras {
    ChunkBiomes biomes;
    ChunkHeightmaps heightmaps;
    // Fluid blocks the aquifer wants ticked once (GeneratorOptions::trackFluidUpdates): x | z << 4 | (y - minY) << 8.
    std::vector<std::uint32_t> fluidUpdates;
    // The containers in this chunk the structures and features gave a loot table (world coordinates; "chests/simple_dungeon").
    struct Loot {
        std::int32_t x, y, z;
        std::string table;
        std::shared_ptr<const NbtTag> entity;  // set: an entity of a structure's template that stands here (table empty)
    };
    std::vector<Loot> loot;
    // End gateways worldgen placed with a saved exit (the feature's "exit" and "exact", world coordinates; the game keeps them in the
    // block entity, Falcon's chunks carry them here until the session reads them).
    struct GatewayExit {
        std::int32_t x, y, z;
        std::array<std::int32_t, 3> exit;
        bool exact;
    };
    std::vector<GatewayExit> gateways;
};

// The raw block array, for tests and tools. Index (y - minY) + 384 * (x + 16 * z).
struct DenseChunk {
    std::vector<Block> blocks;
    std::array<std::int16_t, 256> worldSurface{};  // live WORLD_SURFACE_WG as the surface stage saw it
    ChunkBiomes biomes;
};

class OverworldGenerator {
public:
    // Loads the game data and builds the router, biome source, aquifer and material rules. nullptr and `error` on failure.
    // `registry` must outlive the generator.
    [[nodiscard]] static std::unique_ptr<OverworldGenerator> create(const std::filesystem::path& gameDataDir, const BlockRegistry& registry, std::int64_t seed,
                                                                     std::string& error, const GeneratorOptions& options = {});
    ~OverworldGenerator();
    OverworldGenerator(const OverworldGenerator&) = delete;
    OverworldGenerator& operator=(const OverworldGenerator&) = delete;

    // The chunk's blocks (24 sections; uniform ones are shared). Thread-safe.
    [[nodiscard]] std::shared_ptr<Chunk> generate(int chunkX, int chunkZ) const;
    // A step run on the chunk's block array after the surface rules and before the chunk is packed (index (y - minY) + 384 * (x + 16 * z)): the carvers and ores of
    // worldgen/underground.hpp. Set once, before any chunk is made.
    using ChunkStage = std::function<void(std::vector<Block>& blocks, int chunkX, int chunkZ)>;
    void setChunkStage(ChunkStage stage) { stage_ = std::move(stage); }
    // Marks the cells the carvers cut in a chunk; the surface step cuts them (see SurfaceTarget). Set once too (worldgen/underground.hpp, nether_carver.hpp).
    using Carver = std::function<void(CarveMask& mask, int chunkX, int chunkZ)>;
    void setCarver(Carver carver) { carver_ = std::move(carver); }
    // Called with each chunk's final density (index height * (x + 16 * z) + (y - minY)) before the blocks are made from it: the
    // structures' terrain adaptation (the beardifier) adds to it there. Base heights (surfaceHeights) are made without it.
    // Returns the heights it adds anything at in that chunk; with a null density it is only asked that.
    struct Heights {
        int from = 0, to = -1;  // (both inclusive: none)
        [[nodiscard]] bool none() const { return from > to; }
    };
    using DensityAdjust = std::function<Heights(float* density, int chunkX, int chunkZ, int minY, int height)>;
    void setDensityAdjust(DensityAdjust adjust) { densityAdjust_ = std::move(adjust); }
    // The same with the chunk's biomes, heightmaps and fluid updates.
    [[nodiscard]] std::shared_ptr<Chunk> generate(int chunkX, int chunkZ, ChunkExtras& extras) const;

    enum class Stage { Fill, Surface };  // Fill: the noise fill with aquifers only; Surface: everything
    void generateDense(int chunkX, int chunkZ, Stage upTo, DenseChunk& out) const;

    // ---- queries ---------------------------------------------------------------------------------------------------
    [[nodiscard]] const BiomeRegistry& biomes() const { return *biomeRegistry_; }
    [[nodiscard]] const std::filesystem::path& worldgenDir() const { return worldgenDir_; }
    [[nodiscard]] const BiomeSource& biomeSource() const { return *biomeSource_; }
    // BiomeManager.getBiome: the zoomed biome at a block position (any y; works without generating a chunk).
    [[nodiscard]] BiomeId biomeAt(int x, int y, int z) const { return biomeSource_->biomeAt(x, y, z); }
    [[nodiscard]] BiomeId biomeAtNear(int x, int y, int z) const { return biomeSource_->biomeAtNear(x, y, z); }  // (see BiomeSource)
    [[nodiscard]] std::string_view biomeNameAt(int x, int y, int z) const { return biomeRegistry_->name(biomeAt(x, y, z)); }
    // The y of the highest solid terrain block of a column (an estimate, no chunk is generated: the density function is
    // point-sampled downward from the preliminary surface; it can differ from the real chunk by a block next to
    // caves). Fluids and surface rules are ignored; below sea level this is the sea floor.
    [[nodiscard]] int surfaceHeightAt(int x, int z) const;
    // The y of the highest solid block of every column of a chunk (index x + 16 * z), from the same final density the chunk's blocks are made from, so it is exactly the
    // chunk's ground, but without the aquifers, the surface rules, the caves or anything else that follows: about 4 ms a chunk, 16 microseconds a column.
    // With `layerBottom` and `under`: the first gap under the top within 24 blocks (an overhang, or a cave's roof): the top layer's lowest block and the highest solid block
    // under the air; both the top when there is none.
    // `adjusted`: with the density adjustment too (the structures' terrain adaptation, when the caller set up what it reads), as the chunk will have it.
    void surfaceHeights(int chunkX, int chunkZ, std::array<std::int16_t, 256>& out, std::array<std::int16_t, 256>* layerBottom = nullptr,
                        std::array<std::int16_t, 256>* under = nullptr, bool adjusted = false) const;
    // The same answer for a column whose ground is one piece (no floating islands), in a fraction of the time: starting from the preliminary surface it probes the
    // final density upward in doubling steps to where the solid ends, then halves the gap. Flat ground costs two evaluations instead of a scan of thirty.
    [[nodiscard]] int surfaceHeightQuickAt(int x, int z) const;
    // The same again, starting from a guess of the height (a neighbour's, say) instead of the preliminary surface, which is only good to a cell of eight blocks: when the guess is right
    // it costs two evaluations, and when it is a few blocks off, the doubling steps from it find the answer in a handful.
    [[nodiscard]] int surfaceHeightNear(int x, int z, int guess) const;
    // The preliminary surface level of a column (the game's aquifer surface, "find_top_surface"): one evaluation of a function of x and z only, so far cheaper than
    // surfaceHeightAt, and the terrain's height without the jagged detail that the final density adds (the level LODs far away are drawn from).
    [[nodiscard]] int preliminarySurfaceAt(int x, int z) const;

    struct Spawn {
        double x, y, z;
    };
    // The default world spawn. See the .cpp: the climate search of Climate.findSpawnPosition over the noise settings'
    // spawn_target, then the first dry column of the spiral of chunks around it (UNVERIFIED reconstruction of the game's logic).
    // `finished` makes the spiral's chunks with their trees and structures (the game searches full chunks: a forest spawn is on the
    // leaves); without it the bare terrain is searched.
    using ChunkMaker = std::function<std::shared_ptr<Chunk>(int, int, ChunkExtras&)>;
    [[nodiscard]] Spawn findSpawn(const ChunkMaker& finished = {}) const;

    [[nodiscard]] std::int64_t seed() const { return seed_; }
    [[nodiscard]] const NoiseRouter& router() const { return *router_; }
    [[nodiscard]] const MaterialSystem& material() const { return *material_; }
    [[nodiscard]] const BlockFacts& blockFacts() const { return facts_; }
    [[nodiscard]] const BlockRegistry& blockRegistry() const { return *registry_; }
    [[nodiscard]] const GeneratorOptions& options() const { return options_; }
    [[nodiscard]] int seaLevel() const { return router_->settings().seaLevel; }
    // Bytes held by this instance's shared tables (not counting per-thread scratch or the chunks it made).
    [[nodiscard]] std::size_t sharedMemoryBytes() const;
    // Bytes of scratch memory one worker thread holds.
    [[nodiscard]] std::size_t perThreadScratchBytes() const;

    struct Workspace;  // internal per-thread scratch

private:
    OverworldGenerator();
    [[nodiscard]] Workspace& workspace() const;
    void runStages(Workspace& w, int chunkX, int chunkZ, Stage upTo) const;
    void buildChunk(Workspace& w, Chunk& chunk, ChunkExtras* extras) const;

    std::int64_t seed_ = 0;
    ChunkStage stage_;  // see setChunkStage
    Carver carver_;
    DensityAdjust densityAdjust_;
    std::uint64_t id_ = 0;
    GeneratorOptions options_;
    std::filesystem::path worldgenDir_;
    const BlockRegistry* registry_ = nullptr;
    BlockFacts facts_;
    Block stone_{}, water_{}, lava_{}, air_{};
    std::unique_ptr<NoiseRouter> router_;
    std::shared_ptr<const BiomeRegistry> biomeRegistry_;
    std::unique_ptr<BiomeSource> biomeSource_;
    std::shared_ptr<AquiferShared> aquiferShared_;
    std::unique_ptr<MaterialSystem> material_;
    std::vector<climate::ParameterPoint> spawnTargets_;
};

}  // namespace falcon::worldgen
