#include "falcon/world/light.hpp"
#include "falcon/util/thread_local.hpp"

#include "falcon/world/block_render.hpp"  // (Face)

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {
namespace {

// The working volume: the middle chunk and the 8 around it, 48 x 48 columns of 384 cells (the world's height), column-major so a
// column is contiguous (sky light is filled and searched down columns). (Columns of 512 made the y a mask, at 1.5 MB more a thread.)
constexpr int kSpan = 48;
constexpr int kColumns = kSpan * kSpan;
constexpr int kStride = kSectionCount * 16;
constexpr std::uint8_t kShapeUses = 0x80, kShapeSet = 0x7F;  // a cell's packed shape: uses it for light, which face set
constexpr std::size_t kCells = static_cast<std::size_t>(kColumns) * kStride;
static_assert(kCells <= (1u << 24), "Scratch::emitters keeps a cell in 24 bits");

struct ColumnTables {
    std::array<std::uint8_t, kColumns> x{}, z{};
    ColumnTables() {
        for (int c = 0; c < kColumns; ++c) {
            x[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(c % kSpan);
            z[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(c / kSpan);
        }
    }
};
const ColumnTables kTables;

std::shared_ptr<const LightShapes> g_lightShapes;

// ponytail: a cell's shape is one byte, which holds 128 face sets (the game has 57); past that, light ignores shapes: widen
// Scratch::shape back to 16 bits if a version ever gets there.
std::shared_ptr<const LightShapes> usableShapes() {
    return g_lightShapes && g_lightShapes->faces.size() <= kShapeSet + 1u ? g_lightShapes : nullptr;
}
std::uint8_t packedShape(const LightShapes* shapes, Block b) {
    const std::size_t id = stateId(b);
    if (shapes == nullptr || id >= shapes->stateShape.size()) return 0;
    const std::uint16_t v = shapes->stateShape[id];
    return static_cast<std::uint8_t>((v & kShapeSet) | ((v & LightShapes::kUsesShape) != 0 ? kShapeUses : 0));
}
// LightEngine.shapeOccludes: the face the light leaves by (of shape a) and the neighbour's face it enters by (of b) cover the whole face together.
bool shapesOcclude(const LightShapes& shapes, std::uint8_t a, std::uint8_t b, int exitFace) {
    if (((a | b) & kShapeUses) == 0) return false;
    const LightShapes::FaceMask& fa = shapes.faces[a & kShapeSet][static_cast<std::size_t>(exitFace)];
    const LightShapes::FaceMask& fb = shapes.faces[b & kShapeSet][static_cast<std::size_t>(exitFace ^ 1)];  // (the opposite Face)
    for (std::size_t k = 0; k < 4; ++k) {
        if ((fa[k] | fb[k]) != ~std::uint64_t{0}) return false;
    }
    return true;
}

// First in, first out, in pages that are used again (a deque makes and frees one every 128 cells, under the heap's lock).
class CellQueue {
public:
    [[nodiscard]] bool empty() const { return head_ == tail_ && first_ == last_; }
    void push_back(std::uint32_t cell) {
        if (tail_ == kPage) {
            if (++last_ == pages_.size()) pages_.push_back(std::make_unique<Page>());
            tail_ = 0;
        }
        (*pages_[last_])[tail_++] = cell;
    }
    std::uint32_t pop() {
        if (head_ == kPage) {
            // (the page read to its end goes behind the last one)
            std::rotate(pages_.begin(), pages_.begin() + 1, pages_.end());
            --last_;
            head_ = 0;
        }
        return (*pages_[first_])[head_++];
    }
    void clear() {
        head_ = tail_ = 0;
        last_ = 0;
        if (pages_.size() > kKept) pages_.resize(kKept);  // (a lava sea's worth is not held for good)
    }

private:
    static constexpr std::size_t kPage = 1024, kKept = 8;
    using Page = std::array<std::uint32_t, kPage>;
    std::vector<std::unique_ptr<Page>> pages_ = [] {
        std::vector<std::unique_ptr<Page>> v;
        v.push_back(std::make_unique<Page>());
        return v;
    }();
    std::size_t head_ = 0, tail_ = 0, last_ = 0;
    static constexpr std::size_t first_ = 0;
};

struct Scratch {
    // (The grids are workerScratch's: a cell's light level (low four bits: the sky light, then the block light once the sky's is packed) and what it
    // takes off light passing through (high four bits), then every cell's shape, packed (kShapeUses | face set), when shapes are installed.)
    std::vector<std::int16_t> top;  // per column: y index of the highest cell that blocks any light, -1 if none
    // (deques: they grow in small blocks. Next to the Nether's lava sea a chunk has tens of thousands of emitters, and a list of them in one
    // block wanted more than the Wii's heap had in one piece: the chunk never got its light, and the world never finished loading.)
    CellQueue queue;
    std::deque<std::uint32_t> emitters;  // cell | emission << 24 (a cell index fits in 20 bits)
    std::vector<Block> decoded;
    Scratch() : top(kColumns), decoded(kSectionVolume) {}
};

// Spreads light from the cells in `queue` (already holding their level in `level`). `skyMode`: the sky rule that full
// light goes straight down through clear blocks without losing a level.
// `shape`/`shapes`: the cells' face shapes (null: none installed), so light does not cross the faces two shapes close between them.
void flood(std::uint8_t* level, CellQueue& queue, bool skyMode,
           const std::uint8_t* shape, const LightShapes* shapes) {
    while (!queue.empty()) {
        const std::uint32_t idx = queue.pop();
        const int l = level[idx] & 15;
        if (l <= 1) continue;
        const std::uint32_t col = idx / kStride;
        const int y = static_cast<int>(idx - col * kStride);
        const int cx = kTables.x[col], cz = kTables.z[col];
        const std::uint8_t from = shape != nullptr ? shape[idx] : std::uint8_t{0};
        const auto visit = [&](std::uint32_t n, bool down, int exitFace) {
            const int o = level[n] >> 4;
            if (o >= 15) return;
            if (shape != nullptr && shapesOcclude(*shapes, from, shape[n], exitFace)) return;
            const int next = (skyMode && down && l == 15) ? 15 - o : l - std::max(1, o);
            if (next > (level[n] & 15)) {
                level[n] = static_cast<std::uint8_t>((level[n] & 0xF0) | next);
                queue.push_back(n);
            }
        };
        if (y > 0) visit(idx - 1, true, kDown);
        if (y < kSectionCount * 16 - 1) visit(idx + 1, false, kUp);
        if (cx > 0) visit(idx - kStride, false, kWest);
        if (cx < kSpan - 1) visit(idx + kStride, false, kEast);
        if (cz > 0) visit(idx - kSpan * kStride, false, kNorth);
        if (cz < kSpan - 1) visit(idx + kSpan * kStride, false, kSouth);
    }
    queue.clear();
}

std::shared_ptr<const NibbleArray> pack(const std::uint8_t* level, int chunkX0, int chunkZ0, int sy, std::uint8_t& fill) {
    int lo = 15, hi = 0;
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const std::size_t base = (static_cast<std::size_t>(chunkZ0 + z) * kSpan + static_cast<std::size_t>(chunkX0 + x)) * kStride + static_cast<std::size_t>(sy) * 16;
            for (int y = 0; y < 16; ++y) {
                const int v = level[base + static_cast<std::size_t>(y)] & 15;
                lo = std::min(lo, v);
                hi = std::max(hi, v);
            }
        }
    }
    if (lo == hi) {
        fill = static_cast<std::uint8_t>(lo);
        return nullptr;
    }
    auto a = std::make_shared<NibbleArray>();
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const std::size_t base = (static_cast<std::size_t>(chunkZ0 + z) * kSpan + static_cast<std::size_t>(chunkX0 + x)) * kStride + static_cast<std::size_t>(sy) * 16;
            for (int y = 0; y < 16; ++y) a->set(SectionData::index(x, y, z), level[base + static_cast<std::size_t>(y)] & 15);
        }
    }
    return a;
}

}  // namespace

void installLightShapes(std::shared_ptr<const LightShapes> shapes) { g_lightShapes = std::move(shapes); }

std::size_t ChunkLight::memoryBytes() const {
    std::size_t bytes = sizeof(ChunkLight);
    for (int s = 0; s < kSectionCount; ++s) {
        if (sky[static_cast<std::size_t>(s)]) bytes += sizeof(NibbleArray);
        if (block[static_cast<std::size_t>(s)]) bytes += sizeof(NibbleArray);
    }
    return bytes;
}

LightInput snapshotLightInput(const Level& level, int chunkX, int chunkZ) {
    LightInput in;
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const Chunk* c = level.chunk({chunkX + dx, chunkZ + dz});
            if (c != nullptr) in.chunks[static_cast<std::size_t>((dx + 1) + 3 * (dz + 1))] = c->sections;
        }
    }
    return in;
}

namespace {
std::shared_ptr<const ChunkLight> lightWith(Scratch& s, const LightInput& input);
}

std::uint8_t* workerScratch(std::size_t bytes) {
    FALCON_THREAD_LOCAL(scratch, std::vector<std::uint8_t>);
    if (scratch.size() < bytes) {
        std::vector<std::uint8_t>().swap(scratch);  // (the smaller one goes first)
        scratch.resize(bytes);
    }
    return scratch.data();
}

std::shared_ptr<const ChunkLight> computeChunkLight(const LightInput& input) {
    FALCON_THREAD_LOCAL(scratch, Scratch);
    return lightWith(scratch, input);
}

namespace {
std::shared_ptr<const ChunkLight> lightWith(Scratch& s, const LightInput& input) {
    const BlockRegistry& registry = blockRegistry();
    // (the light's two grids: kCells of levels, then as many shapes. Locals: a write through a byte pointer could change a member)
    std::uint8_t* const level = workerScratch(std::size_t{2} * kCells);
    std::fill_n(level, kCells, std::uint8_t{0});
    s.emitters.clear();
    const std::shared_ptr<const LightShapes> shapes = usableShapes();  // (kept alive for this chunk)
    std::uint8_t* shape = nullptr;
    if (shapes) {
        shape = level + kCells;
        std::fill_n(shape, kCells, std::uint8_t{0});
    }
    const auto shapeOf = [&](Block b) { return packedShape(shapes.get(), b); };

    // 1. What blocks light, and what gives it off.
    for (int cz = 0; cz < 3; ++cz) {
        for (int cx = 0; cx < 3; ++cx) {
            const auto& sections = input.chunks[static_cast<std::size_t>(cx + 3 * cz)];
            for (int sy = 0; sy < kSectionCount; ++sy) {
                const SectionPtr& sec = sections[static_cast<std::size_t>(sy)];
                if (!sec) continue;  // air: no opacity, no emission
                const auto cellIndex = [&](int x, int y, int z) {
                    return (static_cast<std::size_t>(cz * 16 + z) * kSpan + static_cast<std::size_t>(cx * 16 + x)) * kStride + static_cast<std::size_t>(sy) * 16 + static_cast<std::size_t>(y);
                };
                if (sec->isUniform()) {
                    const StateInfo& info = registry.state(sec->uniform);
                    const std::uint8_t sh = shapeOf(sec->uniform);
                    if (info.dampening == 0 && info.emission == 0 && sh == 0) continue;
                    for (int z = 0; z < 16; ++z) {
                        for (int x = 0; x < 16; ++x) {
                            for (int y = 0; y < 16; ++y) {
                                const std::size_t i = cellIndex(x, y, z);
                                level[i] = static_cast<std::uint8_t>(info.dampening << 4);
                                if (shape != nullptr) shape[i] = sh;
                                if (info.emission > 0) s.emitters.push_back(static_cast<std::uint32_t>(i) | static_cast<std::uint32_t>(info.emission) << 24);
                            }
                        }
                    }
                    continue;
                }
                if (sec->packing != Packing::Wide) {  // (looked up once for each kind of block in the section, not for each block)
                    struct Kind {
                        std::uint8_t level, shape, emission;
                    };
                    std::array<Kind, 256> kinds{};
                    bool any = false;
                    for (std::size_t k = 0; k < sec->palette.size(); ++k) {
                        const StateInfo& info = registry.state(sec->palette[k]);
                        kinds[k] = {static_cast<std::uint8_t>(info.dampening << 4), shapeOf(sec->palette[k]), info.emission};
                        any = any || kinds[k].level != 0 || kinds[k].shape != 0 || kinds[k].emission != 0;
                    }
                    if (!any) continue;
                    // All alike and dark (stone, its ores, dirt): no need to look at the blocks. Half of what is under the ground.
                    const bool alike = std::all_of(kinds.begin(), kinds.begin() + static_cast<std::ptrdiff_t>(sec->palette.size()), [&](const Kind& k) {
                        return k.level == kinds[0].level && k.shape == kinds[0].shape && k.emission == 0;
                    });
                    if (alike) {
                        for (int column = 0; column < 256; ++column) {
                            const std::size_t base = cellIndex(column & 15, 0, column >> 4);
                            std::memset(&level[base], kinds[0].level, 16);
                            if (shape != nullptr && kinds[0].shape != 0) std::memset(&shape[base], kinds[0].shape, 16);
                        }
                        continue;
                    }
                    auto* const unpacked = reinterpret_cast<std::uint8_t*>(s.decoded.data());
                    sec->decodeKinds(unpacked);
                    const auto known = static_cast<std::ptrdiff_t>(sec->palette.size());
                    if (std::all_of(kinds.begin(), kinds.begin() + known, [&](const Kind& k) { return k.emission == 0 && (k.shape == 0 || shape == nullptr); })) {
                        // Nothing but how dark each block is (most sections): four cells are written at once.
                        std::array<std::uint8_t, 256> dark{};
                        for (std::size_t k = 0; k < sec->palette.size(); ++k) dark[k] = kinds[k].level;
                        for (int column = 0; column < 256; ++column) {
                            const std::uint8_t* from = unpacked + column;
                            std::uint8_t* to = &level[cellIndex(column & 15, 0, column >> 4)];
                            for (int y = 0; y < 16; y += 4, from += 1024, to += 4) {
                                const std::uint32_t a = dark[from[0]], b = dark[from[256]], c = dark[from[512]], d = dark[from[768]];
                                const std::uint32_t four = std::endian::native == std::endian::big ? a << 24 | b << 16 | c << 8 | d : d << 24 | c << 16 | b << 8 | a;
                                std::memcpy(to, &four, 4);
                            }
                        }
                        continue;
                    }
                    for (int column = 0; column < 256; ++column) {
                        const std::size_t base = cellIndex(column & 15, 0, column >> 4);
                        for (int y = 0; y < 16; ++y) {
                            const auto i = static_cast<std::size_t>(y << 8 | column);
                            const Kind& kind = kinds[unpacked[i]];
                            const std::size_t at = base + static_cast<std::size_t>(y);
                            level[at] = kind.level;
                            if (shape != nullptr) shape[at] = kind.shape;
                            if (kind.emission > 0) s.emitters.push_back(static_cast<std::uint32_t>(at) | static_cast<std::uint32_t>(kind.emission) << 24);
                        }
                    }
                    continue;
                }
                sec->decode(s.decoded.data());
                Block last = Block::Air;
                std::uint8_t damp = 0, emit = 0;
                std::uint8_t sh = 0;
                bool haveLast = false;
                for (int i = 0; i < kSectionVolume; ++i) {
                    const Block b = s.decoded[static_cast<std::size_t>(i)];
                    if (!haveLast || b != last) {
                        const StateInfo& info = registry.state(b);
                        damp = info.dampening;
                        emit = info.emission;
                        sh = shapeOf(b);
                        last = b;
                        haveLast = true;
                    }
                    if (damp == 0 && emit == 0 && sh == 0) continue;
                    const std::size_t at = cellIndex(i & 15, i >> 8, (i >> 4) & 15);
                    level[at] = static_cast<std::uint8_t>(damp << 4);
                    if (shape != nullptr) shape[at] = sh;
                    if (emit > 0) s.emitters.push_back(static_cast<std::uint32_t>(at) | static_cast<std::uint32_t>(emit) << 24);
                }
            }
        }
    }

    // 2. Sky light: full above the highest light-blocking cell of each column, then flooded into the shadows.
    for (int col = 0; col < kColumns && input.skylight; ++col) {
        const std::size_t base = static_cast<std::size_t>(col) * kStride;
        int top = kSectionCount * 16 - 1;
        // (a cell that uses its shape stops the straight fill too: whether light gets past it is the flood's to say, face by face)
        while (top >= 0 && (level[base + static_cast<std::size_t>(top)] >> 4) == 0 &&
               (shape == nullptr || (shape[base + static_cast<std::size_t>(top)] & kShapeUses) == 0)) {
            --top;
        }
        s.top[static_cast<std::size_t>(col)] = static_cast<std::int16_t>(top);
        std::memset(&level[base + static_cast<std::size_t>(top + 1)], 15, static_cast<std::size_t>(kSectionCount * 16 - 1 - top));
    }
    s.queue.clear();
    for (int col = 0; col < kColumns && input.skylight; ++col) {
        const int cx = kTables.x[static_cast<std::size_t>(col)], cz = kTables.z[static_cast<std::size_t>(col)];
        const int top = s.top[static_cast<std::size_t>(col)];
        const std::uint32_t base = static_cast<std::uint32_t>(col) * kStride;
        if (top >= 0 && top + 1 < kSectionCount * 16 && (level[base + static_cast<std::size_t>(top)] >> 4) < 15) s.queue.push_back(base + static_cast<std::uint32_t>(top + 1));
        // Light spills sideways into the columns whose top is higher: from this column's lit cells next to them.
        int highest = top;
        if (cx > 0) highest = std::max<int>(highest, s.top[static_cast<std::size_t>(col - 1)]);
        if (cx < kSpan - 1) highest = std::max<int>(highest, s.top[static_cast<std::size_t>(col + 1)]);
        if (cz > 0) highest = std::max<int>(highest, s.top[static_cast<std::size_t>(col - kSpan)]);
        if (cz < kSpan - 1) highest = std::max<int>(highest, s.top[static_cast<std::size_t>(col + kSpan)]);
        for (int y = top + 1; y <= highest && y < kSectionCount * 16; ++y) s.queue.push_back(base + static_cast<std::uint32_t>(y));
    }
    if (input.skylight) flood(level, s.queue, true, shape, shapes.get());

    // The middle chunk's part of the sky light, before its buffer takes the block light.
    auto light = std::make_shared<ChunkLight>();
    for (int sy = 0; sy < kSectionCount; ++sy) light->sky[static_cast<std::size_t>(sy)] = pack(level, 16, 16, sy, light->skyFill[static_cast<std::size_t>(sy)]);

    // 3. Block light from the emitters.
    static_assert(kCells % 8 == 0);
    for (std::size_t i = 0; i < kCells; i += 8) {  // (eight cells at a time)
        std::uint64_t eight;
        std::memcpy(&eight, &level[i], 8);
        eight &= 0xF0F0F0F0F0F0F0F0ull;
        std::memcpy(&level[i], &eight, 8);
    }
    // (the sky light goes, what each cell takes off stays)
    s.queue.clear();
    for (const std::uint32_t e : s.emitters) {
        level[e & 0xFFFFFFu] = static_cast<std::uint8_t>((level[e & 0xFFFFFFu] & 0xF0) | (e >> 24));
        s.queue.push_back(e & 0xFFFFFFu);
    }
    flood(level, s.queue, false, shape, shapes.get());
    for (int sy = 0; sy < kSectionCount; ++sy) light->block[static_cast<std::size_t>(sy)] = pack(level, 16, 16, sy, light->blockFill[static_cast<std::size_t>(sy)]);
    return light;
}
}  // namespace

namespace {

// One kind of light (sky or block) of the chunks an edit reaches, changed in copies that `commit` puts in place.
class LightPatch {
public:
    LightPatch(Level& level, bool sky) : level_(level), sky_(sky) {}

    // The level there; -1 outside the world and where a chunk has no light.
    int get(int x, int y, int z) {
        Column* c = y < kMinY || y >= kMaxY ? nullptr : column(x, z);
        if (c == nullptr) return -1;
        const auto s = static_cast<std::size_t>(sectionOf(y));
        const NibbleArray* a = c->made[s] ? c->made[s].get() : (sky_ ? c->chunk->light->sky : c->chunk->light->block)[s].get();
        return a != nullptr ? a->get(SectionData::index(x & 15, (y - kMinY) & 15, z & 15)) : (sky_ ? c->chunk->light->skyFill : c->chunk->light->blockFill)[s];
    }
    void set(int x, int y, int z, int value) {
        Column& c = *column(x, z);
        const auto s = static_cast<std::size_t>(sectionOf(y));
        if (!c.made[s]) {
            const auto& old = (sky_ ? c.chunk->light->sky : c.chunk->light->block)[s];
            c.made[s] = old ? std::make_shared<NibbleArray>(*old) : std::make_shared<NibbleArray>();
            if (!old) c.made[s]->data.fill(static_cast<std::uint8_t>((sky_ ? c.chunk->light->skyFill : c.chunk->light->blockFill)[s] * 17));
        }
        c.made[s]->set(SectionData::index(x & 15, (y - kMinY) & 15, z & 15), value);
    }
    Block block(int x, int y, int z) { return column(x, z)->chunk->at(x & 15, y, z & 15); }

    void commit(std::vector<std::array<int, 3>>& remesh) {
        std::vector<std::pair<Chunk*, std::shared_ptr<const ChunkLight>>> ready;
        for (auto& [pos, c] : columns_) {
            std::shared_ptr<ChunkLight> light;
            for (int sy = 0; sy < kSectionCount; ++sy) {
                const auto s = static_cast<std::size_t>(sy);
                if (!c.made[s]) continue;
                const ChunkLight& was = *c.chunk->light;
                const auto& old = (sky_ ? was.sky : was.block)[s];
                const std::uint8_t oldFill = static_cast<std::uint8_t>((sky_ ? was.skyFill : was.blockFill)[s] * 17);
                // Which of the 27 sections round it read a changed cell: a face reads the cells beside its block.
                std::uint32_t touched = 0;
                const auto& data = c.made[s]->data;
                for (std::size_t b = 0; b < data.size(); ++b) {
                    const std::uint8_t diff = static_cast<std::uint8_t>(data[b] ^ (old ? old->data[b] : oldFill));
                    for (int half = 0; diff != 0 && half < 2; ++half) {
                        if (((diff >> (half * 4)) & 15) == 0) continue;
                        const int i = static_cast<int>(b) * 2 + half, x = i & 15, z = (i >> 4) & 15, y = i >> 8;
                        for (int dy = y == 0 ? -1 : 0; dy <= (y == 15 ? 1 : 0); ++dy)
                            for (int dz = z == 0 ? -1 : 0; dz <= (z == 15 ? 1 : 0); ++dz)
                                for (int dx = x == 0 ? -1 : 0; dx <= (x == 15 ? 1 : 0); ++dx) touched |= 1u << ((dx + 1) + 3 * (dz + 1) + 9 * (dy + 1));
                    }
                }
                if (touched == 0) continue;
                for (int i = 0; i < 27; ++i) {
                    const std::array<int, 3> key{pos.x + i % 3 - 1, pos.z + i / 3 % 3 - 1, sy + i / 9 - 1};
                    if ((touched >> i & 1) != 0 && key[2] >= 0 && key[2] < kSectionCount && std::find(remesh.begin(), remesh.end(), key) == remesh.end()) remesh.push_back(key);
                }
                if (!light) light = std::make_shared<ChunkLight>(was);
                const bool uniform = (data[0] & 15) == data[0] >> 4 && std::all_of(data.begin(), data.end(), [&](std::uint8_t v) { return v == data[0]; });
                (sky_ ? light->skyFill : light->blockFill)[s] = uniform ? static_cast<std::uint8_t>(data[0] & 15) : std::uint8_t{0};
                (sky_ ? light->sky : light->block)[s] = uniform ? nullptr : c.made[s];
            }
            if (light) ready.emplace_back(c.chunk, std::move(light));
        }
        for (auto& [chunk, light] : ready) chunk->light = std::move(light);
    }

private:
    struct Column {
        Chunk* chunk = nullptr;
        std::array<std::shared_ptr<NibbleArray>, kSectionCount> made;  // the sections changed so far
    };
    Column* column(int x, int z) {
        const ChunkPos pos{chunkOf(x), chunkOf(z)};
        if (last_ == nullptr || !(lastPos_ == pos)) {
            const auto [it, added] = columns_.try_emplace(pos);
            if (added) it->second.chunk = level_.chunk(pos);
            last_ = &it->second, lastPos_ = pos;
        }
        return last_->chunk != nullptr && last_->chunk->light ? last_ : nullptr;
    }

    Level& level_;
    const bool sky_;
    std::unordered_map<ChunkPos, Column, ChunkPosHash> columns_;
    Column* last_ = nullptr;
    ChunkPos lastPos_;
};

void relight(LightPatch& light, const std::vector<std::array<int, 3>>& edits, bool sky, const LightShapes* shapes) {
    struct Cell {
        int x, z;
        std::int16_t y, level;
    };
    constexpr int kSteps[6][4] = {{0, -1, 0, kDown}, {0, 1, 0, kUp}, {-1, 0, 0, kWest}, {1, 0, 0, kEast}, {0, 0, -1, kNorth}, {0, 0, 1, kSouth}};
    const BlockRegistry& registry = blockRegistry();
    std::deque<Cell> dark, bright;
    std::vector<Cell> cleared;  // (what shines by itself is put back there afterwards)
    const auto clear = [&](int x, int y, int z, int l) {
        if (l > 0) light.set(x, y, z, 0);
        const Cell cell{x, z, static_cast<std::int16_t>(y), static_cast<std::int16_t>(l)};
        dark.push_back(cell);
        cleared.push_back(cell);
    };
    for (const auto& [x, y, z] : edits) {
        if (const int l = light.get(x, y, z); l >= 0) clear(x, y, z, l);
    }
    // Take out all that could have come through the edited blocks; what is too bright for that shines back in.
    for (; !dark.empty(); dark.pop_front()) {
        const Cell c = dark.front();
        for (const auto& step : kSteps) {
            const int x = c.x + step[0], y = c.y + step[1], z = c.z + step[2], l = light.get(x, y, z);
            if (l <= 0) continue;
            if (l < c.level || (sky && step[3] == kDown && l == 15 && c.level == 15)) clear(x, y, z, l);
            else bright.push_back({x, z, static_cast<std::int16_t>(y), 0});
        }
    }
    for (const Cell& c : cleared) {
        const Block b = light.block(c.x, c.y, c.z);
        const StateInfo& info = registry.state(b);
        const int own = !sky ? info.emission : c.y == kMaxY - 1 && info.dampening == 0 && (packedShape(shapes, b) & kShapeUses) == 0 ? 15 : 0;
        if (own <= light.get(c.x, c.y, c.z)) continue;
        light.set(c.x, c.y, c.z, own);
        bright.push_back(c);
    }
    for (; !bright.empty(); bright.pop_front()) {  // (as flood)
        const Cell c = bright.front();
        const int l = light.get(c.x, c.y, c.z);
        if (l <= 1) continue;
        const std::uint8_t from = packedShape(shapes, light.block(c.x, c.y, c.z));
        for (const auto& step : kSteps) {
            const int x = c.x + step[0], y = c.y + step[1], z = c.z + step[2], old = light.get(x, y, z);
            const bool straight = sky && step[3] == kDown && l == 15;
            if (old < 0 || old >= (straight ? 15 : l - 1)) continue;
            const Block b = light.block(x, y, z);
            const int o = registry.state(b).dampening, next = straight ? 15 - o : l - std::max(1, o);
            if (o >= 15 || next <= old || (shapes != nullptr && shapesOcclude(*shapes, from, packedShape(shapes, b), step[3]))) continue;
            light.set(x, y, z, next);
            bright.push_back({x, z, static_cast<std::int16_t>(y), 0});
        }
    }
}

}  // namespace

bool sameForLight(Block a, Block b) {
    const StateInfo& before = blockRegistry().state(a);
    const StateInfo& after = blockRegistry().state(b);
    return before.dampening == after.dampening && before.emission == after.emission && packedShape(g_lightShapes.get(), a) == packedShape(g_lightShapes.get(), b);
}

bool relightBlocks(Level& level, const std::vector<std::array<int, 3>>& edits, bool skylight, std::vector<std::array<int, 3>>& remesh) {
    for (const auto& [x, y, z] : edits) {
        for (int i = 0; i < 9; ++i) {
            if (!lightReaches(x, z, i % 3 - 1, i / 3 - 1)) continue;
            const Chunk* c = level.chunk({chunkOf(x) + i % 3 - 1, chunkOf(z) + i / 3 - 1});
            if (c == nullptr || !c->light) return false;
        }
    }
    const std::shared_ptr<const LightShapes> shapes = usableShapes();
    LightPatch sky(level, true), block(level, false);
    if (skylight) relight(sky, edits, true, shapes.get());
    relight(block, edits, false, shapes.get());
    if (skylight) sky.commit(remesh);
    block.commit(remesh);
    return true;
}

void computeCarriedLight(const Level& level, int x, int y, int z, int lightLevel, int size, std::vector<std::uint8_t>& volume) {
    const auto total = static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * static_cast<std::size_t>(size);
    volume.assign(total, 0);
    lightLevel = std::clamp(lightLevel, 0, 15);
    if (lightLevel == 0 || size < 1) return;
    const int half = size / 2;
    const int originX = x - half, originY = y - half, originZ = z - half;
    const auto indexOf = [size](int cx, int cy, int cz) { return static_cast<std::size_t>(cx + size * (cy + size * cz)); };
    // Flood out from the middle: a block loses one level (or more where the block it enters dims light). Highest level first, so
    // every block ends with the best level any path gives it.
    std::array<std::vector<std::size_t>, 16> byLevel;
    const std::size_t start = indexOf(half, half, half);
    volume[start] = static_cast<std::uint8_t>(lightLevel);
    byLevel[static_cast<std::size_t>(lightLevel)].push_back(start);
    const BlockRegistry& registry = blockRegistry();
    constexpr int kSteps[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (int l = lightLevel; l >= 2; --l) {  // level 1 lights nothing further
        const std::vector<std::size_t>& cells = byLevel[static_cast<std::size_t>(l)];
        for (std::size_t i = 0; i < cells.size(); ++i) {
            const std::size_t cell = cells[i];
            if (volume[cell] != l) continue;  // a better level got there since
            const int cx = static_cast<int>(cell % static_cast<std::size_t>(size));
            const int cy = static_cast<int>((cell / static_cast<std::size_t>(size)) % static_cast<std::size_t>(size));
            const int cz = static_cast<int>(cell / (static_cast<std::size_t>(size) * static_cast<std::size_t>(size)));
            for (const auto& step : kSteps) {
                const int nx = cx + step[0], ny = cy + step[1], nz = cz + step[2];
                if (nx < 0 || ny < 0 || nz < 0 || nx >= size || ny >= size || nz >= size) continue;
                const StateInfo& info = registry.state(level.block(originX + nx, originY + ny, originZ + nz));
                const int next = l - std::max(1, static_cast<int>(info.dampening));
                const std::size_t target = indexOf(nx, ny, nz);
                if (next > volume[target]) {
                    volume[target] = static_cast<std::uint8_t>(next);
                    byLevel[static_cast<std::size_t>(next)].push_back(target);
                }
            }
        }
    }
}

}  // namespace falcon
