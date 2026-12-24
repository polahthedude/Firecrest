#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/lod_surface.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {

// Plants, trees and snow on top of the generated terrain, chosen by biome: the trees each biome grows (oak, birch, spruce,
// acacia, jungle, cherry, dark oak), grass, ferns, flowers, cacti and dead bushes, seagrass and kelp in the sea, snow layers and
// ice in the cold biomes.
//
// This is this client's own approximation of the game's decoration step, NOT a copy of it: the number and shape of the trees
// follow the game's biomes, but a seed does not give the game's exact trees and flowers. It is deterministic (the same seed
// always gives the same trees) and seamless across chunk borders: a tree is decided from its own position alone, so each chunk
// draws the parts of its neighbours' trees that reach into it.
class Decorator {
public:
    Decorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed);

    // What a biome grows, for the far levels of detail (worldgen/lod_surface.hpp), which draw forests without making a tree: how many trees a chunk of it has, the kind of the
    // commonest (0 none, 1 oak, 2 birch, 3 spruce, 4 acacia, 5 jungle, 6 cherry, 7 dark oak) and how tall such a tree usually is.
    [[nodiscard]] worldgen::LodTrees treeFacts(worldgen::BiomeId biome) const;

    // The blocks of the trees that reach into the square x0 .. x0 + size - 1, z0 .. z0 + size - 1, as decorate() makes them, each to `block` (its place, leaves or log,
    // and the kind as LodTrees counts them): the far terrain's trees. `groundAt(x, z)`: the y of the top block there, or INT_MIN when the caller does not know it
    // (asked of the generator). ponytail: a tree on a plant or in a pond that decorate() would drop is kept (the ground's top block is not known here).
    void treeBlocks(int x0, int z0, int size, const std::function<int(int, int)>& groundAt, const std::function<void(int, int, int, bool, int)>& block) const;

    // The plants (grass, ferns, flowers, cacti, ...) in the same square, as decorate() lays them down, each block to `block`: the far terrain's near plants.
    // `groundAt(x, z)`: the y of the top block there and what it is.
    void plantBlocks(int x0, int z0, int size, const std::function<std::pair<int, worldgen::LodGround>(int, int)>& groundAt,
                     const std::function<void(int, int, int, Block)>& block) const;

    // Decorates a freshly generated chunk (before it is shared with other threads).
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const;

private:
    struct Edit {
        std::uint8_t x, z;  // chunk-local
        std::int16_t y;     // world height
        Block block;
        bool onlyIfAir;     // leaves and plants do not replace anything solid
    };
    enum class Tree : std::uint8_t { None, Oak, Birch, Spruce, Acacia, Jungle, Cherry, DarkOak, Poplar };
    // What a biome grows. Plants come in patches, as the game's do: a patch starts at one spot and scatters `tries`
    // plants around it, so there are clumps with bare ground between them rather than an even carpet. Flowers and tall
    // grass are behind a chance per chunk (the game's rarity filter), so most chunks have none at all.
    // The first ones come from the hand-made profiles (profileFor); the rest from the feature list of the biome in the game's data (addFeatures).
    enum class Plant : std::uint8_t {
        Grass, Fern, TallGrass, Flower, Sunflower, Cactus, DeadBush, LeafLitter, SugarCane, Pumpkin, BrownMushroom, RedMushroom, FireflyBush,
        FireflyNearWater, Bush, WildflowersBirch, WildflowersMeadow, DryGrass, LargeFern, Berry, Melon, RedShrub, PinkPetals, DefaultFlower, Count
    };
    struct Profile {
        float treesPerChunk = 0.0f;            // trees per 16x16 columns
        Tree trees[3] = {Tree::None, Tree::None, Tree::None};
        // Patches of each plant per chunk: a whole number is always that many, a fraction is the chance of one.
        float patches[static_cast<std::size_t>(Plant::Count)] = {};
        // The game's noise_threshold_count: 5 patches a chunk where the biome-info noise is below -0.8, else 10 (patches[] then unused).
        bool noiseCount[static_cast<std::size_t>(Plant::Count)] = {};
        bool snow = false;
        bool seaPlants = false;
        bool treeLitter = false;  // its oaks, birches and dark oaks drop leaf litter round their trunks (the game's place_on_ground tree decorators)
        const char* flowerSet = "plains";
        [[nodiscard]] float patchesOf(Plant p) const { return patches[static_cast<std::size_t>(p)]; }
    };

    // What a plant needs to know of the top block it would stand on (plantTries).
    struct Ground {
        bool solid = false;                       // a full block, not a liquid
        bool dirt = false, sandy = false, grass = false, dryGround = false, opaque = false;
        bool airAbove = true, airTwoAbove = true;  // the block over it, and the one over that (a tall plant's top)
        bool waterBeside = false;                 // water beside it at its height
        bool solidBeside = false;                 // a full block beside the air over it (no cactus there)
    };
    struct PatchKind;
    // Every plant that the patches starting in chunk (ncx, ncz) lay down in the box x0 .. x1 - 1, z0 .. z1 - 1, to `put` (x, y, z, block). midBiome: the biome at the
    // chunk's middle (how many patches it has); groundAt, biomeAt, groundOf: the top block's y, the biome at a spot, the top block's facts.
    void plantTries(int ncx, int ncz, worldgen::BiomeId midBiome, int x0, int z0, int x1, int z1, const std::function<int(int, int)>& groundAt,
                    const std::function<worldgen::BiomeId(int, int, int)>& biomeAt, const std::function<Ground(int, int, int)>& groundOf,
                    std::vector<std::array<int, 2>>& cactusColumns, const std::function<void(int, int, int, Block)>& put) const;
    [[nodiscard]] Profile profileFor(const std::string& biome) const;
    // The patch features of the game's data the biome lists (sugar cane, pumpkins, mushrooms, firefly bushes, ...), with the game's counts.
    static void addFeatures(Profile& profile, const std::vector<std::string>& features);
    // Returns the tree it made (a poplar spot may give a spruce or none, as the game's dappled forest does).
    // (sink: every block goes to it, unclipped, instead of the chunk's edits)
    Tree placeTree(std::vector<Edit>& edits, Tree kind, int chunkX, int chunkZ, int wx, int groundY, int wz, std::uint64_t h,
                   const std::function<void(int, int, int, bool, int)>* sink = nullptr) const;
    // A tree's own number at a column (below 1, smallest wins), or -1 where none can stand: above every biome's density, or beaten by a smaller one within 2.
    [[nodiscard]] double treeCandidate(int wx, int wz) const;
    // The tree a candidate grows on ground at `ground` of the biome (None: none), and its hash.
    [[nodiscard]] Tree treeChoice(int wx, int wz, double u, int ground, worldgen::BiomeId biome, std::uint64_t& h) const;
    void placeTreeLitter(std::vector<Edit>& edits, const Chunk& chunk, const worldgen::ChunkExtras& extras, int chunkX, int chunkZ, int wx, int groundY, int wz,
                         std::uint64_t h) const;
    [[nodiscard]] Block named(const char* text) const;

    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_;
    std::vector<Profile> profiles_;  // by biome id
    struct Blocks {
        Block oakLog, oakLeaves, birchLog, birchLeaves, spruceLog, spruceLeaves, acaciaLog, acaciaLeaves, jungleLog, jungleLeaves,
            cherryLog, cherryLeaves, darkOakLog, darkOakLeaves, shortGrass, tallGrassLower, tallGrassUpper, fern, deadBush, cactus, snow,
            ice, seagrass, kelp, kelpPlant, sugarCane, grassBlock, dirt, podzol, sand, redSand, water, packedIce, snowBlock, moss;
        std::vector<Block> flowersPlains, flowersForest, flowersMeadow, flowersFlower, flowersSwamp;
        // leaf_litter in the game's weighted lists' order: facing north, east, south, west for 1 segment, then 2, 3, 4 (the 12 first are what a patch and the outer ring
        // round a trunk choose from, all 16 the inner ring).
        std::vector<Block> leafLitter;
        std::vector<Block> wildflowers, pinkPetals;  // the same order: facing north, east, south, west for 1 flower, then 2, 3, 4
        Block poplarLog, redPoplarLeaves, orangePoplarLeaves, yellowPoplarLeaves, pumpkin, brownMushroom, redMushroom, fireflyBush, bush, shortDryGrass,
            tallDryGrass, largeFernLower, largeFernUpper, berryBush, melon, redShrub, poppy, dandelion;
        Block sunflowerLower, sunflowerUpper, roseBushLower, roseBushUpper, lilacLower, lilacUpper, peonyLower, peonyUpper, lilyPad;
    } b_;
};

}  // namespace falcon
