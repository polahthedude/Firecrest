#pragma once

#include "falcon/world/chunk.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace falcon {

// This thread's big scratch buffer (at least `bytes`; what was in it may be gone): the light's two grids and the decoration's blocks take turns
// in it, 1.7 MB each before. Only for work that is done with it before anything else of the thread can ask.
[[nodiscard]] std::uint8_t* workerScratch(std::size_t bytes);

// Light levels 0..15 for every block of a chunk: sky light (from the open sky, straight down without loss, spreading
// sideways and down a level less per block) and block light (from torches, lava, glowstone ...). A section whose
// light is the same everywhere (open sky above the ground: 15, solid rock: 0) stores no array.
struct NibbleArray {
    std::array<std::uint8_t, 2048> data{};
    [[nodiscard]] int get(int index) const { return (data[static_cast<std::size_t>(index >> 1)] >> ((index & 1) * 4)) & 15; }
    void set(int index, int value) {
        std::uint8_t& b = data[static_cast<std::size_t>(index >> 1)];
        b = static_cast<std::uint8_t>((b & ~(15 << ((index & 1) * 4))) | (value << ((index & 1) * 4)));
    }
};

struct ChunkLight {
    std::array<std::shared_ptr<const NibbleArray>, kSectionCount> sky, block;  // null: every block is skyFill / blockFill
    std::array<std::uint8_t, kSectionCount> skyFill{}, blockFill{};

    // Chunk-local x, z (0..15) and a world height; outside the world there is full sky above and none below.
    [[nodiscard]] int skyAt(int x, int y, int z) const {
        if (y >= kMaxY) return 15;
        if (y < kMinY) return 0;
        const int s = sectionOf(y);
        const auto& a = sky[static_cast<std::size_t>(s)];
        return a ? a->get(SectionData::index(x, (y - kMinY) & 15, z)) : skyFill[static_cast<std::size_t>(s)];
    }
    [[nodiscard]] int blockAt(int x, int y, int z) const {
        if (y >= kMaxY || y < kMinY) return 0;
        const int s = sectionOf(y);
        const auto& a = block[static_cast<std::size_t>(s)];
        return a ? a->get(SectionData::index(x, (y - kMinY) & 15, z)) : blockFill[static_cast<std::size_t>(s)];
    }
    [[nodiscard]] std::size_t memoryBytes() const;
};

// What the light of a chunk depends on: its own sections and those of the 8 chunks around it (light reaches at most 15
// blocks), index (dx+1) + 3*(dz+1). Sections are immutable and shared, so this is a cheap snapshot for a worker thread.
struct LightInput {
    std::array<std::array<SectionPtr, kSectionCount>, 9> chunks;
    bool skylight = true;  // false in a dimension with no sky (the Nether): only the blocks give light
};

[[nodiscard]] LightInput snapshotLightInput(const Level& level, int chunkX, int chunkZ);

// The light of the middle chunk of `input`. Thread-safe (works in thread-local buffers).
[[nodiscard]] std::shared_ptr<const ChunkLight> computeChunkLight(const LightInput& input);

// After the blocks at `edits` (x, y, z) changed in `level`: brings the light round them up to date, in all the chunks it reaches, by
// working out only the cells it changes for (LightEngine's way: what came from the old block is taken out, then the light round the hole
// flows back in). The same light computeChunkLight gives. `remesh` gets the sections (chunk x, chunk z, section) whose faces read a
// changed cell. False, with nothing changed, when a chunk round an edit has no light yet. A bad_alloc leaves the light as it was.
[[nodiscard]] bool relightBlocks(Level& level, const std::vector<std::array<int, 3>>& edits, bool skylight, std::vector<std::array<int, 3>>& remesh);

// The faces light cannot cross because of a block's shape (LightEngine.shapeOccludes): where one of two neighbouring blocks uses its
// shape for light occlusion (slabs, stairs, snow layers, farmland, paths ...), light passes between them only if their two touching
// faces together leave part of the face open. A bottom slab's full underside keeps the light above it out of the room below; light
// still seeps sideways into the slab itself. Each face is 16 x 16 cells, in world axes: (z, y) for the east and west faces, (x, z) for
// up and down, (x, y) for south and north.
struct LightShapes {
    static constexpr std::uint16_t kUsesShape = 0x8000;  // in stateShape: the state uses its shape (useShapeForLightOcclusion)
    using FaceMask = std::array<std::uint64_t, 4>;
    std::vector<std::uint16_t> stateShape;      // state id -> index into faces, | kUsesShape
    std::vector<std::array<FaceMask, 6>> faces;  // by falcon::Face; [0] covers nothing
};
// Made from the block outlines when they are installed (world/block_outlines.cpp); null (the default): shapes are ignored and only
// each block's dampening counts. Main thread, before any light is computed.
void installLightShapes(std::shared_ptr<const LightShapes> shapes);

// Whether light treats the two the same (what they take off it, give off and close to it): a change from one to the other needs no new light
// (grass that spreads or dies, a leaf or a crop that only counts on).
[[nodiscard]] bool sameForLight(Block a, Block b);
// Whether an edit at (x, z) can change the light of the chunk dx, dz (-1 to 1) from its own: light goes 14 blocks, and what shines back in stands
// one further.
[[nodiscard]] constexpr bool lightReaches(int x, int z, int dx, int dz) {
    const auto far = [](int at, int d) { return d < 0 ? (at & 15) + 1 : d > 0 ? 16 - (at & 15) : 0; };
    return far(x, dx) + far(z, dz) <= 15;
}

// The light a player carries (a torch in the hand): `lightLevel` (1..15) shines from block (x, y, z) and spreads like block light - one
// level less per block, or more where the block it enters dims light (water, leaves), and not at all into solid blocks. Fills `volume`
// (size * size * size bytes, x fastest, then y, then z) with the level 0..15 of every block of the cube of `size` blocks whose middle
// block is (x, y, z). Uses the main thread's `level`; chunks that are not loaded count as air.
void computeCarriedLight(const Level& level, int x, int y, int z, int lightLevel, int size, std::vector<std::uint8_t>& volume);

}  // namespace falcon
