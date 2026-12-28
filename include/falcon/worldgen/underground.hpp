#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/worldgen/material.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace falcon::worldgen {

class OverworldGenerator;

// What the game does to the rock after the terrain is shaped and its surface laid, and before the plants:
//
//  * The carvers (NoiseBasedChunkGenerator.applyCarvers): classic caves and the deeper "extra underground" caves, and canyons. These are the game's algorithms
//    (CaveWorldCarver, CanyonWorldCarver, WorldCarver.carveEllipsoid) with the game's own random numbers (LegacyRandomSource, setLargeFeatureSeed) and the settings
//    of data/<namespace>/worldgen/carver/*.json (NOT yet checked against what the reference client cuts for a seed): every chunk replays the carvers of the 17 x 17 chunks round it and keeps what reaches into itself, so caves cross
//    chunk borders without a seam. What a carved cell becomes is the game's too (WorldCarver.getCarveState): lava up to y -56, above that what the chunk's own
//    aquifer gives at density 0 (air, water, lava), and nothing carved where the aquifer has a barrier.
//  * The ores and the blobs of other rock (UNDERGROUND_ORES: coal, iron, copper, gold, redstone, lapis, diamond, emerald in the windswept hills, tuff, granite,
//    diorite, andesite, dirt and gravel), with the game's veins (OreFeature: a blob along a line), counts, sizes and height ranges, the stone or deepslate variant
//    of the ore by what it replaces, and the chance of being thrown away when next to air. NOT the game's random numbers: each vein has a generator of its own
//    seeded from its chunk, so a seed does not give the game's exact ore positions. Veins reach into the chunks beside theirs: each chunk makes the veins of the
//    nine chunks round it and keeps what falls inside.
class Underground {
public:
    // `ores` false: the carvers only (the ores then come from the game's own placed features, world/features.hpp).
    Underground(const BlockRegistry& registry, std::int64_t seed, bool ores = true);
    ~Underground();
    Underground(const Underground&) = delete;
    Underground& operator=(const Underground&) = delete;

    // Makes the generator's chunks with its biomes' carvers (and the ores), in place of any set before. `keep` is held as long as the generator uses them.
    // The carvers are read here from the generator's data (worldgen/carver/*.json, the data packs' over the game's).
    void attach(OverworldGenerator& generator, std::shared_ptr<const Underground> keep = {}) const;
    // Marks the cells the carvers of the 17 x 17 chunks round a chunk cut in it. Thread-safe: the workers that make chunks call it at the
    // same time (they share the plans of the carvers, see SourcePlan in the .cpp).
    void carve(CarveMask& mask, int chunkX, int chunkZ) const;
    void forgetPlans() const;  // (the dimension was left: they are made again when needed)

    static constexpr int kMinY = -64;
    static constexpr int kHeight = 384;
    struct Carver;  // one worldgen/carver file

private:
    struct Context;
    struct SourcePlan;  // the walks of the carvers that start in one chunk, made once and shared by the chunks they reach into
    class PlanCache;
    [[nodiscard]] std::shared_ptr<const SourcePlan> planFor(int sourceX, int sourceZ) const;
    [[nodiscard]] std::shared_ptr<const SourcePlan> makePlan(int sourceX, int sourceZ) const;
    template <class Skip>
    void carveEllipsoid(CarveMask& mask, int minX, int minZ, double x, double y, double z, double hr, double vr, const Skip& skip) const;
    void carveFrom(CarveMask& mask, int minX, int minZ, int sourceX, int sourceZ) const;
    void load(const OverworldGenerator& generator) const;
    void placeOres(Context& c, int sourceX, int sourceZ, const OverworldGenerator& generator) const;

    const BlockRegistry& registry_;
    std::int64_t seed_;
    bool withOres_ = true;
    struct Blocks {
        Block dirt, stone, deepslate, granite, diorite, andesite, tuff, dirtBlob, gravel;
    } b_;
    struct Ore {
        const char* name;       // "coal": coal_ore and deepslate_coal_ore
        int count;              // attempts per chunk (rarity 0: always that many)
        int rarity;             // > 0: one attempt, with a chance of 1 in rarity
        int size;
        int minY, maxY;
        bool triangle;          // a height more likely near the middle (the sum of two draws), or an even one
        float discard;          // chance of leaving out a block that touches air
        enum class Kind : std::uint8_t { Ore, Granite, Diorite, Andesite, Tuff, Dirt, Gravel } kind;
        enum class Where : std::uint8_t { Everywhere, Badlands, Windswept } where;
    };
    std::vector<Ore> ores_;
    // The block an ore or blob puts where `target` stands, or Block::Air for "not here".
    struct OreBlocks {
        Block stone = Block::Air, deepslate = Block::Air;
    };
    std::vector<OreBlocks> oreBlocks_;  // by index in ores_
    std::vector<std::vector<double>> oreSines_;  // by index in ores_: sin(pi * step / size) for each step of a vein
    struct Config;  // the carvers of this generator's biomes, read once by attach
    mutable std::shared_ptr<const Config> config_;
    std::unique_ptr<PlanCache> plans_;  // (shared by the threads; what it holds is a pure function of the seed and the chunk)
};

}  // namespace falcon::worldgen
