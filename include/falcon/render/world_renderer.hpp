#pragma once

#include <cstdlib>
#include <future>

#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/util/free_spans.hpp"
#include "falcon/util/priority_pool.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/chunk_cache.hpp"
#include "falcon/world/mesher.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/world/terrain.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <map>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon {

class WorldPipeline;

// Where the player's eyes are and what they look at.
struct Camera {
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    Look look;
    float fov = 70.0f;  // vertical, degrees
    // View bobbing from walking (zero when the option is off): see bobTransform().
    float bobX = 0.0f;
    float bobY = 0.0f;
    float bobRollDegrees = 0.0f;
    float bobPitchDegrees = 0.0f;
    // Nausea's sway: the view stretched by this much along an axis turned by so many degrees (1: none).
    float swayStretch = 1.0f;
    float swayDegrees = 0.0f;
};

// The view matrix of a camera: its rotation, with the bobbing in front.
[[nodiscard]] inline Matrix4f cameraView(const Camera& camera) {
    Matrix4f rotation = viewRotation(camera.look);
    if (camera.swayStretch != 1.0f) {
        // Turned about (0, 1, 1) / sqrt 2, stretched along x and turned back: I + (stretch - 1) d dT, d where the turn takes the x axis.
        const float a = camera.swayDegrees * 0.017453292f, s = std::sin(a) * 0.70710678f;
        const float d[3] = {std::cos(a), s, -s};
        Matrix4f sway = Matrix4f::identity();
        for (int col = 0; col < 3; ++col) {
            for (int row = 0; row < 3; ++row) sway.m[static_cast<std::size_t>(col * 4 + row)] += (camera.swayStretch - 1.0f) * d[col] * d[row];
        }
        rotation = sway * rotation;
    }
    if (camera.bobX == 0.0f && camera.bobY == 0.0f && camera.bobRollDegrees == 0.0f && camera.bobPitchDegrees == 0.0f) return rotation;
    return bobTransform(camera.bobX, camera.bobY, camera.bobRollDegrees, camera.bobPitchDegrees) * rotation;
}

// What a frame cost and what is loaded, for the debug screen and the benchmark.
struct RenderStats {
    int chunksLoaded = 0;
    int sectionsLoaded = 0;     // sections with a mesh on the GPU
    int sectionsDrawn = 0;      // ... that passed culling this frame
    std::size_t quadsDrawn = 0;
    std::size_t quadsTotal = 0;
    std::size_t meshBytes = 0;   // vertex data on the GPU
    std::size_t levelBytes = 0;  // block data in RAM
    std::size_t cachedChunks = 0;  // chunks that left the loaded area and are kept as small compressed copies
    std::size_t cacheBytes = 0;    // what those copies take
    std::size_t textureBytes = 0;
    // What the worker threads spent so far, summed over every job (where the time of loading chunks goes). Wall-clock time of one job on one thread.
    struct StageTime {
        double milliseconds = 0.0;
        long jobs = 0;
    };
    StageTime terrainTime, decorateTime, lightTime, meshTime, packTime;
    int jobsWaiting = 0;
    long draftsMade = 0;        // chunks drawn as bare ground first (FALCON_LOW_MEM)
    double missingChunks = 0;   // chunks in the render distance with nothing drawn, not even a draft: the sum over missingLooks looks
    long missingLooks = 0;
    int jobsInFlight = 0;       // chunks being made or meshed (running or waiting)
    long framesSeen = 0, holeFrames = 0;  // frames so far, and those with a chunk inside the render distance not drawn yet (a hole)
    int uploadsThisFrame = 0;
    long editsShown = 0;  // sections meshed again for an edit so far, how long they took to be drawn in all, and the longest (ms)
    double editMillis = 0.0, editWorst = 0.0;
    int drawCalls = 0;          // OpenGL draw calls the world took this frame
    int drawCommands = 0;       // runs of quads drawn (with multi-draw, many commands share one call)
    bool occlusionCulling = false;
    bool multiDraw = false;
};

// How far around the player (in chunks) chunks are generated and kept, for a render distance: the drawn disk of radius R plus a
// margin. A chunk is ready once it and its 8 neighbours are lit, and a chunk is lit once ITS 8 neighbours exist, so a chunk in
// the drawn disk needs chunks up to 2 further out in each axis. On a diagonal the farthest one needed is at squared distance
// R^2 + 4*sqrt(2)*R + 8, which is more than (R + 2)^2 (the old margin) but at most (R + 3)^2 = R^2 + 6R + 9 for every R. With
// R + 2 the diagonal chunks at the rim were never made, so at a small render distance the loading area could never be declared
// ready: the loading screen never went away at render distance 2.
[[nodiscard]] constexpr int streamRadius(int renderDistance) { return renderDistance + 3; }

// How far along one chunk of the loading area is, for the loading screen's chunk map (like the game's chunk statuses).
enum class ChunkLoadState : std::uint8_t {
    None,       // not asked for yet
    Queued,     // being generated
    Generated,  // the blocks exist, no light yet
    Lit,        // lit, but its neighbours are not all lit yet
    Ready,      // it and its 8 neighbours are lit: it can be meshed and drawn
};

// Draws the blocks of a level and keeps the right chunks loaded around the player.
//
// Everything that can be done off the main thread is: chunks are generated and meshed by a small pool of worker
// threads, nearest to the player first. The main thread only uploads finished meshes (a few per frame, within a
// time budget, so loading never causes a hitch) and draws. Drawing is cheap by construction: merged quads, 20
// bytes a vertex, one draw call per visible section, sections outside the view or beyond the render distance
// skipped, opaque sections drawn front to back so hidden pixels are rejected early.
struct PackedVertex;  // the world's vertex on the GPU (world_renderer_internal.hpp)

class WorldRenderer {
public:
    // `overworld`: the game-exact generator (null: the simple built-in terrain, which Superflat always uses).
    WorldRenderer(BlockModels& models, std::int64_t seed, TerrainStyle style, unsigned workerThreads, std::shared_ptr<const worldgen::OverworldGenerator> overworld = nullptr,
                  const FlatSettings* flat = nullptr, std::shared_ptr<const BiomeGrid> flatBiomes = nullptr);
    ~WorldRenderer();
    WorldRenderer(const WorldRenderer&) = delete;
    WorldRenderer& operator=(const WorldRenderer&) = delete;

    // Another dimension: every chunk of the one that was here goes, and the chunks that come next are made by this generator (null: the simple terrain), decorated by this
    // decorator, with these edits put back. `skylight` false (the Nether) has no sky light at all. Main thread only; it waits for the workers to finish what they were doing.
    struct DimensionWorld {
        std::shared_ptr<const worldgen::OverworldGenerator> generator;
        std::shared_ptr<const Decorator> decorator;  // (the Overworld's)
        std::shared_ptr<const WorldPipeline> pipeline;  // (what makes the bare ground of the drafts; null: none)
        std::function<void(Chunk&, int, int, const worldgen::ChunkExtras&)> decorate;  // what finishes a chunk after its terrain (null: the decorator's)
        std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> makeChunk;  // the whole chunk, in place of generator + decoration
        std::shared_ptr<WorldEdits> edits;
        bool skylight = true;
    };
    void enterDimension(DimensionWorld world);
    // The loaded chunks, their meshes and the work for them let go (enterDimension does it too: first, to make room for the next one).
    void leaveDimension();
    // The whole chunk (terrain, features, structures) in place of the generator and the decorator; set before chunks are asked for.
    void setChunkMaker(std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> make) { makeChunk_ = std::move(make); }
    [[nodiscard]] Level& level() { return level_; }
    [[nodiscard]] const Level& level() const { return level_; }
    [[nodiscard]] const TerrainGenerator& generator() const { return generator_; }
    // Where a new player stands, and the height of the ground in a column, from whichever generator makes the chunks.
    [[nodiscard]] TerrainGenerator::Spawn findSpawn(const worldgen::OverworldGenerator::ChunkMaker& finished = {}) const;
    // The same on a worker, not waited for: the loading screen goes on drawing while it looks (it can take ten seconds on the Wii).
    [[nodiscard]] std::future<TerrainGenerator::Spawn> startSpawnSearch(worldgen::OverworldGenerator::ChunkMaker finished = {}) const;
    [[nodiscard]] int surfaceHeight(int x, int z) const;
    [[nodiscard]] const worldgen::OverworldGenerator* overworld() const { return overworld_.get(); }
    [[nodiscard]] std::shared_ptr<const Decorator> decoratorPtr() const { return decorator_; }
    // FALCON_LOW_MEM: the mesh buffer for this render distance, right after the renderer is made. In the first update what the session had loaded by then
    // lay in the way: 12 MB (render distance 6) missed by a hair and the world got 6.
    void reserveMeshes(int renderDistance);
    [[nodiscard]] bool draftsOn() const { return draftsOn_ && draftPipeline_ != nullptr && skylight_ && !remote_; }
    void setDraftPipeline(std::shared_ptr<const WorldPipeline> pipeline) { draftPipeline_ = std::move(pipeline); }
    // A thick fog of the dimension (the Nether: from 10 blocks to 96, whatever the render distance): blocks. Call every frame; a start beyond the end (or 0, 0) is none.
    void setEnvironmentFog(float start, float end) {
        envFogStart_ = start;
        envFogEnd_ = end;
    }
    // The Brightness option (0..1) that lifts the dark end of the light map.
    void setBrightness(float brightness) { brightness_ = brightness; }
    void setMipmapLevels(int levels) { models_.setMipmapLevels(levels); }
    // The sky of this moment (world/day_cycle.hpp): its colours, the sun, the moon, the stars, and how much of the sky's light the night takes away. Call every frame.
    void setSky(const daycycle::Sky& sky) { skyState_ = sky; }
    // The darkness effect (LightTexture): `scale` taken off every light level (its pulse), `blend` (0..1) off the Brightness option.
    void setDarkness(float scale, float blend) { darknessScale_ = scale, darknessBlend_ = blend; }
    void setBossDarkness(float amount) { bossDarkness_ = amount; }  // a Wither's bar, 0..1: all light goes dim and red, a torch's too
    // How many levels of sky light the night takes away just now (0 by day): what the rules of the game (spawning, sleeping) subtract from the sky light they read.
    [[nodiscard]] float skyDarkSteps() const { return skyState_.darkSteps; }
    // The light the player carries (a torch in the hand): `level` (0..15; 0 is none) shines from the block (x, y, z), spreading and
    // fading one level a block and stopping at walls like block light does, but follows the player without touching the chunks'
    // light. Cheap to call every frame: the light is only worked out again when the block, the level or the blocks around change.
    void setCarriedLight(int x, int y, int z, int level);
    // The eyes are under water (on = true): no sky, and the world fades into `color` (0..1) from `fogStart` to `fogEnd` blocks away.
    // Call every frame; `on = false` goes back to the sky and the render distance's fog.
    [[nodiscard]] bool underwater() const { return underwater_; }
    void setUnderwater(bool on, const std::array<float, 3>& color = {0.0f, 0.0f, 0.0f}, float fogStart = 0.0f, float fogEnd = 0.0f) {
        underwater_ = on;
        waterFogColor_ = color;
        waterFogStart_ = fogStart;
        waterFogEnd_ = fogEnd;
    }
    // How far the clouds reach on a console: 4 render distances.
    [[nodiscard]] float lowMemoryCloudReach() const { return cloudReach_; }
    // The Smooth Lighting option: per-corner light and ambient occlusion, or flat per-face light. Changing it re-meshes
    // everything (the light is baked into the vertices).
    void setSmoothLighting(bool on);
    void setPlainDistance(bool on);  // blocks far off without their pictures (FALCON_PLAIN: from how many chunks)
    void setGroundFirst(bool on);    // the drafts
    void setBiomeBlend(int radius);  // Biome Blend: 0..7 blocks round each
    void setSectionFade(double seconds) { fadeSeconds_ = static_cast<float>(seconds); }  // Chunk Fade: how long a chunk's sections take to appear
    void setTextureFiltering(int mode, int anisotropy);  // 0 none, 1 RGSS (nothing on the Wii: it has no shader for it), 2 anisotropic
    // Improved Fog: the terrain fades into the sky that is behind it, not into one colour. ponytail: the blocks only (mobs that far off are not drawn), and
    // nothing on the Wii, whose fog is one colour.
    void setImprovedFog(bool on) { improvedFog_ = on; }
    // Improved Transparency: the see-through faces inside a section are drawn farthest first too. ponytail: sorted, where the game blends without an order;
    // particles and clouds keep their place before or after the water.
    void setImprovedTransparency(bool on);
    // How many of the worker threads make chunks (the rest sleep): all of them while the world loads, fewer while it is played.
    void setActiveWorkers(unsigned n) { pool_.setActive(n); }
    [[nodiscard]] unsigned activeWorkers() const { return pool_.activeCount(); }
    void reloadSkyPictures();  // other resource packs are on: the sun, the moon and the End's sky
    void reloadChunks() { remeshAll(); }  // F3 + A: every section is built again
    // The Leaves video option: true draws leaves see-through (Cutout), false solid (Opaque). Re-meshes the world on a change.
    void setCutoutLeaves(bool on);
    // The world's edits: every block changed through setBlock() is recorded in them, and every chunk made (again) has its edits put back before it is
    // used. Set once, before the first update().
    void runOnWorker(std::function<void()> job);  // before the chunks that wait; dropped with them (its captures freed) when they are
    void setEdits(std::shared_ptr<WorldEdits> edits) { edits_ = std::move(edits); }
    // A loaded chunk's biomes as the edits have them now (/fillbiome); reloadChunks() then shows them.
    void refreshBiomes(ChunkPos pos) {
        if (Chunk* chunk = level_.chunk(pos); chunk != nullptr && edits_) edits_->applyBiomes(pos, *chunk);
    }
    // A small model drawn on top of the world with the world's shader (the held item): `mvp` takes its 0..1 space to the screen.
    void drawHeld(const Matrix4f& mvp, const std::vector<MeshVertex>& vertices);
    // The same for a model drawn again and again unchanged (an item in a mob's hand): its vertices lit (sky and block light 0..15) and
    // packed once, kept in a buffer of their own (on the Wii its display list is kept too); one not drawn for 600 held draws is let go.
    void drawHeldKept(const Matrix4f& mvp, std::uint32_t id, const std::vector<MeshVertex>& vertices, int sky, int block);
    // The view and projection of the last frame drawn (the world is drawn relative to the camera): for drawing other things in it.
    [[nodiscard]] const Matrix4f& viewProjection() const { return lastViewProj_; }
    [[nodiscard]] float farPlane() const { return lastFar_; }  // (of that projection: nothing farther is drawn)
    // The sky and block light (0..15) of a block (full sky where no light is known yet).
    void lightAt(int x, int y, int z, int& sky, int& block) const;
    // The same with the light the player carries (a held torch) counted in: what lights things drawn near the player that are not part of a mesh (dropped items).
    void lightAtWithCarried(int x, int y, int z, int& sky, int& block) const;
    [[nodiscard]] bool smoothLighting() const { return smoothLighting_; }  // the Smooth Lighting option

    // Loads and unloads chunks around the player (block coordinates) for a render distance in chunks, and uploads
    // finished meshes for at most `uploadBudgetMs`.
    void update(double playerX, double playerZ, int renderDistance, double uploadBudgetMs);
    // A zoom (the spyglass) looks far. While it lasts, the chunks in the cone the camera looks into, out to `reachChunks`, are generated, lit and
    // drawn as real chunks (the ones beyond the render distance; the rest is as it was). `dirX`, `dirZ`: where the camera looks (horizontally), `halfAngleDegrees`: how wide
    // the cone is on each side. Call it every frame; a reach of 0 (or no further than the render distance) ends it, and the chunks go back to the cache.
    void setZoom(double x, double z, float dirX, float dirZ, float halfAngleDegrees, int reachChunks);
    // How far, in chunks, the world is drawn as chunks now: the render distance, or the reach of the zoom's cone when that is further.
    [[nodiscard]] int drawRadius(int renderDistance) const { return renderDistance > zoomReach_ ? renderDistance : zoomReach_; }
    // The fog closes in here, in chunks, and nothing beyond is drawn, though the chunks are kept (3D on a 3DS). A zoom goes over it.
    void setShownDistance(int chunks) { shownDistance_ = chunks; }
    [[nodiscard]] int shownRadius(int renderDistance) const {
        const int whole = drawRadius(renderDistance);
        return shownDistance_ > 0 && zoomReach_ <= 0 && shownDistance_ < whole ? shownDistance_ : whole;
    }
    // The far plane of the chunks' pictures: across, the render distance (and a bit more); up and down, the farthest the world goes from the eyes. A camera at y 430 looks at chunks
    // 360 blocks below it, which a far plane of the render distance alone cut off.
    [[nodiscard]] static float farPlaneFor(int radiusChunks, double cameraY);
    // 0..1: how much of the area within `radius` chunks is generated and meshed. 1 means everything is on screen.
    [[nodiscard]] float loadProgress(int radius) const;
    // How far one chunk is, for the loading screen's chunk map (main thread).
    [[nodiscard]] ChunkLoadState chunkLoadState(ChunkPos pos) const;
    // True once the section holding the block (x, y, z) is generated and its mesh is on the GPU (or it has nothing to draw):
    // what the game waits for before it takes the loading screen away, so the player never opens their eyes in empty space.
    [[nodiscard]] bool sectionReady(int x, int y, int z) const;
    // The latest mesh asked for of the section round a block, and whether that one (or a later one) is what is drawn by now.
    [[nodiscard]] std::uint32_t meshAsked(int x, int y, int z) const;
    [[nodiscard]] bool meshShows(int x, int y, int z, std::uint32_t asked) const;
    // True if the chunk is currently loaded and within the active render distance.
    [[nodiscard]] bool isChunkRendered(int chunkX, int chunkZ) const;
    [[nodiscard]] bool isBlockInRenderedChunk(int x, int z) const;
    // True if the chunk is rendered and currently in the view frustum / visible to the camera.
    [[nodiscard]] bool isChunkVisible(int chunkX, int chunkZ) const;

    // Draws the sky and the blocks. The framebuffer must be cleared (depth too); this leaves depth test on.
    void render(const Camera& camera, int framebufferWidth, int framebufferHeight, int renderDistance);
    // Splitscreen: a second camera the chunks are made, meshed and kept round as well, told before update(). setView says which of the
    // two render() draws next: 0 the player's, always the first of a frame, or 1.
    // The first time it makes the grid of sections bigger (0.6 MB): false when there is no room for it.
    bool setSecondCamera(const Camera& camera);
    void clearSecondCamera();  // (one again)
    void setView(int view) { view_ = view; }
    [[nodiscard]] int view() const { return view_; }
    // Coloured lines in the world (the F3 + G chunk borders, the F3 + B hitboxes). Positions are world coordinates; `width` is in pixels (1 is a plain line, more is drawn as a strip
    // that keeps its width on the screen); `onTop` lines are not hidden by the world.
    struct DebugLine {
        double ax, ay, az, bx, by, bz;
        float r, g, b, a;
        float width = 1.0f;
        bool onTop = false;
    };
    void drawDebugLines(const Camera& camera, int framebufferWidth, int framebufferHeight, const std::vector<DebugLine>& lines);
    // Black outline of one block (the one the player looks at).
    // (`highContrast`, the High Contrast Block Outline option: cyan on a wide black line.)
    void drawSelection(const Camera& camera, int framebufferWidth, int framebufferHeight, int x, int y, int z, bool highContrast = false);
    // The ten pictures of a block being dug (destroy_stage_0..9); without them no cracks are drawn.
    void setBreakImages(const std::vector<Image>& stages);
    // The cracks on the block being dug, `stage` 0..9 (LevelRenderer: the picture is multiplied into the block's colours, so grey is no change).
    void drawBreakOverlay(const Camera& camera, int framebufferWidth, int framebufferHeight, int x, int y, int z, int stage);
    // Turns off what render() turned on, so the GUI can draw.
    void endFrame();
    // The water and other see-through blocks render() left for later: drawn after the entities, so a fish under the sea is seen through
    // its surface and not over it (the game draws its translucent terrain after the entities too).
    void renderTranslucent();

    // A world a server sends: chunks come from receiveChunk (any thread) and are let go by forgetChunk; none are made here.
    void setRemote(bool on) { remote_ = on; }
    [[nodiscard]] bool remote() const { return remote_; }
    // `unpack` makes the chunk: called on a worker once the player is near it (a server sends 13 x 13 chunks at render distance 2 too), until when it
    // waits packed, with the blocks that change in it meanwhile. Main thread.
    void receiveChunk(ChunkPos pos, std::function<std::shared_ptr<Chunk>()> unpack);
    void setSkylight(bool on) { skylight_ = on; }  // (the server's dimension has a sky)
    void forgetChunk(ChunkPos pos);
    void forgetAllChunks();  // another world: every chunk of the old one goes (in order with the chunks that come after)

    // Changes a block and remeshes the sections it touches at once.
    bool setBlock(int x, int y, int z, Block block);
    // Block entity quads (sign text, banner patterns): `extras(chunkX, sectionIndex, chunkZ, out)` adds a section's to each snapshot the
    // mesher gets (called on this thread); remeshBlock builds the section of a block whose quads changed again at once.
    void setBlockExtras(std::function<void(int, int, int, std::vector<BlockExtra>&)> extras) { blockExtras_ = std::move(extras); }
    void remeshBlock(int x, int y, int z);
    void setChunkBiomes(ChunkPos pos, std::shared_ptr<const BiomeGrid> biomes);  // (a server's chunks_biomes: the tints are worked out again)
    // Between these two, setBlock only records what it touched and the meshes and the light are redone once, at the end (an explosion changes hundreds of blocks).
    void beginBatch() { ++batchDepth_; }
    void endBatch();
    void endOpenBatches() { if (batchDepth_ > 0) batchDepth_ = 1, endBatch(); }  // (after an exception left some open)

    [[nodiscard]] RenderStats stats() const { return stats_; }
    // GPU time of the last finished world pass, in milliseconds (0 until a measurement is back).
    [[nodiscard]] double gpuMillis() const { return gpuMillis_; }
    // The GPU timer queries cost the driver something every frame, so they only run while somebody looks at the number (F3, the benchmark).
    void setGpuTiming(bool on) { gpuTiming_ = on; }

private:
    struct SectionKey {
        int x, z, y;
        bool operator==(const SectionKey&) const = default;
    };
    struct SectionKeyHash {
        std::size_t operator()(const SectionKey& k) const {
            return std::hash<std::uint64_t>()((static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.x)) * 73856093u) ^
                                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.z)) * 19349663u) ^
                                              (static_cast<std::uint64_t>(static_cast<std::uint32_t>(k.y)) * 83492791u));
        }
    };
    // A section's mesh lives in one big shared vertex buffer (the arena) at `arenaBase` (in vertices), so the whole world is
    // drawn with one bound vertex array and no per-section buffer switches.
    struct SortedQuads {
        std::vector<std::array<float, 3>> centres;
        std::vector<std::uint32_t> indices;
        std::array<float, 3> from{1.0e9f, 0.0f, 0.0f};  // the camera, from the section's corner, when they were sorted
    };
    struct GpuSection {
        std::uint32_t arenaBase = 0;   // first vertex in the arena
        std::uint32_t arenaVerts = 0;  // vertices reserved there (opaque + cutout + translucent)
        std::uint16_t page = 0;        // 0: the arena; n: pages_[n - 1] (FALCON_LOW_MEM)
        int opaqueVertices = 0;
        int cutoutVertices = 0;
        int translucentVertices = 0;
        // How many vertices of the opaque and of the cutout part face each way (east, west, up, down, south, north, other): the parts are
        // stored in that order, so the draw can skip the directions that turn away from the camera.
        std::array<int, kFacingGroups> opaqueGroups{}, cutoutGroups{};
        bool lodFar = false;      // built without the leaf faces between leaf blocks (it was far from the player)
        bool plain = false;       // built for far off, without pictures (meshSection)
        bool lodMatters = false;  // it has such faces: worth building again when it crosses the line
        float born = -1.0e9f;     // when it first appeared (Chunk Fade)
        std::shared_ptr<SortedQuads> sorted;  // its see-through quads, when their order matters (Improved Transparency)
        unsigned leftOut = 0;     // the directions (a bit each) it has quads of that are not kept here (facingHidden)
    };
    struct VisibleSection {
        const GpuSection* section;
        float ox, oy, oz;
        float distance2;
        int chunkX = 0, chunkZ = 0;
    };
    void drawSorted(const VisibleSection& v, SortedQuads& quads);
    struct MeshResult {
        SectionKey key;
        std::uint32_t stamp;
        VertexPages<PackedVertex> vertices;  // opaque first, then cutout, then translucent (world_renderer_internal.hpp)
        int opaqueVertices;
        int cutoutVertices;
        int translucentVertices;
        std::uint32_t gen = 0;  // which request of this section made it
        bool lodFar = false, plain = false;
        bool leafInterior = false;
        unsigned leftOut = 0;   // (GpuSection::leftOut)
        bool failed = false;    // out of memory making it (the Wii): asked for again when the section is next in reach
        std::array<int, kFacingGroups> opaqueGroups{}, cutoutGroups{};
        std::uint64_t visibility = kVisibilityOpen;  // how the faces of the section connect (occlusion culling)
    };
    struct ChunkResult {
        ChunkPos pos;
        std::shared_ptr<Chunk> chunk;
    };

    void requestChunk(ChunkPos pos, float priority);
    void requestMeshes(ChunkPos pos);
    [[nodiscard]] bool neighborsLoaded(ChunkPos pos) const;
    [[nodiscard]] bool neighborsLit(ChunkPos pos) const;  // the chunk and the 8 around it have their light
    struct LightResult {
        ChunkPos pos;
        std::uint32_t stamp;
        std::shared_ptr<const ChunkLight> light;
    };
    void requestLight(ChunkPos pos, bool force);
    void requestLightJob(ChunkPos pos, std::uint32_t stamp, float bias);
    [[nodiscard]] std::function<void()> chunkJob(ChunkPos pos);
    // A worker's result into its list. The heap may be full just then (the Wii), and a lost result would leave its chunk waiting for good: a few
    // seconds of tries, the main thread freeing meanwhile.
    template <class List, class Result>
    void deliver(List& list, Result&& result) {
        for (int tries = 0; tries < 250; ++tries) {
            try {
                std::lock_guard<std::mutex> lock(resultsMutex_);
                list.push_back(std::move(result));  // (nothing is moved when it throws)
                return;
            } catch (const std::bad_alloc&) {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
    void applyLight(LightResult&& result);
    void requestSectionMesh(const SectionKey& key, float priority, bool rescored = false);  // (rescored: chunkScore may move it as the player turns)
    void requestSectionMeshJob(const SectionKey& key, std::uint32_t gen, float priority, bool rescored);
    void remeshAll();  // re-mesh every section on the GPU (after a change to smooth lighting or the leaves option)
    // Leaf level of detail: leaf faces hidden between two leaf blocks are only made within this many chunks of the player (a forest has
    // several times more of them than anything else, and from further than this they cannot be told apart). Sections that cross the
    // line are built again, with a margin so that walking along it does not build them over and over.
    // (FALCON_LOW_MEM: 1 and 1, on a TV's picture; at 6 a render distance of 3 made and drew them all. FALCON_LEAF_DETAIL=<chunks> sets it)
    int leafDetail_ = 6, leafDetailMargin_ = 2;
    int plainDetail_ = 0;  // farther than this many chunks sections are built plain (0: none are)
    [[nodiscard]] bool plainFor(const SectionKey& key) const;
    [[nodiscard]] bool leafLodFor(const SectionKey& key) const;
    void refreshLeafDetail();
    void acceptChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk);
    void uploadMesh(MeshResult&& result);
    void dropSections(ChunkPos pos);
    void dropSection(const SectionKey& key);
    // Drafts (FALCON_LOW_MEM; FALCON_DRAFTS=0 turns them off). A chunk is meshed once 9 x 9 terrains are made (its neighbours' decoration, light and mesh each
    // need a ring more). Until then what is already made of it is drawn: the bare ground, with a light guessed from its height. The finished chunk's meshes
    // take the draft's place one by one. Nothing but the mesher sees a draft: the chunk is not there for the game.
    struct Draft {
        std::shared_ptr<const Chunk> chunk;
        bool asked = false;  // (its meshes)
    };
    std::unordered_map<ChunkPos, Draft, ChunkPosHash> drafts_;
    bool draftsOn_ = false;
    void refreshDrafts(int pcx, int pcz, int renderDistance);
    void requestDraftMeshes(ChunkPos pos, Draft& draft);
    void dropDraft(ChunkPos pos);
    [[nodiscard]] const Chunk* chunkOrDraft(ChunkPos pos) const;
    void meshNow(const SectionKey& key);
    [[nodiscard]] std::uint32_t stampOf(const SectionKey& key) const;
    void destroySection(GpuSection& section);
    void measureGpu(bool begin);

    BlockModels& models_;
    TerrainGenerator generator_;
    std::shared_ptr<const worldgen::OverworldGenerator> overworld_;
    std::shared_ptr<WorldEdits> edits_;            // what the player changed (see setEdits)
    std::shared_ptr<const WorldPipeline> draftPipeline_;
    std::shared_ptr<const Decorator> decorator_;  // trees, plants and snow on the generated terrain (null without the generator)
    bool skylight_ = true;                        // false in the Nether
    std::function<void(Chunk&, int, int, const worldgen::ChunkExtras&)> decorate_;  // another dimension's decoration (see enterDimension)
    std::function<void(int, int, int, std::vector<BlockExtra>&)> blockExtras_;
    [[nodiscard]] SectionNeighborhood snapshot(int chunkX, int sectionIndex, int chunkZ) const;
    std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> makeChunk_;  // the whole chunk (see setChunkMaker)
    float envFogStart_ = 1.0e9f, envFogEnd_ = 2.0e9f;
    Level level_;
    bool chunksHeldBack_ = false;  // (missing chunks not asked for yet: too many jobs out; asked for in a later frame)

    ShaderProgram world_;
    ShaderProgram sky_;
    ShaderProgram lines_;
    ShaderProgram cracks_;
    std::vector<Texture2D> breakTextures_;
    Texture2D celestial_;  // the sun and the eight faces of the moon, one under another (each 32 x 32): the sky draws them from it
    Texture2D endSky_;     // environment/end_sky.png: the End's sky picture, drawn by the sky shader in the End
    Texture2D endFlash_;   // environment/celestial/end_flash.png: the End's flash
    gl::GLint crackViewProj_ = -1, crackTex_ = -1;
    gl::GLuint crackVao_ = 0, crackVbo_ = 0;
    gl::GLint uViewProj_ = -1, uOffset_ = -1, uFogColor_ = -1, uFogRange_ = -1, uAlphaCut_ = -1, uTex_ = -1, uGamma_ = -1;
    gl::GLint uFade_ = -1, uRgss_ = -1, uFogSky_ = -1, uFogGlow_ = -1, uFogSun_ = -1;
    gl::GLint uHeldLight_ = -1, uHeldOrigin_ = -1, uHeldOn_ = -1, uEnvFog_ = -1;
    bool underwater_ = false;
    std::array<float, 3> waterFogColor_{};
    float waterFogStart_ = 0.0f, waterFogEnd_ = 0.0f;
    // The carried light: levels of the 32 x 32 x 32 blocks around the player, as a 3D texture (see setCarriedLight).
    static constexpr int kHeldLightSize = 32;
    gl::GLuint heldLightTex_ = 0;
    std::vector<std::uint8_t> heldLightVolume_;
    int heldLightX_ = 0, heldLightY_ = 0, heldLightZ_ = 0;  // the block it shines from; the volume's corner is 16 blocks off in each axis
    int heldLightLevel_ = 0;
    unsigned heldLightEdits_ = 0;   // blockEdits_ when the volume was last made
    int heldLightAge_ = 0;          // frames since it was last made (chunks load and change around the player)
    unsigned blockEdits_ = 0;       // counts setBlock calls
    gl::GLint skyForward_ = -1, skyRight_ = -1, skyUp_ = -1, skyTan_ = -1, skyHorizon_ = -1, skyZenith_ = -1;
    gl::GLint skySunDir_ = -1, skyAngle_ = -1, skyStars_ = -1, skyGlow_ = -1, skyMoon_ = -1, skyCelestial_ = -1;
    gl::GLint skyEnd_ = -1, skyEndSky_ = -1, skyFlashX_ = -1, skyFlashZ_ = -1, skyFlash_ = -1, skyEndFlash_ = -1;
    daycycle::Sky skyState_;
    [[nodiscard]] bool lightmapSkyChanged() const;
    std::array<float, 7> lightmapSky_{};  // the sky factor and colour and the ambient light the light map picture was made for
    float darknessScale_ = 0.0f, darknessBlend_ = 0.0f, lightmapDarkness_ = 0.0f, bossDarkness_ = 0.0f, lightmapBoss_ = 0.0f;
    gl::GLint lineViewProj_ = -1;
    gl::GLuint indexBuffer_ = 0;
    gl::GLuint emptyVao_ = 0;
    // The shared vertex arena: one buffer and one vertex array for every section.
    gl::GLuint arenaVao_ = 0;
    gl::GLuint arenaBuffer_ = 0;
    gl::GLuint stagingBuffer_ = 0;  // new meshes are written here and copied into the arena by the GPU, so the CPU never waits for draws that use the arena
    std::size_t arenaCapacity_ = 0;  // vertices the buffer holds
    std::size_t arenaFloor_ = 0;     // (FALCON_LOW_MEM) the size made for the render distance before anything was loaded: never shrunk below
    std::chrono::steady_clock::time_point meshRetryAfter_{};
    std::chrono::steady_clock::time_point roomRetryAfter_{};  // when sections the full mesh buffer had no place for are tried again
    int cameraSection_ = 0;                                    // the section (up) the camera is in
    bool giveUpFarther(const SectionKey& key, std::uint32_t verts);
    void pauseRetries();  // (meshRetryAfter_: 2 s from now, unless a pause is running)
    std::vector<ChunkPos> lightRetry_;  // chunks whose light job ran out of memory: asked again after meshRetryAfter_  // (a mesh that ran out of memory: none made again before this)
    std::size_t arenaUsed_ = 0;      // bump pointer (vertices), including dead space
    std::size_t arenaDead_ = 0;      // freed vertices not yet reclaimed by a compaction
    void setupArenaVao();
    [[nodiscard]] std::uint32_t arenaAllocate(std::uint32_t verts, std::uint16_t& page);  // kNoArenaRoom when there was no memory for it
    static constexpr std::uint32_t kNoArenaRoom = ~std::uint32_t{0};
    void arenaFree(std::uint16_t page, std::uint32_t base, std::uint32_t verts);
    // (FALCON_LOW_MEM) The dead space of the arena, given out again as it is: packing the buffer moves up to 6 MB on the main thread, and
    // once it had filled up it did so for nearly every new mesh.
    FreeSpans arenaFree_;
    // (FALCON_LOW_MEM, one draw per section) Meshes that do not fit in the arena go into buffers of their own of 1 MB, not a bigger
    // arena: that needs the old and the new one at once, which the Wii's heap rarely has in one piece (in a cave, sections went undrawn).
    struct ArenaPage {
        gl::GLuint buffer = 0, vao = 0;
        std::uint32_t capacity = 0, used = 0, live = 0;
        FreeSpans free;
    };
    std::vector<ArenaPage> pages_;
    std::uint32_t packInPlace(std::uint16_t page);  // the live sections of a page (0: the arena) moved to its front, over the dead space; the vertices they take
    [[nodiscard]] std::uint32_t placeFor(std::uint32_t verts, std::uint16_t& page);
    bool makeHole(std::uint32_t verts, std::uint32_t most);
    bool newPage(std::uint32_t verts);
    void arenaGiveWay();
    void moveSection(GpuSection& s, std::uint16_t page, std::uint32_t at);
    [[nodiscard]] int distanceTo(const SectionKey& k) const;  // squared, in sections from the camera's (the nearer of two)
    void letSectionGo(const SectionKey key);
    std::uint16_t closing_ = 0;  // the page being emptied (as GpuSection::page), 0: none
    bool closingForRoom_ = false;  // memory is low: its sections may take a farther one's place; else they only go where there is room
    std::chrono::steady_clock::time_point noFoldUntil_{};  // (a page that could not be emptied into the others is left alone for a while)
    std::chrono::steady_clock::time_point noPageUntil_{};  // (no new page for 2 s after there was no memory for one, nor while memory is low)
    [[nodiscard]] gl::GLuint vaoOf(std::uint16_t page) const { return page == 0 ? arenaVao_ : pages_[page - 1].vao; }
    [[nodiscard]] gl::GLuint bufferOf(std::uint16_t page) const { return page == 0 ? arenaBuffer_ : pages_[page - 1].buffer; }
    void arenaCompact(std::size_t newCapacity = 0);  // 0: keep the size
    void arenaMaybeShrink();                          // gives the memory back when far fewer vertices are live than the buffer holds
    void arenaPresize(int renderDistance);  // (FALCON_LOW_MEM, while it is empty)
    std::size_t arenaWanted_ = 0;           // (the size it last tried for)
    bool arenaGrow(std::size_t needed);  // false when the memory for it is not there (FALCON_LOW_MEM: the Wii)
    gl::GLuint lineVao_ = 0;
    gl::GLuint lineVbo_ = 0;

    std::unordered_map<SectionKey, GpuSection, SectionKeyHash> sections_;
    std::unordered_set<SectionKey, SectionKeyHash> meshRequested_;  // asked for, or done (empty meshes included)
    std::unordered_set<SectionKey, SectionKeyHash> meshPending_;    // asked for and not yet back from the workers (main thread only)
    std::unordered_map<SectionKey, std::uint32_t, SectionKeyHash> meshGen_;  // latest mesh request of each section
    std::unordered_map<SectionKey, std::pair<std::uint32_t, std::chrono::steady_clock::time_point>, SectionKeyHash> editAsked_;  // edits not drawn yet (RenderStats::editsShown)
    void arenaTidy();
    std::unordered_map<SectionKey, std::uint32_t, SectionKeyHash> meshShown_;  // the request whose mesh is drawn: older results are dropped
    // What a section's waiting mesh job will mesh: one a section, replaced by a newer request. Each request was a job of its own with its own copy of the
    // blocks, and with the workers busy lighting (which goes first) edits piled up ~2000 of them, 8 MB, until the Wii's heap was full.
    struct MeshInput {
        SectionNeighborhood around;
        std::uint32_t stamp, gen;
    };
    struct MeshTicket {
        std::unique_ptr<MeshInput> input;  // (under meshTicketMutex_) null once a worker took it
        float priority = 0;
    };
    std::unordered_map<SectionKey, std::shared_ptr<MeshTicket>, SectionKeyHash> meshTickets_;  // (main thread; the jobs share the tickets)
    std::mutex meshTicketMutex_;
    std::unordered_set<ChunkPos, ChunkPosHash> chunkRequested_;
    std::unordered_set<ChunkPos, ChunkPosHash> lightRequested_;                // light job asked for, not applied yet
    std::unordered_set<ChunkPos, ChunkPosHash> lightLater_;   // a server's chunks too far to draw: lit (again) when the player comes near
    std::unordered_set<ChunkPos, ChunkPosHash> relightAgain_;  // edited while its light job waited: lit again when that job is back
    std::unordered_map<ChunkPos, std::uint32_t, ChunkPosHash> lightStamps_;     // latest light request of each chunk
    std::unordered_map<SectionKey, std::uint32_t, SectionKeyHash> editStamps_;
    int batchDepth_ = 0;
    bool remote_ = false;
    std::vector<ChunkPos> remoteForgets_;
    bool remoteForgetAll_ = false;
    struct PackedChunk {
        std::shared_ptr<const std::function<std::shared_ptr<Chunk>()>> unpack;
        std::uint32_t serial = 0;    // (tells the job's answer from one for a chunk since forgotten or sent again)
        bool asked = false;
        std::map<int, Block> edits;  // blocks changed since it was sent, by place in it
    };
    std::unordered_map<ChunkPos, PackedChunk, ChunkPosHash> packedChunks_;  // sent and not unpacked yet (main thread)
    std::uint32_t packedSerial_ = 0;
    struct UnpackedChunk {
        ChunkPos pos;
        std::uint32_t serial;
        std::shared_ptr<Chunk> chunk;
        bool noMemory;
    };
    std::vector<UnpackedChunk> unpackedChunks_;  // (resultsMutex_)
    void unpackNearChunks();
    // Changes near a chunk whose light is not there yet, or is being worked out: the light round them is brought up to date once it is.
    std::set<std::array<int, 3>> lateEdits_;
    bool lateEditsDue_ = false;
    // More changes at once than this are lit by the workers, whole chunks at a time. (A server's are lit in turns instead: a slow frame gathers
    // hundreds of a lobby's animated blocks, and working its chunks out from the start for them took the workers seconds.)
    [[nodiscard]] std::size_t maxBatchEdits() const { return remote_ ? 8192 : 256; }
    std::chrono::steady_clock::time_point litAt_{};  // when changes were last lit
    [[nodiscard]] bool litAround(const std::array<int, 3>& at) const;
    std::vector<SectionKey> batchTouched_;
    std::unordered_set<ChunkPos, ChunkPosHash> batchLight_;
    std::vector<std::array<int, 3>> batchEdits_;  // the blocks set in it
    std::vector<SectionKey> relit_;               // sections whose light an edit changed, nearest to it first: meshed by meshRelit

    mutable std::mutex resultsMutex_;
    std::vector<ChunkResult> chunkResults_;
    std::vector<LightResult> lightResults_;
    std::deque<MeshResult> meshResults_;

    // FALCON_LOW_MEM: a section two or more away in a direction keeps no quads that face that way: the camera cannot see them, and they were a
    // good third of the mesh memory. refreshFacing() makes it again when the camera comes within one (15 blocks before any can be seen).
    [[nodiscard]] unsigned facingHidden(const SectionKey& key, int sections) const;
    void refreshFacing(const Camera& camera);
    void dropFacing(GpuSection& section, unsigned directions);
    std::array<std::atomic<int>, 3> viewSection_{};  // the camera's section (x, y index, z), as last looked at
    std::atomic<bool> viewKnown_{false};
    std::atomic<int> playerChunkX_{0};
    std::atomic<int> playerChunkZ_{0};
    // Splitscreen: the second camera, in the same world.
    bool split_ = false;  // (there has been one: gridOwner_)
    int view_ = 0;
    std::atomic<bool> second_{false};  // there is one
    std::atomic<int> secondChunkX_{0}, secondChunkZ_{0};
    int lastSecondX_ = 1 << 30, lastSecondZ_ = 1 << 30, secondSection_ = 0;
    Camera secondCamera_;
    Frustum secondFrustum_{};
    std::array<std::atomic<int>, 3> secondView_{};  // (viewSection_ of it)
    // From the nearer of the two cameras' chunks (the player's, with one).
    [[nodiscard]] std::array<int, 2> fromNearest(int chunkX, int chunkZ) const {
        const std::array<int, 2> a = {chunkX - playerChunkX_.load(), chunkZ - playerChunkZ_.load()};
        if (!second_) return a;
        const std::array<int, 2> b = {chunkX - secondChunkX_.load(), chunkZ - secondChunkZ_.load()};
        const auto squared = [](const std::array<int, 2>& v) { return static_cast<long long>(v[0]) * v[0] + static_cast<long long>(v[1]) * v[1]; };
        return squared(a) <= squared(b) ? a : b;
    }
    // Which chunks are made first: the nearest, and of those at a distance the ones the player looks at or walks toward
    // (chunkScore). The focus is the look and the walk together, on the ground (x, z); main thread only.
    [[nodiscard]] float chunkScore(int chunkX, int chunkZ) const;
    void updateFocus(double playerX, double playerZ, bool moved);
    float focusX_ = 0.0f, focusZ_ = 0.0f;           // (0, 0): none yet (looking straight up or down, standing still)
    float scoredFocusX_ = 0.0f, scoredFocusZ_ = 0.0f;  // the focus the waiting jobs were scored with
    double lastPlayerX_ = 0.0, lastPlayerZ_ = 0.0;
    double walkX_ = 0.0, walkZ_ = 0.0;  // the recent movement on the ground (blocks a frame, smoothed)
    std::atomic<int> wantedRadius_{0};
    std::atomic<int> generating_{0};   // chunk jobs not finished
    std::atomic<int> meshing_{0};      // mesh jobs not finished
    std::atomic<int> lighting_{0};     // light jobs not finished
    enum Stage { kStageTerrain, kStageDecorate, kStageLight, kStageMesh, kStagePack, kStageCount };
    std::array<std::atomic<std::int64_t>, kStageCount> stageNanos_{};  // time the workers spent in each stage, and how many times
    std::array<std::atomic<long>, kStageCount> stageJobs_{};
    void addStageTime(Stage stage, std::chrono::steady_clock::time_point since) {
        stageNanos_[stage] += std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - since).count();
        ++stageJobs_[stage];
    }
    float brightness_ = 0.5f;
    bool smoothLighting_ = true;
    bool cutoutLeaves_ = true;
    gl::GLuint heldVao_ = 0, heldVbo_ = 0;
    struct KeptHeld {
        gl::GLuint vao = 0, vbo = 0;
        std::size_t quads = 0;
        unsigned used = 0;
    };
    std::map<std::tuple<std::uint32_t, int, int>, KeptHeld> keptHeld_;  // (by the model's number and the light; not by where its vertices are: a new model may take a dropped one's place)
    unsigned heldDraws_ = 0;
    void heldDrawState(const Matrix4f& mvp);
    int lastChunkX_ = 1 << 30;
    int lastChunkZ_ = 1 << 30;
    int lastRadius_ = -1;
    int readyCx_ = 1 << 30, readyCz_ = 1 << 30, readyFor_ = -1, readyRadius2_ = -1, readyAge_ = 0;  // (chunkCircleReady's last answer)
    // The zoom cone (setZoom). The request is the last call's; the sets are made from it when it changed (main thread) and read by the workers, who check a chunk against them
    // before they spend time on it.
    struct ZoomCone {
        double x = 0.0, z = 0.0;
        float dirX = 0.0f, dirZ = 1.0f, halfAngle = 0.0f;
        int reach = 0;
    };
    using ChunkSet = std::unordered_set<ChunkPos, ChunkPosHash>;
    ZoomCone zoomRequest_;
    int zoomReach_ = 0;                                   // the reach of the cone in force, in chunks: 0 when there is none
    std::array<int, 6> zoomKey_{-1, 0, 0, 0, 0, 0};       // what the sets were made for
    std::vector<std::pair<ChunkPos, int>> zoomOrder_;     // the chunks to generate, nearest first, with their squared distance (main thread)
    mutable std::mutex zoomMutex_;
    std::shared_ptr<const ChunkSet> zoomWanted_;          // the cone beyond the render distance: drawn
    std::shared_ptr<const ChunkSet> zoomGenerate_;        // and a ring of two chunks round it: generated, so that the light and the faces at the edges have their neighbours
    [[nodiscard]] bool inZoom(ChunkPos pos, bool generate) const;
    [[nodiscard]] bool drawable(int chunkX, int chunkZ) const;  // whether the chunk's sections are drawn (see the zoom)
    // The radius squared, in chunks, of the circle round the player's chunk in which every chunk has all its meshes (what is still missing: the drafts, the hole count). At most `radius`; -1 when the player's own chunk is not there. Remembered for a few frames.
    [[nodiscard]] int chunkCircleReady(int radius);
    [[nodiscard]] bool chunkMeshed(ChunkPos pos) const;
    bool refreshZoom(int playerChunkX, int playerChunkZ, int renderDistance);  // true when the cone changed
    std::size_t meshBytes_ = 0;
    std::size_t quadsTotal_ = 0;
    RenderStats stats_;

    gl::GLuint queries_[3] = {0, 0, 0};
    int queryWrite_ = 0;
    int queriesInFlight_ = 0;
    bool measuring_ = false;
    int statTick_ = 0;
    // Chunks that were let go of, kept compressed (a few KB each) for when the player comes back or raises the Render Distance.
    // FALCON_LOW_MEM: a console-sized budget (a 4 MB chunk cache, a 5 MB mesh buffer that grows in small steps, a 32-chunk occlusion grid).
    const bool lowMemory_ = std::getenv("FALCON_LOW_MEM") != nullptr;
    ChunkCache chunkCache_{(lowMemory_ ? 4u : 128u) * 1024u * 1024u};
    std::vector<VisibleSection> visible_;  // reused every frame
    std::array<double, 3> lastCameraPos_{};
    Frustum lastFrustum_{};
    std::vector<std::pair<ChunkPos, std::uint32_t>> visibleChunks_;  // by plainColumn: the chunk last drawn there, and in which frame (visibleStamp_)
    std::uint32_t visibleStamp_ = 0;
    double gpuMillis_ = 0.0;
    bool gpuTiming_ = false;

    // ---- Occlusion culling ------------------------------------------------------------------------------------------------------
    // Every section of the area around the player has a cell in a dense grid (x and z wrap, 128 chunks across, which is more than the
    // largest render distance and the spyglass need; 32 with FALCON_LOW_MEM, which caps the render distance at 12 and has no spyglass chunks) holding what the mesher said about how its six faces connect, and a pointer to its mesh when it
    // has one. Each frame the sections are walked from the camera's own outwards, through the faces that connect (a section that is
    // solid rock lets nothing pass), so a cave below the ground or a valley behind a hill is never drawn. A section that has not been
    // meshed yet counts as open, so nothing is ever hidden by something that is not known.
    const int gridSize_ = lowMemory_ ? 32 : 128;  // a power of two, wider than the loaded area (2 * streamRadius + 1)
    [[nodiscard]] std::size_t plainColumn(int chunkX, int chunkZ) const {
        return static_cast<std::size_t>(chunkZ & (gridSize_ - 1)) * static_cast<std::size_t>(gridSize_) + static_cast<std::size_t>(chunkX & (gridSize_ - 1));
    }
    [[nodiscard]] std::size_t gridIndex(int chunkX, int sectionY, int chunkZ) {
        std::size_t column = plainColumn(chunkX, chunkZ);
        if (split_) column = gridColumn(column * 2, ChunkPos{chunkX, chunkZ});
        return column * kSectionCount + static_cast<std::size_t>(sectionY);
    }
    // Two cameras far apart: chunks round the one and the other can fall on the same column of the wrapped grid (never two round the same one), so once
    // there has been a second one each column has two places, and gridOwner_ says whose each is. One whose chunk both cameras have left is taken over.
    std::vector<ChunkPos> gridOwner_;
    [[nodiscard]] std::size_t gridColumn(std::size_t first, ChunkPos pos) {
        if (gridOwner_[first] == pos) return first;
        if (gridOwner_[first + 1] == pos) return first + 1;
        return takeGridColumn(first, pos);
    }
    bool splitGrid();
    std::size_t takeGridColumn(std::size_t first, ChunkPos pos);
    std::vector<const GpuSection*> gridSection_;
    std::vector<std::uint64_t> gridVisibility_;
    std::vector<std::uint32_t> gridStamp_;  // the traversal that last reached each cell
    std::vector<std::uint8_t> gridIncoming_;   // faces a traversal entered the cell through (a set)
    std::vector<std::uint8_t> gridTravelled_;  // directions it has moved in to get there (a set): it never turns back on them
    std::uint32_t traversalStamp_ = 0;
    std::vector<std::uint32_t> gridReach_;  // FALCON_LOW_MEM: the reach walk that last got to each cell (0: none yet)
    std::uint32_t reachStamp_ = 0;
    int reachTick_ = 0;
    int facingTick_ = 0;
    int shownDistance_ = 0;  // (0: all there is)
    bool gridChanged_ = true;  // how some section's faces connect is not as at the last refreshReach
    int sameReach_ = 0;        // how many of them found nothing new since
    std::array<int, 3> reachFrom_{};
    std::unordered_set<SectionKey, SectionKeyHash> deferred_;  // meshed, but the mesh was let go: out of the camera's reach
    struct TraversalNode {
        std::uint32_t cell;  // index into the grid
        std::int32_t x, z;   // chunk
        std::int8_t y;       // section
        bool entry;          // the camera's own section: every face is open, and nothing led to it
    };
    std::vector<TraversalNode> traversal_;
    std::vector<const VisibleSection*> translucentOrder_;  // sections with see-through blocks, farthest first
    bool translucentPending_ = false;
    struct TranslucentState {  // the chunk shader's uniforms render() set, which the held items' draws change
        std::array<float, 3> fogColor{};
        std::array<float, 2> fogRange{}, envFog{};
        float heldOn = 0.0f;
    } translucentState_;
    std::size_t translucentBegin_ = 0;  // (multi-draw: where their commands start)
    bool useOcclusion_ = true;
    void setGrid(const SectionKey& key, const GpuSection* section, std::uint64_t visibility);
    // `frustum` null: walk every way from the camera, not only into the view, and collect nothing (the sections reached are in traversal_).
    void collectVisibleByTraversal(const Camera& camera, const Frustum* frustum, float reach);
    // FALCON_LOW_MEM: only sections the camera could see from where it is (looking any way) keep their mesh on the GPU. Every few frames a
    // walk from the camera marks what it reaches; a section not reached for a while gives its mesh back (how its faces connect is kept,
    // so the walk still knows it), and is meshed again when the walk reaches it. Buried caves and rock faces never cost mesh memory.
    void refreshReach(const Camera& camera, float reach);
    // The light round changed blocks, brought up to date here and now; false when that cannot be done (the workers light the chunks then).
    bool relight(const std::vector<std::array<int, 3>>& edits);
    void meshRelit();  // (once a frame)
    // meshNow, but in a server's world a section that keeps changing waits its turn, a few of those at a time: a lobby's animated blocks change every
    // tick, their light reaches the 27 sections round them, and made again each time they left no worker for the rest of the world.
    void meshChanged(const SectionKey& key);
    void meshChangedInTurn();  // (once a frame)
    std::unordered_map<SectionKey, std::chrono::steady_clock::time_point, SectionKeyHash> changedAt_;  // when each last changed
    std::vector<SectionKey> changedLater_;                                                             // those waiting, the longest first
    std::vector<SectionKey> changedNow_;                                                               // those being made
    std::chrono::steady_clock::time_point changedNext_{};
    [[nodiscard]] bool reachedRecently(const SectionKey& key);
    void collectVisibleByScan(const Camera& camera, const Frustum& frustum, float reach);

    // ---- Drawing the lists with a few calls (OpenGL 4.3) --------------------------------------------------------------------------
    // One command per run of quads of a section (the same runs the one-by-one way draws), and one section offset per command, which the
    // vertex shader gets as an instanced attribute (the command's base instance picks it). All three passes go into the two buffers
    // before the first of them is drawn.
    struct IndirectCommand {
        std::uint32_t count, instanceCount, firstIndex;
        std::int32_t baseVertex;
        std::uint32_t baseInstance;
    };
    bool useMultiDraw_ = false;
    gl::GLuint arenaVaoInstanced_ = 0;
    gl::GLuint commandBuffer_ = 0;
    gl::GLuint offsetBuffer_ = 0;
    std::size_t commandBufferCapacity_ = 0, offsetBufferCapacity_ = 0;  // bytes
    std::vector<IndirectCommand> commands_;
    std::vector<float> commandOffsets_;
    float fadeSeconds_ = 0.0f;
    bool improvedFog_ = false, sortTranslucent_ = false;
    int filtering_ = 0, anisotropy_ = 1, biomeBlend_ = 2;
    gl::GLuint sortedBuffer_ = 0;
    [[nodiscard]] static float secondsNow();
    [[nodiscard]] float fadeOf(const GpuSection& s, float now) const { return fadeSeconds_ <= 0.0f ? 1.0f : std::clamp((now - s.born) / fadeSeconds_, 0.0f, 1.0f); }
    gl::GLint uInstanced_ = -1;

    // ---- The light map as a 16 x 16 picture (sky light x block light), made again when the Brightness option changes ----------------
    gl::GLuint lightmapTex_ = 0;
    gl::GLint uLightmap_ = -1;
    float lightmapBrightness_ = -1.0f;
    Matrix4f lastViewProj_ = Matrix4f::identity();
    float lastFar_ = 256.0f;
    float cloudReach_ = 128.0f;
    void updateLightmap();

    // Last so the workers stop (and are joined) before anything above them is destroyed.
    PriorityPool pool_;
    // FALCON_LOW_MEM: the meshes have a thread of their own that runs before the one that makes chunks. Behind a chunk (a third of a second) a
    // changed block was not drawn, so such meshes were made on the main thread, 10 to 40 ms of a frame each.
    std::unique_ptr<PriorityPool> meshPool_;
    [[nodiscard]] PriorityPool& meshers() { return meshPool_ ? *meshPool_ : pool_; }
};

}  // namespace falcon
