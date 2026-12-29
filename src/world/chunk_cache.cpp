#include "falcon/util/thread_local.hpp"
#include "falcon/world/chunk_cache.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>

namespace falcon {

namespace {

constexpr unsigned char kFormat = 1;

void put16(std::vector<unsigned char>& out, unsigned v) {
    out.push_back(static_cast<unsigned char>(v & 0xFF));
    out.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
}

struct Reader {
    const unsigned char* p;
    const unsigned char* end;
    bool bad = false;
    unsigned u8() {
        if (p >= end) { bad = true; return 0; }
        return *p++;
    }
    unsigned u16() {
        const unsigned lo = u8();
        return lo | (u8() << 8);
    }
    void bytes(unsigned char* dst, std::size_t n) {
        if (static_cast<std::size_t>(end - p) < n) { bad = true; return; }
        std::memcpy(dst, p, n);
        p += n;
    }
};

// The bytes, with what came before in the last 64 KB written as "copy `length` from `distance` back". No entropy coding, so it is quick: deflate (stb's) took
// 12 % of the worker's time while walking on Ty's Wii (2026-12-22), and as much again to come back.
// A step: a byte with the count of plain bytes (high half) and the copy's length - 4 (low half), each going on in more bytes from 15; the plain bytes; the
// distance (2 bytes, 0: the end, no copy).
void putCount(std::vector<unsigned char>& out, std::size_t n) {
    if (n < 15) return;
    for (n -= 15; n >= 255; n -= 255) out.push_back(255);
    out.push_back(static_cast<unsigned char>(n));
}

void squeeze(const std::vector<unsigned char>& in, std::vector<unsigned char>& out) {
    constexpr int kBits = 12;
    std::vector<std::uint32_t> seen(std::size_t{1} << kBits, 0);  // where these four bytes were last (+ 1)
    const auto four = [&](std::size_t at) {
        std::uint32_t v;
        std::memcpy(&v, &in[at], 4);
        return v;
    };
    std::size_t plain = 0, at = 0;
    const auto step = [&](std::size_t length, std::size_t distance) {
        const std::size_t count = at - plain, extra = length == 0 ? 0 : length - 4;
        out.push_back(static_cast<unsigned char>(std::min<std::size_t>(count, 15) << 4 | std::min<std::size_t>(extra, 15)));
        putCount(out, count);
        out.insert(out.end(), in.begin() + static_cast<std::ptrdiff_t>(plain), in.begin() + static_cast<std::ptrdiff_t>(at));
        put16(out, static_cast<unsigned>(distance));
        if (length != 0) putCount(out, extra);
    };
    while (at + 4 <= in.size()) {
        const std::uint32_t v = four(at);
        std::uint32_t& slot = seen[(v * 2654435761u) >> (32 - kBits)];
        const std::size_t before = slot;
        slot = static_cast<std::uint32_t>(at + 1);
        if (before == 0 || at + 1 - before > 0xFFFF || four(before - 1) != v) {
            at += 1 + ((at - plain) >> 6);  // (faster through what does not repeat)
            continue;
        }
        const std::size_t from = before - 1;
        std::size_t length = 4;
        while (at + length < in.size() && in[from + length] == in[at + length]) ++length;
        step(length, at - from);
        at += length;
        plain = at;
    }
    at = in.size();
    step(0, 0);
}

// False: not something squeeze() made of `size` bytes.
bool unsqueeze(const unsigned char* p, const unsigned char* end, std::size_t size, std::vector<unsigned char>& out) {
    out.resize(size);
    std::size_t at = 0;
    const auto more = [&](std::size_t n) {
        if (n < 15) return n;
        unsigned char b = 255;
        while (b == 255 && p < end) n += b = *p++;
        return n;
    };
    while (p < end) {
        const unsigned char token = *p++;
        const std::size_t count = more(token >> 4);
        if (count > static_cast<std::size_t>(end - p) || count > size - at) return false;
        if (count != 0) std::memcpy(&out[at], p, count);
        at += count, p += count;
        if (end - p < 2) return false;
        const std::size_t distance = p[0] | static_cast<std::size_t>(p[1]) << 8;
        p += 2;
        if (distance == 0) return at == size && p == end;
        const std::size_t length = more(token & 15) + 4;
        if (distance > at || length > size - at) return false;
        if (distance >= length) std::memcpy(&out[at], &out[at - distance], length);
        else if (distance == 1) std::memset(&out[at], out[at - 1], length);
        else for (std::size_t i = 0; i < length; ++i) out[at + i] = out[at + i - distance];
        at += length;
    }
    return false;
}

}  // namespace

std::vector<unsigned char> ChunkCache::compress(const Chunk& chunk) {
    // Raw form: for each section its kind (0 air, then the Packing + 1), and what it needs; then whether there are biomes, and them.
    FALCON_THREAD_LOCAL(raw, std::vector<unsigned char>);  // (kept: up to 60 KB in one piece for every chunk left behind, which a full Wii heap did not have)
    raw.clear();
    raw.reserve(16 * 1024);
    raw.push_back(kFormat);
    for (const SectionPtr& s : chunk.sections) {
        if (!s) {
            raw.push_back(0);
            continue;
        }
        raw.push_back(static_cast<unsigned char>(static_cast<int>(s->packing) + 1));
        switch (s->packing) {
            case Packing::Uniform: put16(raw, static_cast<unsigned>(s->uniform)); break;
            case Packing::Bits1:
            case Packing::Bits2:
            case Packing::Bits3:
            case Packing::Bits4:
            case Packing::Bits5:
            case Packing::Bits6:
            case Packing::Byte: {
                put16(raw, static_cast<unsigned>(s->palette.size()));
                for (const Block b : s->palette) put16(raw, static_cast<unsigned>(b));
                const std::size_t n = packingBytes(s->packing);
                raw.insert(raw.end(), s->data.get(), s->data.get() + n);
                break;
            }
            case Packing::Wide: raw.insert(raw.end(), s->data.get(), s->data.get() + 8192); break;
        }
    }
    raw.push_back(chunk.biomes ? 1 : 0);
    if (chunk.biomes) raw.insert(raw.end(), chunk.biomes->ids.begin(), chunk.biomes->ids.end());

    std::vector<unsigned char> out;
    out.reserve(raw.size() / 3);
    out.push_back(0xD6);  // squeezed
    put16(out, static_cast<unsigned>(raw.size() & 0xFFFF));
    put16(out, static_cast<unsigned>(raw.size() >> 16));
    squeeze(raw, out);
    return out;
}

std::shared_ptr<Chunk> ChunkCache::decompress(const std::vector<unsigned char>& bytes) {
    std::vector<unsigned char> raw;
    if (bytes.size() <= 5 || bytes[0] != 0xD6) return nullptr;
    const std::size_t size = bytes[1] | std::size_t{bytes[2]} << 8 | std::size_t{bytes[3]} << 16 | std::size_t{bytes[4]} << 24;
    if (size > 1u << 20 || !unsqueeze(bytes.data() + 5, bytes.data() + bytes.size(), size, raw)) return nullptr;  // (a chunk is 200 KB at the most)
    Reader r{raw.data(), raw.data() + raw.size()};
    if (r.u8() != kFormat) return nullptr;
    auto chunk = std::make_shared<Chunk>();
    for (SectionPtr& slot : chunk->sections) {
        const unsigned kind = r.u8();
        if (kind == 0) continue;
        auto s = std::make_shared<SectionData>();
        s->packing = static_cast<Packing>(kind - 1);
        switch (s->packing) {
            case Packing::Uniform: s->uniform = static_cast<Block>(r.u16()); break;
            case Packing::Bits1:
            case Packing::Bits2:
            case Packing::Bits3:
            case Packing::Bits4:
            case Packing::Bits5:
            case Packing::Bits6:
            case Packing::Byte: {
                const unsigned count = r.u16();
                s->palette.resize(count);
                for (unsigned i = 0; i < count; ++i) s->palette[i] = static_cast<Block>(r.u16());
                const std::size_t n = packingBytes(s->packing);
                s->data = std::make_unique<std::uint8_t[]>(n);
                r.bytes(s->data.get(), n);
                break;
            }
            case Packing::Wide:
                s->data = std::make_unique<std::uint8_t[]>(8192);
                r.bytes(s->data.get(), 8192);
                break;
            default: return nullptr;
        }
        slot = std::move(s);
    }
    if (r.u8() == 1) {
        auto grid = std::make_shared<BiomeGrid>();
        r.bytes(grid->ids.data(), grid->ids.size());
        chunk->biomes = std::move(grid);
    }
    return r.bad ? nullptr : chunk;
}

void ChunkCache::hold(ChunkPos pos, std::shared_ptr<Chunk> chunk) {
    std::lock_guard<std::mutex> lock(mutex_);
    Entry& e = entries_[pos];
    packedBytes_ -= e.packedSize;
    e.packed.clear();
    e.packedSize = 0;
    e.held = std::move(chunk);
}

void ChunkCache::pack(ChunkPos pos) {
    std::shared_ptr<Chunk> chunk;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(pos);
        if (it == entries_.end() || !it->second.held) return;  // taken back (or forgotten) before its turn came
        chunk = it->second.held;
    }
    Entry made;
    try {
        const std::vector<unsigned char> bytes = compress(*chunk);  // the slow part, outside the lock
        made.packedSize = bytes.size();
        made.packed.reserve((bytes.size() + 1023) / 1024);
        for (std::size_t at = 0; at < bytes.size(); at += 1024) {
            made.packed.push_back(std::make_unique<std::array<unsigned char, 1024>>());
            std::memcpy(made.packed.back()->data(), bytes.data() + at, std::min<std::size_t>(1024, bytes.size() - at));
        }
    } catch (const std::bad_alloc&) {  // (the Wii's heap is full: let go whole, which is what the heap needs; made again, with the player's edits, if they come back)
        std::lock_guard<std::mutex> lock(mutex_);
        if (const auto it = entries_.find(pos); it != entries_.end() && it->second.held == chunk) entries_.erase(it);
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = entries_.find(pos);
    if (it == entries_.end() || it->second.held != chunk) return;  // changed meanwhile
    packedBytes_ += made.packedSize;
    it->second = std::move(made);  // (and lets the whole one go)
}

std::shared_ptr<Chunk> ChunkCache::take(ChunkPos pos) {
    Entry e;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = entries_.find(pos);
        if (it == entries_.end()) return nullptr;
        e = std::move(it->second);
        packedBytes_ -= e.packedSize;
        entries_.erase(it);
    }
    if (e.held) {
        auto chunk = std::make_shared<Chunk>();
        chunk->sections = e.held->sections;
        chunk->biomes = e.held->biomes;
        return chunk;  // (no light: it is made again)
    }
    std::vector<unsigned char> bytes(e.packedSize);
    for (std::size_t at = 0; at < bytes.size(); at += 1024) std::memcpy(bytes.data() + at, e.packed[at / 1024]->data(), std::min<std::size_t>(1024, bytes.size() - at));
    return decompress(bytes);
}

bool ChunkCache::contains(ChunkPos pos) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.contains(pos);
}

void ChunkCache::trim(ChunkPos center, ChunkPos other) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (packedBytes_ <= budget_) return;
    std::vector<std::pair<long long, ChunkPos>> order;
    order.reserve(entries_.size());
    for (const auto& [pos, e] : entries_) {
        if (e.held) continue;  // not packed yet: leave it, it is on its way
        const long long dx = pos.x - center.x, dz = pos.z - center.z;
        const long long ox = pos.x - other.x, oz = pos.z - other.z;
        order.push_back({std::min(dx * dx + dz * dz, ox * ox + oz * oz), pos});
    }
    std::sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });  // furthest first
    for (const auto& [d2, pos] : order) {
        if (packedBytes_ <= budget_) break;
        const auto it = entries_.find(pos);
        packedBytes_ -= it->second.packedSize;
        entries_.erase(it);
    }
}

void ChunkCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    packedBytes_ = 0;
}

std::size_t ChunkCache::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::size_t ChunkCache::packedBytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packedBytes_;
}

void ChunkCache::setBudget(std::size_t bytes) {
    std::lock_guard<std::mutex> lock(mutex_);
    budget_ = bytes;
}

}  // namespace falcon
