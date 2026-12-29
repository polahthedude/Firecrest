#pragma once

#include "falcon/util/packed_key_hash.hpp"
#include "falcon/world/block_registry.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace falcon {

// The shape of the world: columns of 16x16 blocks, 384 blocks tall (y from -64 to 319), cut into 24
// sections of 16x16x16.
inline constexpr int kSectionSize = 16;
inline constexpr int kSectionVolume = 16 * 16 * 16;
inline constexpr int kMinY = -64;
inline constexpr int kWorldHeight = 384;
inline constexpr int kMaxY = kMinY + kWorldHeight;  // exclusive
inline constexpr int kSectionCount = kWorldHeight / kSectionSize;

// How a section's blocks are stored. Most of the world is solid rock or air (Uniform: one value, no array), and
// a section rarely holds more than a few kinds of block, so the rest keep a palette and 1 to 6 or 8 bits per block, as few as the
// kinds need (raw terrain: 1 or 2, a finished chunk: 3 to 5); only a section with more than 256 kinds stores the 16-bit ids themselves.
enum class Packing : std::uint8_t { Uniform = 0, Bits1 = 1, Bits2 = 2, Bits3 = 3, Bits4 = 4, Bits5 = 5, Bits6 = 6, Byte = 8, Wide = 16 };  // (the bits of a block)
[[nodiscard]] constexpr unsigned packingBits(Packing p) { return static_cast<unsigned>(p); }
[[nodiscard]] constexpr std::size_t packingBytes(Packing p) { return packingBits(p) * 512u; }
[[nodiscard]] constexpr Packing packingFor(std::size_t kinds) {  // (2 to 256)
    const auto bits = static_cast<unsigned>(std::bit_width(kinds - 1));
    return static_cast<Packing>(bits > 6 ? 8 : bits);
}
// Entry i of a section's data at `bits` (1 to 8) a block; the first is in the lowest bits, and one may lie across two bytes.
[[nodiscard]] inline unsigned packedKind(const std::uint8_t* data, unsigned i, unsigned bits) {
    const unsigned bit = i * bits, shift = bit & 7;
    unsigned v = static_cast<unsigned>(data[bit >> 3]) >> shift;
    if (shift + bits > 8) v |= static_cast<unsigned>(data[(bit >> 3) + 1]) << (8 - shift);
    return v & ((1u << bits) - 1);
}

// One 16x16x16 piece of a chunk. Sections are never changed once they are shared: an edit builds a new one
// (sectionWithBlock), so another thread meshing the old one never sees a change.
struct SectionData {
    Block uniform = Block::Air;
    Packing packing = Packing::Uniform;
    std::vector<Block> palette;             // (not Uniform, not Wide): index -> block
    std::unique_ptr<std::uint8_t[]> data;   // packingBytes(packing): packedKind; Wide: little-endian 16-bit ids
    mutable std::uint8_t large = 0;         // (CollisionShapes::anyLarge, main thread: the table asked, times 2, + 1 when a kind here is large; 0 not looked at yet)
    mutable std::uint8_t ticking = 0;       // (BlockPhysics::randomTicks, main thread: 1 no kind here takes random ticks, 2 one does; 0 not looked at yet)

    [[nodiscard]] static constexpr int index(int x, int y, int z) { return (y << 8) | (z << 4) | x; }
    [[nodiscard]] Block at(int x, int y, int z) const { return atIndex(index(x, y, z)); }
    [[nodiscard]] Block atIndex(int i) const {
        if (packing == Packing::Uniform) return uniform;
        if (packing != Packing::Wide) return palette[packedKind(data.get(), static_cast<unsigned>(i), packingBits(packing))];
        const std::size_t o = static_cast<std::size_t>(i) * 2;
        return static_cast<Block>(data[o] | (data[o + 1] << 8));
    }
    [[nodiscard]] bool isUniform() const { return packing == Packing::Uniform; }
    // `count` blocks of one row (fixed y and z), starting at x0, into dst.
    void copyRow(int x0, int y, int z, int count, Block* dst) const;
    // All 4096 blocks, in index() order.
    void decode(Block* dst) const;
    // Every block's place in the palette, 4096 bytes (not Uniform, not Wide).
    void decodeKinds(std::uint8_t* dst) const;
    [[nodiscard]] std::size_t memoryBytes() const;
};
using SectionPtr = std::shared_ptr<const SectionData>;  // null means all air

// Builds a section block by block; build() stores it compactly.
class SectionBuilder {
public:
    SectionBuilder() { blocks_.fill(Block::Air); }
    void set(int x, int y, int z, Block b) { blocks_[static_cast<std::size_t>(SectionData::index(x, y, z))] = b; }
    [[nodiscard]] Block get(int x, int y, int z) const { return blocks_[static_cast<std::size_t>(SectionData::index(x, y, z))]; }
    void fill(Block b) { blocks_.fill(b); }
    // y0..y1 (exclusive) of every column set to `b`.
    void fillLayers(int y0, int y1, Block b);
    // Replaces the contents with those of `section` (null: all air).
    void load(const SectionPtr& section);
    [[nodiscard]] SectionPtr build() const;  // null for an all-air section
    [[nodiscard]] std::array<Block, kSectionVolume>& raw() { return blocks_; }

private:
    std::array<Block, kSectionVolume> blocks_;
};

[[nodiscard]] SectionPtr uniformSection(Block b);  // shared, so a solid-stone section costs nothing
// A copy of `section` with one block replaced (compacted again if it became uniform).
[[nodiscard]] SectionPtr sectionWithBlock(const SectionPtr& section, int x, int y, int z, Block b);

struct ChunkLight;  // world/light.hpp

// The biome of every 4x4x4 cell of a chunk (4 x 96 x 4, one byte each; ids belong to the world generator's BiomeRegistry),
// kept so tints can follow the biomes. Index ((qz * 4 + qx) * 96 + qyIndex), the generator's own layout.
struct BiomeGrid {
    static constexpr int kQuartsY = 96;
    static constexpr int kMinQuartY = -16;
    std::array<std::uint8_t, 4 * 4 * kQuartsY> ids{};
    // Chunk-local block x, z (0..15) and world block y (clamped to the world).
    [[nodiscard]] std::uint8_t at(int x, int y, int z) const {
        int qy = (y >> 2) - kMinQuartY;
        qy = qy < 0 ? 0 : (qy >= kQuartsY ? kQuartsY - 1 : qy);
        return ids[static_cast<std::size_t>(((z >> 2) * 4 + (x >> 2)) * kQuartsY + qy)];
    }
};

// A column of 24 sections.
struct Chunk {
    std::array<SectionPtr, kSectionCount> sections;
    std::shared_ptr<const BiomeGrid> biomes;  // null for chunks that have no biome data (Superflat)
    std::shared_ptr<const ChunkLight> light;  // null until the light engine has done this chunk
    std::shared_ptr<const ChunkLight> sentLight;  // the light a server sent with the chunk, until it becomes `light` (WorldRenderer::requestLight)
    [[nodiscard]] Block at(int x, int y, int z) const {  // x, z in 0..15, y a world height
        if (y < kMinY || y >= kMaxY) return Block::Air;
        const SectionPtr& s = sections[static_cast<std::size_t>((y - kMinY) >> 4)];
        return s ? s->at(x, (y - kMinY) & 15, z) : Block::Air;
    }
    [[nodiscard]] std::size_t memoryBytes() const;
    // One above the column's highest block that is not Air (kMinY when it has none): where a search down from the sky starts. Looked for once and
    // kept until Level::setBlock changes the column. For chunks of a Level, on the main thread: whoever fills `sections` itself does not ask.
    [[nodiscard]] int top(int x, int z) const;

private:
    friend class Level;
    struct Tops {  // (height - kMinY + 1; 0: not looked for yet. A copy starts without any: its sections may be changed next)
        std::array<std::uint16_t, 256> at{};
        Tops() = default;
        Tops(const Tops&) {}
        Tops& operator=(const Tops&) { return at.fill(0), *this; }
    };
    mutable Tops tops_;
};

struct ChunkPos {
    int x = 0;
    int z = 0;
    bool operator==(const ChunkPos&) const = default;
};
struct ChunkPosHash {
    std::size_t operator()(const ChunkPos& p) const {
        return PackedKeyHash()((static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) << 32) | static_cast<std::uint32_t>(p.z));
    }
};

// The chunks that are loaded. Only the main thread touches it; other threads work on SectionPtr snapshots.
class Level {
public:
    void putChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk) { recent_.clear(), chunks_[pos] = std::move(chunk); }
    void removeChunk(ChunkPos pos) { recent_.clear(), chunks_.erase(pos); }
    [[nodiscard]] Chunk* chunk(ChunkPos pos) { return find(pos); }
    [[nodiscard]] const Chunk* chunk(ChunkPos pos) const { return find(pos); }
    [[nodiscard]] std::shared_ptr<const Chunk> chunkShared(ChunkPos pos) const {
        const auto it = chunks_.find(pos);
        return it != chunks_.end() ? it->second : nullptr;
    }
    [[nodiscard]] bool isLoaded(int blockX, int blockZ) const { return find({blockX >> 4, blockZ >> 4}) != nullptr; }
    // Air above and below the world and where nothing is loaded.
    [[nodiscard]] Block block(int x, int y, int z) const {
        const Chunk* c = find({x >> 4, z >> 4});
        return c != nullptr ? c->at(x & 15, y, z & 15) : Block::Air;
    }
    // False if the block is outside the world or its chunk is not loaded.
    bool setBlock(int x, int y, int z, Block b);
    [[nodiscard]] const std::unordered_map<ChunkPos, std::shared_ptr<Chunk>, ChunkPosHash>& chunks() const { return chunks_; }
    [[nodiscard]] std::size_t memoryBytes() const;
    // found(x, y, z, block) for every block of the box (its corners included) that wanted(block) says yes to, in order of y, z, x within a
    // section. A section whose palette has none of them is passed over: looking for something rare costs a few tests a section.
    template <class Wanted, class Found>
    void find(int x0, int y0, int z0, int x1, int y1, int z1, const Wanted& wanted, const Found& found) const {
        y0 = y0 < kMinY ? kMinY : y0, y1 = y1 >= kMaxY ? kMaxY - 1 : y1;
        if (y0 > y1) return;
        for (int cz = z0 >> 4; cz <= z1 >> 4; ++cz) {
            for (int cx = x0 >> 4; cx <= x1 >> 4; ++cx) {
                const Chunk* c = chunk({cx, cz});
                if (c == nullptr) continue;
                for (int s = (y0 - kMinY) >> 4; s <= (y1 - kMinY) >> 4; ++s) {
                    const SectionPtr& section = c->sections[static_cast<std::size_t>(s)];
                    if (!section) continue;
                    bool any = section->packing == Packing::Wide || (section->isUniform() && wanted(section->uniform));
                    for (std::size_t i = 0; !any && !section->isUniform() && i < section->palette.size(); ++i) any = wanted(section->palette[i]);
                    if (!any) continue;
                    const int bx = cx * 16, by = kMinY + s * 16, bz = cz * 16;
                    for (int y = y0 > by ? y0 : by; y <= y1 && y < by + 16; ++y)
                        for (int z = z0 > bz ? z0 : bz; z <= z1 && z < bz + 16; ++z)
                            for (int x = x0 > bx ? x0 : bx; x <= x1 && x < bx + 16; ++x)
                                if (const Block b = section->at(x - bx, y - by, z - bz); wanted(b)) found(x, y, z, b);
                }
            }
        }
    }

private:
    // The chunks found last, by the low bits of their place: a mob asks for the same one dozens of times a tick. A copy starts without any.
    struct Recent {
        struct Entry {
            ChunkPos pos;
            Chunk* chunk = nullptr;
        };
        std::array<Entry, 256> at{};  // (16 x 16: all that is loaded at a console's render distances has a place of its own)
        Recent() = default;
        Recent(const Recent&) {}
        Recent(Recent&& o) noexcept { o.clear(); }
        Recent& operator=(const Recent&) { return clear(), *this; }
        Recent& operator=(Recent&& o) noexcept { return clear(), o.clear(), *this; }
        void clear() { at.fill({}); }
    };
    [[nodiscard]] Chunk* find(ChunkPos pos) const {
        const Recent::Entry& e = recent_.at[static_cast<std::size_t>((pos.x & 15) | (pos.z & 15) << 4)];
        return e.chunk != nullptr && e.pos == pos ? e.chunk : lookUp(pos);
    }
    [[nodiscard]] Chunk* lookUp(ChunkPos pos) const;

    std::unordered_map<ChunkPos, std::shared_ptr<Chunk>, ChunkPosHash> chunks_;
    mutable Recent recent_;
};

// Floor division by 16 (so -1 is chunk -1, not 0).
[[nodiscard]] constexpr int chunkOf(int blockCoordinate) { return blockCoordinate >> 4; }
[[nodiscard]] constexpr int sectionOf(int y) { return (y - kMinY) >> 4; }

}  // namespace falcon
