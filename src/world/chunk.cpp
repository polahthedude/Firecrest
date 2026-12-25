#include "falcon/world/chunk.hpp"
#include "falcon/util/thread_local.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>

namespace falcon {

namespace {

// A whole row, 16 blocks of `Bits` each, which starts at a whole byte at every packing.
// `of`: what to write for a kind.
template <unsigned Bits, typename T, typename Of>
void unpackRow(const std::uint8_t* from, const Of& of, T* dst) {
    constexpr unsigned kMask = (1u << Bits) - 1, kEach = Bits <= 4 ? 8 : 4;  // (as many at a time as four bytes hold)
    for (unsigned at = 0; at < 16; at += kEach, dst += kEach) {
        const std::uint8_t* const p = from + (at * Bits >> 3);
        const unsigned shift = at * Bits & 7;
        unsigned held = 0;
        for (unsigned i = 0; i < (shift + kEach * Bits + 7) / 8; ++i) held |= static_cast<unsigned>(p[i]) << (8 * i);
        held >>= shift;
        for (unsigned i = 0; i < kEach; ++i) dst[i] = of(held >> (i * Bits) & kMask);
    }
}

// The other way: 4096 kinds (a byte each) to `Bits` a block.
template <unsigned Bits>
void packKinds(const std::uint8_t* kinds, std::uint8_t* to) {
    constexpr unsigned kEach = Bits <= 4 ? 8 : 4, kBytes = kEach * Bits / 8;  // (5 bits: four are no whole bytes, so those go the plain way)
    static_assert(kEach * Bits % 8 == 0);
    for (int at = 0; at < kSectionVolume; at += static_cast<int>(kEach), kinds += kEach) {
        unsigned held = 0;
        for (unsigned i = 0; i < kEach; ++i) held |= static_cast<unsigned>(kinds[i]) << (i * Bits);
        for (unsigned i = 0; i < kBytes; ++i) *to++ = static_cast<std::uint8_t>(held >> (8 * i));
    }
}

}  // namespace

void SectionData::copyRow(int x0, int y, int z, int count, Block* dst) const {
    if (packing == Packing::Uniform) {
        std::fill_n(dst, count, uniform);
        return;
    }
    const int base = index(x0, y, z);
    if (packing == Packing::Wide) {
        for (int i = 0; i < count; ++i) dst[i] = atIndex(base + i);
        return;
    }
    if (count == 16 && x0 == 0) {
        const std::uint8_t* const row = data.get() + static_cast<std::size_t>(base >> 3) * packingBits(packing);
        const auto of = [kinds = palette.data()](unsigned kind) { return kinds[kind]; };
        switch (packing) {
            case Packing::Bits1: return unpackRow<1>(row, of, dst);
            case Packing::Bits2: return unpackRow<2>(row, of, dst);
            case Packing::Bits3: return unpackRow<3>(row, of, dst);
            case Packing::Bits4: return unpackRow<4>(row, of, dst);
            case Packing::Bits5: return unpackRow<5>(row, of, dst);
            case Packing::Bits6: return unpackRow<6>(row, of, dst);
            default: break;
        }
    }
    // (read on through the bits as decode does, not each entry's place worked out anew)
    const unsigned bits = packingBits(packing), mask = (1u << bits) - 1, start = static_cast<unsigned>(base) * bits;
    const std::uint8_t* from = data.get() + (start >> 3);
    const Block* const kinds = palette.data();
    unsigned held = 0, have = 0;
    if ((start & 7) != 0) held = static_cast<unsigned>(*from++) >> (start & 7), have = 8 - (start & 7);
    for (int i = 0; i < count; ++i) {
        if (have < bits) held |= static_cast<unsigned>(*from++) << have, have += 8;
        dst[i] = kinds[held & mask];
        held >>= bits, have -= bits;
    }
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
    for (int y = 0; y < 16; ++y) {
        for (int z = 0; z < 16; ++z, dst += 16) copyRow(0, y, z, 16, dst);
    }
}

void SectionData::decodeKinds(std::uint8_t* dst) const {
    const unsigned bits = packingBits(packing);
    if (packing == Packing::Byte) {
        std::memcpy(dst, data.get(), kSectionVolume);
        return;
    }
    const auto of = [](unsigned kind) { return static_cast<std::uint8_t>(kind); };
    const auto rows = [&]<unsigned Bits>() {
        for (int at = 0; at < kSectionVolume; at += 16) unpackRow<Bits>(data.get() + static_cast<std::size_t>(at >> 3) * Bits, of, dst + at);
    };
    switch (bits) {
        case 1: return rows.operator()<1>();
        case 2: return rows.operator()<2>();
        case 3: return rows.operator()<3>();
        case 4: return rows.operator()<4>();
        case 5: return rows.operator()<5>();
        case 6: return rows.operator()<6>();
        default: break;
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
    FALCON_THREAD_LOCAL(kinds, std::array<std::uint8_t, static_cast<std::size_t>(kSectionVolume)>);
    {
        // 0xFFFF marks "not in the palette"; the table is cleaned up again below.
        FALCON_THREAD_LOCAL(initialised, bool);
        if (!initialised) {
            table.fill(0xFFFF);
            initialised = true;
        }
        Block last = first;  // (mostly the one before again)
        std::uint8_t kind = 0;
        for (std::size_t i = 0; i < blocks_.size(); ++i) {
            const Block b = blocks_[i];
            if (b == last && i != 0) {
                kinds[i] = kind;
                continue;
            }
            std::uint16_t& slot = (*lookup)[stateId(b)];
            if (slot == 0xFFFF) {
                if (palette.size() >= 256) {
                    overflow = true;
                    break;
                }
                slot = static_cast<std::uint16_t>(palette.size());
                palette.push_back(b);
            }
            last = b;
            kinds[i] = kind = static_cast<std::uint8_t>(slot);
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
        section->data = std::make_unique<std::uint8_t[]>(packingBytes(section->packing));
        std::uint8_t* to = section->data.get();
        switch (section->packing) {
            case Packing::Bits1: packKinds<1>(kinds.data(), to); break;
            case Packing::Bits2: packKinds<2>(kinds.data(), to); break;
            case Packing::Bits3: packKinds<3>(kinds.data(), to); break;
            case Packing::Bits4: packKinds<4>(kinds.data(), to); break;
            case Packing::Bits6: packKinds<6>(kinds.data(), to); break;
            case Packing::Byte: std::copy(kinds.begin(), kinds.end(), to); break;
            default: {
                const unsigned bits = packingBits(section->packing);
                unsigned held = 0, have = 0;
                for (const std::uint8_t k : kinds) {
                    held |= static_cast<unsigned>(k) << have;
                    for (have += bits; have >= 8; have -= 8, held >>= 8) *to++ = static_cast<std::uint8_t>(held);
                }
            }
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

std::size_t Chunk::memoryBytes() const {
    std::size_t bytes = sizeof(Chunk);
    for (const SectionPtr& s : sections) {
        if (s && !s->isUniform()) bytes += s->memoryBytes();  // uniform sections are shared
    }
    return bytes;
}

int Chunk::top(int x, int z) const {
    std::uint16_t& kept = tops_.at[static_cast<std::size_t>(z << 4 | x)];
    if (kept != 0) return kMinY + kept - 1;
    int found = kMinY;
    for (int s = kSectionCount - 1; s >= 0 && found == kMinY; --s) {
        const SectionPtr& section = sections[static_cast<std::size_t>(s)];
        if (!section || (section->isUniform() && section->uniform == Block::Air)) continue;
        for (int y = 15; y >= 0 && found == kMinY; --y)
            if (section->at(x, y, z) != Block::Air) found = kMinY + s * 16 + y + 1;
    }
    kept = static_cast<std::uint16_t>(found - kMinY + 1);
    return found;
}

Chunk* Level::lookUp(ChunkPos pos) const {
    Recent::Entry& e = recent_.at[static_cast<std::size_t>((pos.x & 15) | (pos.z & 15) << 4)];
    const auto it = chunks_.find(pos);
    if (it == chunks_.end()) return nullptr;
    e = {pos, it->second.get()};
    return e.chunk;
}

bool Level::setBlock(int x, int y, int z, Block b) {
    if (y < kMinY || y >= kMaxY) return false;
    Chunk* c = chunk({chunkOf(x), chunkOf(z)});
    if (c == nullptr) return false;
    SectionPtr& s = c->sections[static_cast<std::size_t>(sectionOf(y))];
    s = sectionWithBlock(s, x & 15, (y - kMinY) & 15, z & 15, b);
    c->tops_.at[static_cast<std::size_t>((z & 15) << 4 | (x & 15))] = 0;
    return true;
}

std::size_t Level::memoryBytes() const {
    std::size_t bytes = 0;
    for (const auto& [pos, c] : chunks_) bytes += c->memoryBytes();
    return bytes;
}

}  // namespace falcon
