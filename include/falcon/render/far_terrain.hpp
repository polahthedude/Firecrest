#pragma once

// The far terrain of a console (FALCON_LOW_MEM, the Wii): a ring of flat-coloured columns past the loaded chunks, out to radius() chunks, so a render distance of 2 still has
// a horizon. The PC's LODs (lod_renderer.hpp) are textured, lit, made of many levels and cost the Wii ~25 MB; this is two height maps, one colour a face, a MB or two:
//   fine:   out to kFineRadius chunks, a cell a block, the real ground's height (the generator's surface of whole chunks), tiles of 4 x 4 chunks;
//   coarse: out to kRadius, cells of 8 blocks, the seed's cheapest prediction (smooth), tiles of 8 x 8 chunks, drawn where no fine tile is made yet. Off (kCoarse):
//           the fine ring alone reaches radius() (12 chunks, or FALCON_FAR_RADIUS), and the clouds as far (WorldRenderer::lowMemoryCloudReach).
// Made by the world's worker only when no chunk job waits, one tile at a time, the coarse ones first (the horizon). The cells inside the circle of the loaded chunks are left
// out (the tiles round it are meshed again when the player crosses into another chunk). A row of equal tops is one quad.
// The fine tiles are drawn with the block pictures (the same the chunks use: nothing more is loaded), the coarse ones in each picture's average colour; all of it dimmed
// by the light of the full sky (the light map's), so the night darkens it with the chunks.
// ponytail: no caves, and not what the player built (only the generator's ground).

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/util/priority_pool.hpp"
#include "falcon/worldgen/lod_surface.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <functional>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace falcon {

class BlockModels;

class FarTerrain {
public:
    // chunks: 12, or FALCON_FAR_RADIUS (4..12; args.txt on the Wii). ponytail: a test knob, a setting when someone wants to choose it in the game.
    // (read at the first use: the Wii sets its environment from args.txt in main)
    static int radius() {
        static const int r = [] {
            const char* e = std::getenv("FALCON_FAR_RADIUS");
            return e ? std::clamp(std::atoi(e), 4, 12) : 12;
        }();
        return r;
    }
    static constexpr bool kCoarse = false;  // the coarse ring (off: the fine one alone, to radius())
    struct Level {
        int tileChunks, cell;  // a tile's side in chunks, a cell's in blocks
        worldgen::LodMode mode;
        [[nodiscard]] constexpr int cells() const { return tileChunks * 16 / cell; }
    };
    static constexpr Level kLevels[2] = {{4, 1, worldgen::LodMode::Chunk}, {8, 8, worldgen::LodMode::Preliminary}};

    FarTerrain(std::shared_ptr<const worldgen::OverworldGenerator> generator, std::vector<worldgen::LodTrees> trees, worldgen::LodTreeBlocks realTrees, worldgen::LodPlantBlocks realPlants,
               worldgen::LodStructures structures, PriorityPool& pool, BlockModels& models, gl::GLuint quadIndices);
    ~FarTerrain();
    FarTerrain(const FarTerrain&) = delete;
    FarTerrain& operator=(const FarTerrain&) = delete;

    // Main thread, every frame: asks for the tiles round the player (when `idle`: no chunk job waits), meshes the ones that came back or whose hole moved.
    // `idle`: no chunk job waits (a tile is made then). Otherwise a tile goes ahead of the chunk jobs now and then: after kStarved frames once `settled` (the chunks
    // round the player are there), four times that before.
    // `drawn(cx, cz)`: whether the chunks draw that chunk now (meshed, inside the render distance): only those are cut out, so a chunk not drawn yet shows its LOD.
    void update(int playerChunkX, int playerChunkZ, int nearChunks, const std::function<bool(int, int)>& drawn, bool idle, bool settled);
    // Before the chunks, with depth: the chunks are nearer and drawn over it.
    // `light`: what the light map makes of full sky light and no block light (the time of day, the Brightness option).
    void render(const Matrix4f& viewProj, double camX, double camY, double camZ, const std::array<float, 3>& fogColor, float fogStart, float fogEnd,
                const std::array<float, 3>& light);

    [[nodiscard]] int tiles() const { return static_cast<int>(tiles_.size()); }
    [[nodiscard]] std::size_t gridBytes() const;  // (of bytes(): the tiles' columns, kept to mesh them again)
    [[nodiscard]] std::size_t bytes() const;

    // 16 bytes: the place in the tile (eighths of a block), the picture (a layer of the block texture array; -1: none, the colour alone; kMosaic), where on it (eighths of a
    // block for a block's picture, blocks for the mosaic: an eighth of it; they repeat), the colour
    // (the biome's tint for the tinted pictures, white for the others, times the face's shade).
    struct Vertex {
        std::int16_t x, y, z, layer;
        std::int16_t u, v;
        std::uint8_t r, g, b, a;
    };
    // The pictures (layers of the block texture array; kMosaic: the grass mosaic).
    static constexpr std::int16_t kMosaic = -2;
    struct Pictures {
        std::int16_t grass = -1, grassSide = -1, grassOverlay = -1, dirt = -1, stone = -1, sand = -1, snow = -1, terracotta = -1, mycelium = -1, gravel = -1, water = -1, ice = -1, log = -1;
        std::array<std::int16_t, 8> leaves{};
    };
    // A tile's columns as quads (four vertices each), the cells of the chunks `skip` says no to left out; with `pictures`, textured.
    struct Meshed {
        std::vector<Vertex> solid, water;  // (the water drawn after, see-through)
    };
    template <class Skip>
    // (`occlusion`: the tops darkened at their corners, ambient occlusion; only near, kOcclusionRadius, where it shows: it keeps quads from merging)
    [[nodiscard]] static Meshed mesh(const worldgen::LodGrid& grid, const Level& level, int tileX, int tileZ, const Pictures* pictures, bool occlusion,
                                     const BlockModels* models, bool plants, Skip&& skip);
    static constexpr int kOcclusionRadius = 8;  // chunks
    static constexpr int kPlantRadius = 6;      // chunks: the grass and flowers drawn this far

private:
    using Key = std::array<int, 3>;  // level, tile x, tile z
    struct Tile {
        std::shared_ptr<const worldgen::LodGrid> grid;  // null while it is being made
        struct Part {
            gl::GLuint buffer = 0, vao = 0;
            int quads = 0;
        };
        std::array<Part, 2> parts;  // the ground, the water
        int meshedX = 0, meshedZ = 0;
        std::uint64_t meshedBits = 0;  // the chunks it gave way to when meshed (FarTerrain::update)
        bool meshed = false, hidden = false;  // hidden: stale with no columns to mesh it again (its old mesh would overlap the chunks)
        bool making = true;  // the worker is making its columns (the first time: nothing drawn yet; again: the old mesh is)
    };
    static void release(Tile& tile);
    // The worker makes the columns of a tile: next (ahead of the chunk jobs that came after it was asked for: they would keep it waiting for ever while a village's
    // chunks are made).
    void ask(const Key& key);
    std::shared_ptr<const worldgen::LodSurface> surface_;
    PriorityPool& pool_;
    BlockModels& models_;
    Pictures pictures_;
    gl::GLuint quadIndices_;
    ShaderProgram program_;
    gl::GLint uViewProj_ = -1, uOffset_ = -1, uFogColor_ = -1, uFogRange_ = -1, uLight_ = -1, uTex_ = -1, uMosaic_ = -1;
    // The grass mosaic: 8 x 8 blocks of the grass top, each turned as the game turns the one there (the block state's four turned models, picked by the
    // position's random), so that a field stays one quad a row and still looks like the game's grass. (It repeats every 8 blocks.)
    gl::GLuint mosaic_ = 0;
    std::map<Key, Tile> tiles_;
    std::shared_ptr<std::mutex> doneMutex_ = std::make_shared<std::mutex>();
    std::shared_ptr<std::vector<std::pair<Key, std::shared_ptr<const worldgen::LodGrid>>>> done_ =
        std::make_shared<std::vector<std::pair<Key, std::shared_ptr<const worldgen::LodGrid>>>>();
    [[nodiscard]] bool fineReady(int chunkX, int chunkZ) const;  // a fine tile with its ground holds the chunk
    bool asked_ = false;  // one tile is made at a time (the Wii has one worker)
    // Frames a tile has waited for the worker to have nothing else to do: past kStarved one goes ahead of the chunk jobs (a world whose chunks keep the worker busy,
    // a village's, still gets its horizon). ponytail: frames, not seconds.
    int starved_ = 0;
    static constexpr int kStarved = 180;
};

}  // namespace falcon
