#include "falcon/world/chunk.hpp"
#include "falcon/util/thread_local.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace falcon {

void SectionData::copyRow(int x0, int y, int z, int count, Block* dst) const {
    if (packing == Packing::Uniform) {
        std::fill_n(dst, count, uniform);
        return;
    }
    const int base = index(x0, y, z);
    for (int i = 0; i < count; ++i) dst[i] = atIndex(base + i);
}

void SectionData::decode(Block* dst) const {
    if (packing == Packing::Uniform) {
        std::fill_n(dst, kSectionVolume, uniform);
        return;
    }
    const std::uint8_t* from = data.get();
    if (packing == Packing::Wide) {
        for (int i = 0; i < kSectionVolume; ++i, from += 2) dst[i] = static_cast<Block>(from[0] | (from[1] << 8));
        return;
    }
    const unsigned bits = packingBits(packing), mask = (1u << bits) - 1;
    const Block* const kinds = palette.data();
    unsigned held = 0, have = 0;
    for (int i = 0; i < kSectionVolume; ++i) {
        if (have < bits) held |= static_cast<unsigned>(*from++) << have, have += 8;
        dst[i] = kinds[held & mask];
        held >>= bits, have -= bits;
    }
}

std::size_t SectionData::memoryBytes() const {
    return sizeof(SectionData) + palette.capacity() * sizeof(Block) + packingBytes(packing);
}

void SectionBuilder::fillLayers(int y0, int y1, Block b) {
    for (int y = std::max(y0, 0); y < std::min(y1, kSectionSize); ++y) {
        std::fill_n(blocks_.begin() + y * 256, 256, b);
    }
}

void SectionBuilder::load(const SectionPtr& section) {
    if (!section) {
        blocks_.fill(Block::Air);
        return;
    }
    section->decode(blocks_.data());
}

SectionPtr SectionBuilder::build() const {
    const Block first = blocks_[0];
    if (std::all_of(blocks_.begin(), blocks_.end(), [first](Block b) { return b == first; })) {
        return first == Block::Air ? nullptr : uniformSection(first);
    }
    // The distinct blocks, in order of first appearance. A bitmap over all 65536 ids would be faster but this runs
    // once per non-uniform section, and the palette stops growing at 257 entries.
    auto section = std::make_shared<SectionData>();
    std::array<std::uint16_t, 65536>* lookup = nullptr;
    FALCON_THREAD_LOCAL(table, std::array<std::uint16_t, 65536>);
    lookup = &table;
    std::vector<Block> palette;
    bool overflow = false;
    {
        // 0xFFFF marks "not in the palette"; the table is cleaned up again below.
        FALCON_THREAD_LOCAL(initialised, bool);
        if (!initialised) {
            table.fill(0xFFFF);
            initialised = true;
        }
        for (const Block b : blocks_) {
            std::uint16_t& slot = (*lookup)[stateId(b)];
            if (slot == 0xFFFF) {
                if (palette.size() >= 256) {
                    overflow = true;
                    break;
                }
                slot = static_cast<std::uint16_t>(palette.size());
                palette.push_back(b);
            }
        }
        if (overflow) {
            for (const Block b : palette) (*lookup)[stateId(b)] = 0xFFFF;
            // Rare: every block's own id is stored.
            for (const Block b : blocks_) (*lookup)[stateId(b)] = 0xFFFF;
            section->packing = Packing::Wide;
            section->data = std::make_unique<std::uint8_t[]>(8192);
            for (int i = 0; i < kSectionVolume; ++i) {
                const std::uint16_t id = stateId(blocks_[static_cast<std::size_t>(i)]);
                section->data[static_cast<std::size_t>(i) * 2] = static_cast<std::uint8_t>(id & 0xFF);
                section->data[static_cast<std::size_t>(i) * 2 + 1] = static_cast<std::uint8_t>(id >> 8);
            }
            return section;
        }
        section->packing = packingFor(palette.size());
        const unsigned bits = packingBits(section->packing);
        section->data = std::make_unique<std::uint8_t[]>(packingBytes(section->packing));
        std::uint8_t* to = section->data.get();
        unsigned held = 0, have = 0;
        for (const Block b : blocks_) {
            held |= static_cast<unsigned>((*lookup)[stateId(b)]) << have;
            for (have += bits; have >= 8; have -= 8, held >>= 8) *to++ = static_cast<std::uint8_t>(held);
        }
        for (const Block b : palette) (*lookup)[stateId(b)] = 0xFFFF;
    }
    section->uniform = palette.front();
    section->palette = std::move(palette);
    return section;
}

SectionPtr uniformSection(Block b) {
    if (b == Block::Air) return nullptr;
    // One shared object per block state.
    static std::mutex mutex;
    static std::unordered_map<std::uint16_t, SectionPtr> shared;
    std::lock_guard<std::mutex> lock(mutex);
    SectionPtr& slot = shared[stateId(b)];
    if (!slot) {
        auto s = std::make_shared<SectionData>();
        s->uniform = b;
        slot = s;
    }
    return slot;
}

SectionPtr sectionWithBlock(const SectionPtr& section, int x, int y, int z, Block b) {
    // A kind of block the section has, or has room for: a copy with one entry changed, without unpacking and packing the 4096. (A kind that is gone
    // keeps its palette entry until the palette is full: then the section is packed anew, below.)
    if (section && section->packing != Packing::Uniform && section->packing != Packing::Wide) {
        const unsigned bits = packingBits(section->packing);
        const std::size_t bytes = packingBytes(section->packing), room = std::size_t{1} << bits;
        const auto kind = static_cast<std::size_t>(std::find(section->palette.begin(), section->palette.end(), b) - section->palette.begin());
        if (kind < room) {
            auto copy = std::make_shared<SectionData>();
            copy->uniform = section->uniform;
            copy->packing = section->packing;
            copy->palette = section->palette;
            if (kind == copy->palette.size()) copy->palette.push_back(b);
            copy->data.reset(new std::uint8_t[bytes]);
            std::uint8_t* data = copy->data.get();
            std::memcpy(data, section->data.get(), bytes);
            const unsigned bit = static_cast<unsigned>(SectionData::index(x, y, z)) * bits, shift = bit & 7;
            const auto mask = static_cast<unsigned>(room - 1), value = static_cast<unsigned>(kind);
            data[bit >> 3] = static_cast<std::uint8_t>((data[bit >> 3] & ~(mask << shift)) | (value << shift));
            if (shift + bits > 8) data[(bit >> 3) + 1] = static_cast<std::uint8_t>((data[(bit >> 3) + 1] & ~(mask >> (8 - shift))) | (value >> (8 - shift)));
            bool oneKind = std::memcmp(data, data + bits, bytes - bits) == 0;  // (8 blocks are `bits` bytes)
            for (unsigned i = 1; oneKind && i < 8; ++i) oneKind = packedKind(data, i, bits) == packedKind(data, 0, bits);
            if (!oneKind) return copy;  // (else it is kept as a uniform section, or as none for air)
        }
    }
    SectionBuilder builder;
    builder.load(section);
    builder.set(x, y, z, b);
    return builder.build();
}

Block Chunk::at(int x, int y, int z) const {
    if (y < kMinY || y >= kMaxY) return Block::Air;
    const SectionPtr& s = sections[static_cast<std::size_t>(sectionOf(y))];
    return s ? s->at(x, (y - kMinY) & 15, z) : Block::Air;
}

std::size_t Chunk::memoryBytes() const {
    std::size_t bytes = sizeof(Chunk);
    for (const SectionPtr& s : sections) {
        if (s && !s->isUniform()) bytes += s->memoryBytes();  // uniform sections are shared
    }
    return bytes;
}

Chunk* Level::chunk(ChunkPos pos) {
    const auto it = chunks_.find(pos);
    return it == chunks_.end() ? nullptr : it->second.get();
}

const Chunk* Level::chunk(ChunkPos pos) const {
    const auto it = chunks_.find(pos);
    return it == chunks_.end() ? nullptr : it->second.get();
}

bool Level::isLoaded(int blockX, int blockZ) const { return chunk({chunkOf(blockX), chunkOf(blockZ)}) != nullptr; }

Block Level::block(int x, int y, int z) const {
    const Chunk* c = chunk({chunkOf(x), chunkOf(z)});
    return c != nullptr ? c->at(x & 15, y, z & 15) : Block::Air;
}

bool Level::setBlock(int x, int y, int z, Block b) {
    if (y < kMinY || y >= kMaxY) return false;
    Chunk* c = chunk({chunkOf(x), chunkOf(z)});
    if (c == nullptr) return false;
    SectionPtr& s = c->sections[static_cast<std::size_t>(sectionOf(y))];
    s = sectionWithBlock(s, x & 15, (y - kMinY) & 15, z & 15, b);
    return true;
}

std::size_t Level::memoryBytes() const {
    std::size_t bytes = 0;
    for (const auto& [pos, c] : chunks_) bytes += c->memoryBytes();
    return bytes;
}

}  // namespace falcon
