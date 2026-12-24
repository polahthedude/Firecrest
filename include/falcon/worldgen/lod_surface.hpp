#pragma once

// The surface of the world without making the world: what a distant level of detail (LOD) is drawn from. A column's height is predicted from the seed's noise
// (no chunk is generated, no block is placed), and what its top is made of (grass, sand, snow, leaves ...) and the tint of the biome come from the biome, the height and the sea
// level, so a LOD can be made for any place in a few microseconds a column instead of the milliseconds a chunk takes. The renderer draws it with the block textures.

#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdint>
#include <array>
#include <functional>
#include <deque>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace falcon::worldgen {

// How the height of a column is predicted.
enum class LodPredictor : std::uint8_t {
    Preliminary,  // the game's preliminary surface level: one evaluation of a function of x and z (smooth terrain, no jagged detail), for the far levels
    Density,      // the final density point-sampled downward from there (what a chunk would hold, to a block, caves apart), for the near ones
};

// What a biome grows, as far as a distant forest needs to be drawn: how many trees a chunk has, the kind of the commonest (0 none, 1 oak, 2 birch, 3 spruce, 4 acacia,
// 5 jungle, 6 cherry, 7 dark oak) and its usual height. The decorator knows (Decorator::treeFacts); the surface only uses the numbers.
struct LodTrees {
    float perChunk = 0.0f;
    int kind = 0;
    int height = 0;
};

// The real trees (Decorator::treeBlocks): every log and leaf block of the trees reaching into a square, for the grids of LodMode::Chunk with cells a block wide.
using LodTreeBlocks = std::function<void(int x0, int z0, int size, const std::function<int(int, int)>& groundAt, const std::function<void(int, int, int, bool, int)>& block)>;

// What the top of the ground is made of, which says what lies under it: the side of a cliff shows the grass, then the dirt, then the stone (render/lod_renderer.cpp).
enum class LodGround : std::uint8_t { Grass, Sand, Terracotta, Snow, Stone, Mycelium, Gravel, Water };

// The decorator's own plants (grass, flowers, ...) in a square, each block to `block` (its place and state id); groundAt(x, z): the top block's y and what it is.
using LodPlantBlocks = std::function<void(int x0, int z0, int size, const std::function<std::pair<int, LodGround>(int, int)>& groundAt,
                                          const std::function<void(int, int, int, std::uint16_t)>& block)>;

// The world's own structures, for the Chunk grids: a chunk's ground with their terrain adaptation (as OverworldGenerator::surfaceHeights gives it), and their blocks
// placed over the ground (`surface`: the y above the top block, index x + 16 * z): each block's place, state id, and whether it makes a column (a full block, stairs,
// a slab) or is drawn as its model (a fence, a lantern, a crop).
struct LodStructures {
    std::function<void(int chunkX, int chunkZ, std::array<std::int16_t, 256>& heights, std::array<std::int16_t, 256>* layerBottom, std::array<std::int16_t, 256>* under)> heights;
    std::function<void(int chunkX, int chunkZ, const std::array<std::int16_t, 256>& surface, const std::function<void(int, int, int, std::uint16_t, bool)>& block)> blocks;
};

// The game's colour maps (the grass and the foliage picture of the resource pack), asked by temperature and downfall for 0xRRGGBB; empty: the corners of the maps, interpolated.
struct LodColourMaps {
    std::function<std::uint32_t(float, float)> grass, foliage;
};

struct LodColumn {
    std::int16_t height = 0;  // the top of the column: the tree tops, the ground, or the sea surface over water
    std::int16_t floor = 0;   // the ground (under water: the sea floor)
    std::uint8_t r = 0, g = 0, b = 0;  // the tint of the top: what the texture of the top is multiplied by (the biome's grass, foliage or water colour; white where nothing tints it)
    bool water = false;
    bool ice = false;         // the sea is frozen over
    std::uint8_t tree = 0;    // the kind of the leaves on top (LodTrees::kind), 0 for bare ground and water
    LodGround ground = LodGround::Grass;
    bool bareSnow = false;    // snow over rock (a mountain top) rather than over earth (a cold plain)
    std::uint8_t canopy = 0;  // how many blocks of leaves stand on the ground in this column (height - canopy is the ground)
    bool trunk = false;       // the tree's own column: its trunk stands here
    std::uint16_t topBlock = 0, sideBlock = 0;  // a structure's column: the state ids of its top block and of its walls (0: none, the ground's own look)
    // A gap (LodMode::Chunk only): the top layer reaches down to layerBottom, with air under it down to `under` (the ground below). None when under >= layerBottom.
    std::int16_t layerBottom = 0, under = 0;
};

// How a grid of columns gets its heights.
enum class LodMode : std::uint8_t {
    Preliminary,  // the preliminary surface everywhere: the cheapest, smooth terrain
    Residual,     // the preliminary surface, corrected by the real height on a sparse grid (mountains keep their height for a fraction of the cost)
    Direct,       // the real height of every column, probed one column at a time (about 200 microseconds each)
    Chunk,        // the real height of every column, from the density of whole chunks (about 16 microseconds a column when the cells are blocks: the nearest, finest ones)
};

// The columns of one square of the world, sampled every `cell` blocks, with one extra column all round (for the slope of the edge columns).
struct LodGrid {
    int side = 0;  // columns a side: cells + 3 (the cells, the ring round them, and one more)
    std::vector<LodColumn> columns;
    // i and j run -1 .. cells + 1: the square itself is 0 .. cells.
    // The plants on it (LodMode::Chunk grids of blocks, with realPlants): each block, x and z from the square's corner.
    struct Plant {
        std::int16_t x, y, z;
        std::uint16_t block;
    };
    std::vector<Plant> plants;
    std::array<float, 5> ms{};  // how long its parts took: the heights, the colours, the trees, the structures, the plants
    [[nodiscard]] const LodColumn& at(int i, int j) const { return columns[static_cast<std::size_t>((j + 1) * side + (i + 1))]; }
};

class LodSurface {
public:
    static constexpr int kSeaLevel = 63;

    // `trees` is what each biome grows, by biome id (empty: no forests).
    // `realTrees`: the decorator's own trees, for the block-wide Chunk grids (else the trees are a guess from `trees`).
    explicit LodSurface(std::shared_ptr<const OverworldGenerator> generator, std::vector<LodTrees> trees = {}, LodColourMaps maps = {}, LodTreeBlocks realTrees = {},
                        LodPlantBlocks realPlants = {}, LodStructures structures = {});

    // Thread-safe (the generator's queries are).
    [[nodiscard]] LodColumn column(int x, int z, LodPredictor how) const;
    // The columns of the square of cells x cells cells of `cell` blocks that starts at (originX, originZ), each read in the middle of its cell, plus the ring of columns round them.
    [[nodiscard]] LodGrid grid(int originX, int originZ, int cell, int cells, LodMode mode) const;

private:
    using Kind = LodGround;
    struct Look {
        Kind kind = Kind::Grass;
        float temperature = 0.5f;
        std::uint8_t r = 0, g = 0, b = 0;           // the tint of the top of the ground (the grass colour; white for the rest)
        std::uint8_t waterR = 0, waterG = 0, waterB = 0;
        std::uint8_t leafR = 0, leafG = 0, leafB = 0;  // oak, acacia, jungle and dark oak leaves: the biome's foliage tint (not its grass tint)
        bool frozen = false;                        // its water is ice
    };
    [[nodiscard]] LodColumn paint(int x, int z, int floor, bool varied) const;  // the colour and the sea of a column whose ground is at `floor`; `varied`: trees and shades
    std::shared_ptr<const OverworldGenerator> generator_;
    std::vector<Look> looks_;  // by biome id
    std::vector<LodTrees> trees_;
    LodTreeBlocks realTrees_;
    LodPlantBlocks realPlants_;
    LodStructures structures_;
    // The ground of the chunks the last grids read (a tile's ring reaches into its neighbours' chunks, made next): ponytail: the last kChunkCache, oldest out.
    struct ChunkGround {
        std::int64_t key;
        std::array<std::int16_t, 256> heights, layerBottom, under;
    };
    static constexpr std::size_t kChunkCache = 64;
    mutable std::mutex cacheMutex_;
    mutable std::deque<ChunkGround> cache_;
    // The tint of a kind of leaves in a biome's look (the foliage colour, or the leaves' own).
    [[nodiscard]] static std::array<std::uint8_t, 3> leafTint(const Look& look, int kind);
};

}  // namespace falcon::worldgen
