#include "falcon/world/game_world.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/game_entities.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/old_names.hpp"
#include "falcon/world/old_worlds.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/world/world_border.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <tuple>

namespace falcon {
namespace fs = std::filesystem;
using Type = NbtTag::Type;
namespace {

std::string plain(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }
std::string full(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }
NbtTag i32(std::int64_t v) { return NbtTag::ofInteger(Type::Int, v); }

std::vector<unsigned char> readAll(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return {};
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
std::optional<NbtTag> readNbtFile(const fs::path& file) {
    const std::vector<unsigned char> bytes = readAll(file);
    return bytes.empty() ? std::nullopt : parseNbt(bytes);
}
// A file the game keeps something of the world in: {data: {...}}.
NbtTag dataOf(const fs::path& file) {
    const auto root = readNbtFile(file);
    const NbtTag* data = root ? root->get("data") : nullptr;
    return data != nullptr ? *data : NbtTag::compound();
}

// Entry after entry of a paletted container's data: `bits` each, none across two longs.
template <class To>
void unpack(const NbtNumbers& data, int count, unsigned bits, const To& to) {
    const std::uint32_t mask = (1u << bits) - 1;
    int i = 0;
    for (const std::int64_t packed : data) {
        auto held = static_cast<std::uint64_t>(packed);
        for (unsigned at = 0; at + bits <= 64 && i < count; at += bits, held >>= bits) to(i++, static_cast<std::uint32_t>(held) & mask);
    }
}
unsigned bitsFor(std::size_t kinds, unsigned least) {
    unsigned bits = least;
    while ((std::size_t{1} << bits) < kinds) ++bits;
    return bits;
}
std::size_t longsFor(std::size_t entries, unsigned bits) { return (entries + 64 / bits - 1) / (64 / bits); }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The chunks

GameChunks::GameChunks(fs::path dimensionDir, const BlockRegistry& registry, const std::vector<std::string>& biomes)
    : dir_(std::move(dimensionDir)), registry_(registry), biomeNames_(biomes) {
    for (std::size_t i = 0; i < biomes.size() && i < 256; ++i) biomes_.emplace(full(biomes[i]), static_cast<std::uint8_t>(i));
    if (const auto it = biomes_.find("minecraft:plains"); it != biomes_.end()) plains_ = it->second;
}

GameChunks::~GameChunks() {
    if (read_ > 0) log::line("%s: %ld of the game's chunks read, %.2f ms each\n", dir_.filename().string().c_str(), read_, readMs_ / static_cast<double>(read_));
}

void GameChunks::complain(const std::string& what) {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    if (said_.size() < 200 && said_.insert(what).second) log::line("the game's world: %s\n", what.c_str());
}

std::vector<unsigned char> GameChunks::record(const char* kind, int chunkX, int chunkZ) {
    char name[64];
    std::snprintf(name, sizeof name, "%s/r.%d.%d.mca", kind, chunkX >> 5, chunkZ >> 5);
    const std::lock_guard<std::mutex> lock(filesMutex_);
    auto it = std::find_if(regions_.begin(), regions_.end(), [&](const Region& r) { return r.name == name; });
    if (it != regions_.end()) {
        regions_.splice(regions_.begin(), regions_, it);
    } else {
        // (four: a walk along the corner of four regions opens none again. A missing one is kept too, as an empty table.)
        if (regions_.size() >= 4) regions_.pop_back();
        Region& r = regions_.emplace_front();
        r.name = name;
        r.file.rdbuf()->pubsetbuf(nullptr, 0);  // (a chunk is one read into its own memory, below)
        r.file.open(dir_ / name, std::ios::binary);
        std::vector<unsigned char> table(4096);
        if (r.file.read(reinterpret_cast<char*>(table.data()), 4096)) {
            for (std::size_t i = 0; i < 1024; ++i)
                r.places[i] = static_cast<std::uint32_t>(table[i * 4]) << 24 | static_cast<std::uint32_t>(table[i * 4 + 1]) << 16 | static_cast<std::uint32_t>(table[i * 4 + 2]) << 8 | table[i * 4 + 3];
        }
    }
    Region& r = regions_.front();
    const std::uint32_t place = r.places[static_cast<std::size_t>((chunkX & 31) + (chunkZ & 31) * 32)];
    if (place >> 8 < 2) return {};  // (0: never saved; the first two sectors are the tables)
    const auto broken = [&](const char* why) {
        r.file.clear();
        complain(std::string(name) + ", chunk " + std::to_string(chunkX) + " " + std::to_string(chunkZ) + ": " + why + "; it is generated");
        return std::vector<unsigned char>();
    };
    // All of its sectors at once: one trip to the card, not two (half of a chunk's 95 ms on the Wii is waiting for it).
    std::vector<unsigned char> bytes(static_cast<std::size_t>(place & 255) * 4096);
    if (!r.file.seekg(static_cast<std::streamoff>(place >> 8) * 4096)) return broken("the file ends before it");
    r.file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    const auto got = static_cast<std::size_t>(r.file.gcount());
    r.file.clear();  // (the last chunk's sectors may not be filled up)
    if (got < 5) return broken("the file ends before it");
    const std::array<unsigned char, 5> head = {bytes[0], bytes[1], bytes[2], bytes[3], bytes[4]};
    const std::uint32_t length = static_cast<std::uint32_t>(head[0]) << 24 | static_cast<std::uint32_t>(head[1]) << 16 | static_cast<std::uint32_t>(head[2]) << 8 | head[3];
    if ((head[4] & 127) < 1 || (head[4] & 127) > 3) return broken("packed in a way we cannot read (region-file-compression)");
    if ((head[4] & 128) != 0) {  // (over 1 MiB: in a file of its own)
        std::vector<unsigned char> apart = readAll(dir_ / kind / ("c." + std::to_string(chunkX) + "." + std::to_string(chunkZ) + ".mcc"));
        return apart.empty() ? broken("its .mcc file is missing") : apart;
    }
    if (length < 2 || length + 4 > got) return broken("its length is wrong, or the file ends inside it");
    bytes.erase(bytes.begin(), bytes.begin() + 5);
    bytes.resize(length - 1);
    return bytes;
}

// A palette entry: a name, {id, properties}, or {"": name} among those; before 26.4 {Name, Properties}.
Block GameChunks::blockOf(const NbtTag& entry, bool old) {
    std::string text = entry.type == Type::String ? entry.text : entry.getString("id", entry.getString("", entry.getString("Name")));
    const NbtTag* properties = entry.get("properties");
    if (properties == nullptr) properties = entry.get("Properties");
    if (properties != nullptr && !properties->fields.empty()) {
        text += '[';
        for (const auto& [k, v] : properties->fields) text += k + "=" + v.text + ",";
        text.back() = ']';
    }
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        if (const auto it = blocks_.find(text); it != blocks_.end()) return it->second;
    }
    const auto known = registry_.parse(old ? currentBlockText(plain(text)) : text);
    if (!known) complain("no block " + text + " here: air is shown in its place");
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return blocks_[text] = known.value_or(Block::Air);
}

std::shared_ptr<Chunk> GameChunks::read(int chunkX, int chunkZ, std::vector<NbtTag>& blockEntities, const Below& below) {
    const auto started = std::chrono::steady_clock::now();
    const std::vector<unsigned char> bytes = record("region", chunkX, chunkZ);
    if (bytes.empty()) return nullptr;

    auto chunk = std::make_shared<Chunk>();
    auto grid = std::make_shared<BiomeGrid>();
    std::array<bool, kSectionCount> biomesThere{};
    const auto builder = std::make_unique<SectionBuilder>();
    const bool wanted = !taken({chunkX, chunkZ});
    bool old = false;  // (its DataVersion may come after its sections; the names it had then are tried when today's fail)
    NbtPart part;
    part.keep = [wanted](std::string_view name, int depth) {
        if (depth == 0) return name == "Level" || name == "sections" || name == "status" || name == "Status" || name == "DataVersion" || name == "xPos" || name == "zPos" || (wanted && name == "block_entities");
        if (depth == 1 && (name == "Heightmaps" || name == "HeightMap" || name == "Structures" || name == "Entities" || name == "PostProcessing" || name == "CarvingMasks" || name == "Lights")) return false;  // (of "Level")
        return name != "BlockLight" && name != "SkyLight";
    };
    part.streamed = "sections";
    part.each = [&](NbtTag&& s) {
        const int at = static_cast<int>(s.getInt("Y")) - kMinY / 16;
        if (at < 0 || at >= kSectionCount) return;
        const auto index = static_cast<std::size_t>(at);
        if (const NbtTag* states = s.get("block_states")) {
            const NbtTag *palette = states->get("palette"), *data = states->get("data");
            std::vector<Block> kinds;
            for (std::size_t i = 0; palette != nullptr && i < palette->items.size(); ++i) {
                old = old || palette->items[i].get("Name") != nullptr;
                kinds.push_back(blockOf(palette->items[i], old));
            }
            if (kinds.size() == 1 || (!kinds.empty() && data == nullptr)) {
                chunk->sections[index] = kinds[0] == Block::Air ? nullptr : uniformSection(kinds[0]);
            } else if (!kinds.empty()) {
                builder->fill(kinds[0]);
                unpack(data->numbers, kSectionVolume, bitsFor(kinds.size(), 4), [&, to = builder->raw().data()](int i, std::uint32_t kind) { to[i] = kind < kinds.size() ? kinds[kind] : Block::Air; });
                chunk->sections[index] = builder->build();
            }
        }
        const NbtTag* own = biomes_.empty() ? nullptr : s.get("biomes");
        const NbtTag* palette = own != nullptr ? own->get("palette") : nullptr;
        if (palette == nullptr || palette->items.empty()) return;
        std::vector<std::uint8_t> kinds;
        for (const NbtTag& e : palette->items) {
            const std::string name = full(e.type == Type::String ? e.text : e.getString(""));
            auto it = biomes_.find(name);
            if (it == biomes_.end()) it = biomes_.find(currentBiome(name));
            if (it == biomes_.end()) complain("no biome " + name + " here: plains in its place");
            kinds.push_back(it != biomes_.end() ? it->second : plains_);
        }
        const auto cell = [&](int qx, int qy, int qz) -> std::uint8_t& { return grid->ids[static_cast<std::size_t>((qz * 4 + qx) * BiomeGrid::kQuartsY + at * 4 + qy)]; };
        for (int q = 0; q < 64; ++q) cell(q & 3, q >> 4, q >> 2 & 3) = kinds[0];
        biomesThere[index] = true;
        const NbtTag* data = own->get("data");
        if (kinds.size() == 1 || data == nullptr) return;
        // One for every 4 x 4 x 4 cell, or since 26.4 one for every block: then the cell's own is that of the block the game's blending always leaves it.
        const unsigned bits = bitsFor(kinds.size(), 1);
        const bool byCell = data->numbers.size() == longsFor(64, bits);
        unpack(data->numbers, byCell ? 64 : kSectionVolume, bits, [&](int i, std::uint32_t kind) {
            if (kind >= kinds.size()) return;
            if (byCell) cell(i & 3, i >> 4, i >> 2 & 3) = kinds[kind];
            else if ((i & 0x333) == 0x222) cell(i >> 2 & 3, i >> 10, i >> 6 & 3) = kinds[kind];
        });
    };
    const auto root = parseNbt(bytes.data(), bytes.size(), part);
    const std::string where = "chunk " + std::to_string(chunkX) + " " + std::to_string(chunkZ);
    if (!root) return complain(where + " is damaged; it is generated"), nullptr;
    if (root->get("Level") != nullptr) {
        auto old = readOld(chunkX, chunkZ, *root, blockEntities, wanted, below);
        const std::lock_guard<std::mutex> lock(stateMutex_);
        ++read_, readMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        return old;
    }
    if (plain(root->getString("status", root->getString("Status"))) != "full") return nullptr;
    if (root->getInt("xPos") != chunkX || root->getInt("zPos") != chunkZ) return complain(where + " says it is another one; it is generated"), nullptr;

    // Where there is no section (the Nether's below 0) the biomes of the nearest go on.
    if (!biomes_.empty()) {
        for (int s = 0; s < kSectionCount; ++s) {
            if (biomesThere[static_cast<std::size_t>(s)]) continue;
            int from = -1;
            for (int d = 1; d < kSectionCount && from < 0; ++d) {
                if (s + d < kSectionCount && biomesThere[static_cast<std::size_t>(s + d)]) from = (s + d) * 4;
                else if (s >= d && biomesThere[static_cast<std::size_t>(s - d)]) from = (s - d) * 4 + 3;
            }
            for (int column = 0; column < 16 && from >= 0; ++column)
                for (int q = 0; q < 4; ++q) grid->ids[static_cast<std::size_t>(column * BiomeGrid::kQuartsY + s * 4 + q)] = grid->ids[static_cast<std::size_t>(column * BiomeGrid::kQuartsY + from)];
        }
        chunk->biomes = std::move(grid);
    }
    if (const NbtTag* list = root->get("block_entities")) {
        for (const NbtTag& e : list->items) {
            const int x = static_cast<int>(e.getInt("x")), y = static_cast<int>(e.getInt("y")), z = static_cast<int>(e.getInt("z"));
            if (x >> 4 != chunkX || z >> 4 != chunkZ) continue;
            NbtTag& kept = blockEntities.emplace_back(e);
            upgradeBlockEntity(kept, static_cast<int>(root->getInt("DataVersion")));
            kept.put("id", NbtTag::ofString(registry_.type(chunk->at(x & 15, y, z & 15)).name));
        }
    }
    const std::lock_guard<std::mutex> lock(stateMutex_);
    ++read_, readMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    return chunk;
}

// ---------------------------------------------------------------------------------------------------------------
// Chunks of before 1.18

std::optional<NbtTag> GameChunks::oldRoot(int chunkX, int chunkZ, bool blocks) {
    const std::vector<unsigned char> bytes = record("region", chunkX, chunkZ);
    if (bytes.empty()) return std::nullopt;
    NbtPart part;
    part.keep = [blocks](std::string_view name, int depth) {
        if (depth == 0) return name == "Level" || name == "DataVersion";
        if (depth == 1) return blocks ? name == "Sections" || name == "Status" || name == "TerrainPopulated" : name == "Entities";
        return name != "BlockLight" && name != "SkyLight";
    };
    auto root = parseNbt(bytes.data(), bytes.size(), part);
    return root && root->get("Level") != nullptr ? std::move(root) : std::nullopt;
}

NbtTag GameChunks::entitiesAsSaved(int chunkX, int chunkZ) {
    NbtTag none = NbtTag::ofList({});
    const auto root = oldRoot(chunkX, chunkZ, false);
    const NbtTag* list = root ? root->get("Level")->get("Entities") : nullptr;
    if (list == nullptr || list->items.empty()) return none;
    NbtTag out = *list;
    for (NbtTag& e : out.items) upgradeEntity(e, static_cast<int>(root->getInt("DataVersion")));
    return out;
}

GameChunks::OldChunk GameChunks::oldBlocks(int chunkX, int chunkZ, const NbtTag& root) {
    OldChunk out;
    const NbtTag& level = *root.get("Level");
    out.version = static_cast<int>(root.getInt("DataVersion"));
    const std::string status = plain(level.getString("Status"));
    out.numbered = out.version < kFlattened;
    if (out.numbered ? !level.getBool("TerrainPopulated") : status != "full" && status != "fullchunk" && status != "postprocessed") return out;
    out.blocks = std::make_shared<Chunk>();
    const auto builder = std::make_unique<SectionBuilder>();
    const NbtTag* sections = level.get("Sections");
    for (std::size_t n = 0; sections != nullptr && n < sections->items.size(); ++n) {
        const NbtTag& s = sections->items[n];
        const int at = static_cast<int>(s.getInt("Y")) - kMinY / 16;
        if (at < 0 || at >= kSectionCount) continue;
        SectionPtr& to = out.blocks->sections[static_cast<std::size_t>(at)];
        if (const NbtTag* ids = s.get("Blocks"); ids != nullptr && ids->numbers.size() == kSectionVolume) {
            const NbtTag *data = s.get("Data"), *more = s.get("Add");
            const auto half = [](const NbtTag* t, std::size_t i) { return t != nullptr && i / 2 < t->numbers.size() ? static_cast<int>(t->numbers[i / 2] >> (i % 2 * 4) & 15) : 0; };
            builder->fill(Block::Air);
            const std::lock_guard<std::mutex> lock(stateMutex_);
            for (std::size_t i = 0; i < kSectionVolume; ++i) {
                const int id = static_cast<int>(ids->numbers[i] & 255) | half(more, i) << 8, meta = half(data, i);
                if (id == 0) continue;
                const auto key = static_cast<std::size_t>(id << 4 | meta);
                if (key >= numbers_.size()) numbers_.resize(key + 16);
                if (!numbers_[key]) {
                    const std::string text = flatBlock(id, meta);
                    numbers_[key] = registry_.parse(text).value_or(Block::Air);
                    if (*numbers_[key] == Block::Air && said_.insert(text).second) log::line("%s: no block %d:%d (%s) here: air is shown in its place\n", dir_.filename().string().c_str(), id, meta, text.c_str());
                }
                builder->raw()[i] = *numbers_[key];
            }
            to = builder->build();
            continue;
        }
        const NbtTag *palette = s.get("Palette"), *states = s.get("BlockStates");
        if (palette == nullptr || palette->items.empty()) continue;
        std::vector<Block> kinds;
        for (const NbtTag& e : palette->items) {
            if (out.version >= kStatesInLong) {
                kinds.push_back(blockOf(e, true));
                continue;
            }
            // Before 1.16 a wall's side was there or not, dust that led one way only showed that way, and a jigsaw faced six ways.
            NbtTag then = e;
            const std::string name = plain(e.getString("Name"));
            if (NbtTag* p = const_cast<NbtTag*>(then.get("Properties"))) {
                const auto of = [&](const char* key) { return p->getString(key); };
                if (name.ends_with("_wall")) {
                    for (const char* side : {"north", "east", "south", "west"})
                        if (const std::string was = of(side); was == "true" || was == "false") p->put(side, NbtTag::ofString(was == "true" ? "low" : "none"));
                } else if (name == "redstone_wire") {
                    const std::string n = of("north"), s = of("south"), ea = of("east"), w = of("west");
                    const bool ns = n != "none" || s != "none", ew = ea != "none" || w != "none";
                    for (const auto& [side, was, across] : {std::tuple{"north", n, ew}, {"south", s, ew}, {"east", ea, ns}, {"west", w, ns}})
                        if (was == "none" && !across) p->put(side, NbtTag::ofString("side"));
                } else if (const std::string facing = of("facing"); name == "jigsaw" && !facing.empty()) {
                    *p = NbtTag::compound();
                    p->put("orientation", NbtTag::ofString(facing == "up" ? "up_north" : facing == "down" ? "down_south" : facing + "_up"));
                }
            }
            kinds.push_back(blockOf(then, true));
        }
        builder->fill(kinds[0]);
        if (states != nullptr && kinds.size() > 1) {
            const unsigned bits = bitsFor(kinds.size(), 4);
            const auto put = [&](int i, std::uint32_t kind) { builder->raw()[static_cast<std::size_t>(i)] = kind < kinds.size() ? kinds[kind] : Block::Air; };
            if (states->numbers.size() == longsFor(kSectionVolume, bits) && (out.version >= kStatesInLong || 64 % bits == 0)) {
                unpack(states->numbers, kSectionVolume, bits, put);
            } else {  // (one after the other, over the end of a long into the next)
                const std::size_t words = states->numbers.size();
                for (int i = 0; i < kSectionVolume; ++i) {
                    const std::size_t from = static_cast<std::size_t>(i) * bits, word = from / 64, shift = from % 64;
                    if (word >= words) break;
                    std::uint64_t v = static_cast<std::uint64_t>(states->numbers[word]) >> shift;
                    if (shift + bits > 64 && word + 1 < words) v |= static_cast<std::uint64_t>(states->numbers[word + 1]) << (64 - shift);
                    put(i, static_cast<std::uint32_t>(v & ((1u << bits) - 1)));
                }
            }
        }
        to = builder->build();
    }
    return out;
}

std::shared_ptr<const Chunk> GameChunks::oldNeighbour(int chunkX, int chunkZ) {
    const ChunkPos pos{chunkX, chunkZ};
    {
        const std::lock_guard<std::mutex> lock(stateMutex_);
        for (auto it = neighbours_.begin(); it != neighbours_.end(); ++it)
            if (it->first.x == pos.x && it->first.z == pos.z) return neighbours_.splice(neighbours_.begin(), neighbours_, it), it->second;
    }
    const auto root = oldRoot(chunkX, chunkZ, true);
    std::shared_ptr<const Chunk> made = root ? oldBlocks(chunkX, chunkZ, *root).blocks : nullptr;
    const std::lock_guard<std::mutex> lock(stateMutex_);
    neighbours_.emplace_front(pos, made);
    if (neighbours_.size() > 8) neighbours_.pop_back();
    return made;
}

// What was not saved before 1.13, as the game found it when it showed the block: how fences, panes, walls, stairs and dust join, which chests are one, what the
// other half of a door or a tall plant knows, and whether there is snow on the grass.
void GameChunks::joinOld(int chunkX, int chunkZ, Chunk& chunk) {
    std::array<std::shared_ptr<const Chunk>, 4> beside{};
    std::array<bool, 4> looked{};
    const std::shared_ptr<const Chunk> was = std::make_shared<Chunk>(chunk);
    std::array<Block, 256> above{}, layer{};  // the layer over the one being joined, joined already (a wall is tall where the wall on it covers it), and this one
    int layerY = 1000;
    const BlockSupport::Reader at = [&](int x, int y, int z) -> Block {
        if (y < 0 || y > 255) return Block::Air;
        const int cx = x >> 4, cz = z >> 4;
        if (cx == chunkX && cz == chunkZ) return y == layerY + 1 ? above[static_cast<std::size_t>((z & 15) << 4 | (x & 15))] : was->at(x & 15, y, z & 15);
        const int side = cx < chunkX ? 0 : cx > chunkX ? 1 : cz < chunkZ ? 2 : 3;
        if ((cx != chunkX) == (cz != chunkZ)) return Block::Air;
        const auto i = static_cast<std::size_t>(side);
        if (!looked[i]) beside[i] = oldNeighbour(cx, cz), looked[i] = true;
        return beside[i] ? beside[i]->at(x & 15, y, z & 15) : Block::Air;
    };
    // What each kind needs, once a kind.
    enum : std::uint8_t { kNothing, kDoor, kTall, kGrass, kWire, kChest, kJoins };
    std::unordered_map<std::uint32_t, std::uint8_t> needs;
    const auto need = [&](Block b) -> std::uint8_t {
        const auto [it, fresh] = needs.try_emplace(static_cast<std::uint32_t>(registry_.state(b).block), std::uint8_t{kNothing});
        if (fresh) {
            const std::string n = plain(registry_.type(b).name);
            if (n.ends_with("_door")) it->second = kDoor;
            else if (n == "peony" || n == "sunflower" || n == "lilac" || n == "rose_bush" || n == "tall_grass" || n == "large_fern") it->second = kTall;
            else if (n == "grass_block" || n == "podzol" || n == "mycelium") it->second = kGrass;
            else if (n == "redstone_wire") it->second = kWire;
            else if (n == "chest" || n == "trapped_chest") it->second = kChest;
            else if (support_ && (support_->joins(b) || n == "tripwire")) it->second = kJoins;
        }
        return it->second;
    };
    static constexpr int kStep[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // north, east, south, west
    static constexpr const char* kSide[4] = {"north", "east", "south", "west"};
    const auto dust = registry_.findBlock("redstone_wire");
    const auto isDust = [&](Block b) { return dust && registry_.state(b).block == static_cast<std::size_t>(*dust); };
    const auto builder = std::make_unique<SectionBuilder>();
    for (int s = kSectionCount - 1; s >= 0; --s) {
        SectionPtr& section = chunk.sections[static_cast<std::size_t>(s)];
        if (!section) {
            above.fill(Block::Air), layer.fill(Block::Air);
            continue;
        }
        std::vector<std::pair<int, Block>> now;
        for (int i = kSectionVolume - 1; i >= 0; --i) {
            if (const int here = kMinY + s * 16 + (i >> 8); here != layerY) above = layer, layerY = here;
            const Block b = section->atIndex(i);
            layer[static_cast<std::size_t>(i & 255)] = b;
            if (b == Block::Air) continue;
            const std::uint8_t kind = need(b);
            if (kind == kNothing) continue;
            const int x = chunkX * 16 + (i & 15), y = kMinY + s * 16 + (i >> 8), z = chunkZ * 16 + (i >> 4 & 15);
            Block to = b;
            const auto copy = [&](Block from, std::initializer_list<const char*> keys) {
                if (registry_.state(from).block == registry_.state(b).block)
                    for (const char* key : keys) to = registry_.with(to, key, registry_.get(from, key));
            };
            switch (kind) {
                case kDoor:
                    if (registry_.get(b, "half") == "upper") copy(at(x, y - 1, z), {"facing", "open"});
                    else copy(at(x, y + 1, z), {"hinge", "powered"});
                    break;
                case kTall:
                    if (const Block under = at(x, y - 1, z); registry_.get(b, "half") == "upper" && need(under) == kTall) to = registry_.with(under, "half", "upper");
                    break;
                case kGrass:
                    if (const std::string over = plain(registry_.type(at(x, y + 1, z)).name); over == "snow" || over == "snow_block") to = registry_.with(b, "snowy", "true");
                    break;
                case kChest: {
                    const std::string_view facing = registry_.get(b, "facing");
                    for (int d = 0; d < 4; ++d) {
                        if (facing != kSide[d]) continue;
                        for (const int turn : {1, 3}) {  // (the one on the right of its front is the left half of the two)
                            const int e = (d + turn) & 3;
                            const Block other = at(x + kStep[e][0], y, z + kStep[e][1]);
                            if (registry_.state(other).block == registry_.state(b).block && registry_.get(other, "facing") == facing) to = registry_.with(b, "type", turn == 1 ? "left" : "right");
                        }
                    }
                    break;
                }
                case kWire: {
                    std::array<const char*, 4> sides{"none", "none", "none", "none"};
                    const auto conducts = [&](Block o) { return support_ && support_->conductor(o); };
                    const bool open = !conducts(at(x, y + 1, z));
                    for (int d = 0; d < 4; ++d) {
                        const int nx = x + kStep[d][0], nz = z + kStep[d][1];
                        const Block o = at(nx, y, nz);
                        const std::string n = plain(registry_.type(o).name);
                        const std::string_view faces = registry_.get(o, "facing");
                        const bool along = faces == kSide[d] || faces == kSide[(d + 2) & 3];
                        const bool joined = isDust(o) || (n == "repeater" ? along : n == "observer" ? faces == kSide[d] : support_ && support_->signalSource(o));
                        if (open && conducts(o) && isDust(at(nx, y + 1, nz))) sides[static_cast<std::size_t>(d)] = "up";
                        else if (joined || (!conducts(o) && isDust(at(nx, y - 1, nz)))) sides[static_cast<std::size_t>(d)] = "side";
                    }
                    const auto off = [&](int d) { return std::string_view(sides[static_cast<std::size_t>(d)]) == "none"; };
                    const bool ns = !off(0) || !off(2), ew = !off(1) || !off(3);
                    for (int d = 0; d < 4; ++d)
                        if (off(d) && (d % 2 == 0 ? !ew : !ns)) sides[static_cast<std::size_t>(d)] = "side";
                    for (int d = 0; d < 4; ++d) to = registry_.with(to, kSide[d], sides[static_cast<std::size_t>(d)]);
                    break;
                }
                default:
                    if (plain(registry_.type(b).name) == "tripwire") {
                        for (int d = 0; d < 4; ++d) {
                            const Block o = at(x + kStep[d][0], y, z + kStep[d][1]);
                            const std::string n = plain(registry_.type(o).name);
                            to = registry_.with(to, kSide[d], n == "tripwire" || (n == "tripwire_hook" && registry_.get(o, "facing") == kSide[(d + 2) & 3]) ? "true" : "false");
                        }
                    } else {
                        to = support_->withConnections(b, x, y, z, at);
                    }
            }
            if (to != b) now.emplace_back(i, to), layer[static_cast<std::size_t>(i & 255)] = to;
        }
        if (now.empty()) continue;
        for (int i = 0; i < kSectionVolume; ++i) builder->raw()[static_cast<std::size_t>(i)] = section->atIndex(i);
        for (const auto& [i, b] : now) builder->raw()[static_cast<std::size_t>(i)] = b;
        section = builder->build();
    }
}

std::shared_ptr<Chunk> GameChunks::readOld(int chunkX, int chunkZ, const NbtTag& root, std::vector<NbtTag>& blockEntities, bool wanted, const Below& below) {
    OldChunk old = oldBlocks(chunkX, chunkZ, root);
    if (!old.blocks) return nullptr;
    Chunk& chunk = *old.blocks;
    const NbtTag& level = *root.get("Level");
    const NbtTag* held = level.get("TileEntities");
    const auto put = [&](int x, int y, int z, Block b) {
        const int s = (y - kMinY) >> 4;
        const auto builder = std::make_unique<SectionBuilder>();
        SectionPtr& section = chunk.sections[static_cast<std::size_t>(s)];
        for (int i = 0; i < kSectionVolume; ++i) builder->raw()[static_cast<std::size_t>(i)] = section ? section->atIndex(i) : Block::Air;
        builder->raw()[static_cast<std::size_t>((y & 15) << 8 | (z & 15) << 4 | (x & 15))] = b;
        section = builder->build();
    };
    if (old.numbered) joinOld(chunkX, chunkZ, chunk);
    for (std::size_t n = 0; held != nullptr && n < held->items.size(); ++n) {
        const NbtTag& e = held->items[n];
        const int x = static_cast<int>(e.getInt("x")), y = static_cast<int>(e.getInt("y")), z = static_cast<int>(e.getInt("z"));
        if (x >> 4 != chunkX || z >> 4 != chunkZ || y < 0 || y > 255) continue;
        Block b = chunk.at(x & 15, y, z & 15);
        if (old.numbered && b != Block::Air) {
            const std::string text = plain(registry_.describe(b)), now = blockByEntity(text, e);
            if (now != text)
                if (const auto to = registry_.parse(now); to && *to != b) put(x, y, z, b = *to);
        }
        if (!wanted) continue;
        NbtTag& kept = blockEntities.emplace_back(e);
        upgradeBlockEntity(kept, old.version);
        kept.put("id", NbtTag::ofString(registry_.type(b).name));
    }

    // Its biomes: one a column, or since 1.15 one for every 4 x 4 x 4 blocks, by number.
    auto grid = std::make_shared<BiomeGrid>();
    if (!biomes_.empty()) {
        const auto numberOf = [&](std::int64_t id) {
            const auto it = biomes_.find(full(biomeByNumber(static_cast<int>(id & 255))));
            return it != biomes_.end() ? it->second : plains_;
        };
        const NbtTag* list = level.get("Biomes");
        const std::size_t count = list != nullptr ? list->numbers.size() : 0;
        const std::int64_t usual = dir_.filename() == "the_nether" ? 8 : dir_.filename() == "the_end" ? 9 : 1;
        for (int qz = 0; qz < 4; ++qz)
            for (int qx = 0; qx < 4; ++qx)
                for (int qy = 0; qy < BiomeGrid::kQuartsY; ++qy) {
                    const int y = std::clamp(qy + kMinY / 4, 0, 63);
                    const std::size_t from = count >= 1024 ? static_cast<std::size_t>(y * 16 + qz * 4 + qx) : static_cast<std::size_t>((qz * 4 + 2) * 16 + qx * 4 + 2);
                    grid->ids[static_cast<std::size_t>((qz * 4 + qx) * BiomeGrid::kQuartsY + qy)] = numberOf(from < count ? list->numbers[from] : usual);
                }
    }

    // What is under 0 is this version's, and the bedrock over it goes (BelowZeroRetrogen).
    if (below && dir_.filename() == "overworld") {
        if (const std::shared_ptr<const Chunk> made = below()) {
            const int deep = -kMinY / 16;
            for (int s = 0; s < deep; ++s) chunk.sections[static_cast<std::size_t>(s)] = made->sections[static_cast<std::size_t>(s)];
            if (made->biomes && !biomes_.empty()) {  // (only a cave's own biome: else the column's goes on down)
                const auto numberOf = [&](const char* name) { const auto it = biomes_.find(name); return it != biomes_.end() ? static_cast<int>(it->second) : -1; };
                const int caves[] = {numberOf("minecraft:lush_caves"), numberOf("minecraft:dripstone_caves"), numberOf("minecraft:deep_dark")};
                for (int column = 0; column < 16; ++column)
                    for (int q = 0; q < deep * 4; ++q) {
                        const std::size_t at = static_cast<std::size_t>(column * BiomeGrid::kQuartsY + q);
                        const std::uint8_t there = made->biomes->ids[at];
                        grid->ids[at] = std::find(std::begin(caves), std::end(caves), static_cast<int>(there)) != std::end(caves) ? there : grid->ids[static_cast<std::size_t>(column * BiomeGrid::kQuartsY + deep * 4)];
                    }
            }
            const auto bedrock = registry_.find("bedrock"), deepslate = registry_.find("deepslate");
            const SectionPtr& under = chunk.sections[static_cast<std::size_t>(deep - 1)];
            if (SectionPtr& first = chunk.sections[static_cast<std::size_t>(deep)]; first && under && bedrock && deepslate) {  // (a flat world has nothing under it: its floor stays)
                const auto builder = std::make_unique<SectionBuilder>();
                for (int i = 0; i < kSectionVolume; ++i) {
                    const Block b = first->atIndex(i);
                    builder->raw()[static_cast<std::size_t>(i)] = i < 5 * 256 && b == *bedrock ? *deepslate : b;
                }
                first = builder->build();
            }
        }
    }
    if (!biomes_.empty()) chunk.biomes = std::move(grid);
    return old.blocks;
}

std::vector<std::array<int, 3>> GameChunks::portalsNear(int x, int z, int reach) {
    std::vector<std::array<int, 3>> out;
    for (int cz = (z - reach) >> 4; cz <= (z + reach) >> 4; ++cz) {
        for (int cx = (x - reach) >> 4; cx <= (x + reach) >> 4; ++cx) {
            const auto [it, fresh] = portals_.try_emplace({cx, cz});
            if (fresh) {
                const std::vector<unsigned char> bytes = record("poi", cx, cz);
                std::error_code ec;
                if (bytes.empty() && !fs::exists(dir_ / "poi", ec)) {  // (before 1.14 nobody kept them: the chunk itself is searched)
                    const auto old = oldRoot(cx, cz, true);
                    const OldChunk c = old ? oldBlocks(cx, cz, *old) : OldChunk();
                    const auto portal = registry_.findBlock("nether_portal");
                    for (int s = 0; c.blocks && portal && s < kSectionCount; ++s) {
                        const SectionPtr& section = c.blocks->sections[static_cast<std::size_t>(s)];
                        if (!section || section->isUniform()) continue;
                        for (int i = 0; i < kSectionVolume; ++i)
                            if (registry_.state(section->atIndex(i)).block == static_cast<std::size_t>(*portal)) it->second.push_back({cx * 16 + (i & 15), kMinY + s * 16 + (i >> 8), cz * 16 + (i >> 4 & 15)});
                    }
                }
                NbtPart part;
                part.keep = [](std::string_view, int) { return true; };
                const auto root = bytes.empty() ? std::nullopt : parseNbt(bytes.data(), bytes.size(), part);
                if (const NbtTag* sections = root ? root->get("Sections") : nullptr) {
                    for (const auto& [y, section] : sections->fields) {
                        const NbtTag* records = section.get("Records");
                        for (std::size_t i = 0; records != nullptr && i < records->items.size(); ++i) {
                            const NbtTag* pos = records->items[i].get("pos");
                            if (records->items[i].getString("type") != "minecraft:nether_portal" || pos == nullptr || pos->numbers.size() != 3) continue;
                            it->second.push_back({static_cast<int>(pos->numbers[0]), static_cast<int>(pos->numbers[1]), static_cast<int>(pos->numbers[2])});
                        }
                    }
                }
            }
            for (const auto& p : it->second)
                if (std::abs(p[0] - x) <= reach && std::abs(p[2] - z) <= reach) out.push_back(p);
        }
    }
    return out;
}

void GameChunks::take(ChunkPos pos) {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    taken_.insert(pos);
}
void GameChunks::giveBack(ChunkPos pos) {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    taken_.erase(pos);
}
bool GameChunks::taken(ChunkPos pos) const {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return taken_.contains(pos);
}

NbtTag GameChunks::entities(int chunkX, int chunkZ) {
    NbtTag none = NbtTag::ofList({});
    if (entitiesTaken({chunkX, chunkZ})) return none;
    const std::vector<unsigned char> bytes = record("entities", chunkX, chunkZ);
    if (bytes.empty()) return entitiesAsSaved(chunkX, chunkZ);
    NbtPart part;
    part.keep = [](std::string_view, int) { return true; };
    auto root = parseNbt(bytes.data(), bytes.size(), part);
    if (root) upgradeEntityChunk(*root);
    const NbtTag* list = root ? root->get("Entities") : nullptr;
    if (list == nullptr) return complain("the entities of chunk " + std::to_string(chunkX) + " " + std::to_string(chunkZ) + " are damaged"), none;
    return *list;
}
void GameChunks::takeEntities(ChunkPos pos) {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    entitiesTaken_.insert(pos);
}
bool GameChunks::entitiesTaken(ChunkPos pos) const {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return entitiesTaken_.contains(pos);
}
void GameChunks::closeFiles() {
    const std::lock_guard<std::mutex> lock(filesMutex_);
    regions_.clear();
}

namespace {
NbtTag chunkList(const std::unordered_set<ChunkPos, ChunkPosHash>& chunks, const std::unordered_set<ChunkPos, ChunkPosHash>& without) {
    NbtTag out;
    for (const ChunkPos& p : chunks)
        if (!without.contains(p)) out.type = Type::IntArray, out.numbers.push_back(p.x), out.numbers.push_back(p.z);
    return out;
}
std::unordered_set<ChunkPos, ChunkPosHash> chunkSet(const NbtTag& tag) {
    std::unordered_set<ChunkPos, ChunkPosHash> out;
    for (std::size_t i = 0; i + 1 < tag.numbers.size(); i += 2) out.insert({static_cast<int>(tag.numbers[i]), static_cast<int>(tag.numbers[i + 1])});
    return out;
}
}  // namespace

NbtTag GameChunks::entitiesTakenToNbt() const {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return chunkList(entitiesTaken_, {});
}
void GameChunks::entitiesTakenFromNbt(const NbtTag& tag) {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    entitiesTaken_ = chunkSet(tag);
}

NbtTag GameChunks::takenToNbt(const std::unordered_set<ChunkPos, ChunkPosHash>& without) const {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    return chunkList(taken_, without);
}

void GameChunks::takenFromNbt(const NbtTag& tag) {
    const std::lock_guard<std::mutex> lock(stateMutex_);
    taken_ = chunkSet(tag);
}

// ---------------------------------------------------------------------------------------------------------------
// Items and block entities

ItemStack stackFromGame(const NbtTag& item) {
    NbtTag t = NbtTag::compound();
    t.put("id", NbtTag::ofString(item.getString("id"))).put("count", i32(item.getInt("count", 1)));
    NbtTag rest = NbtTag::compound();
    if (const NbtTag* components = item.get("components")) {
        for (const auto& [name, value] : components->fields) {
            if (name == "minecraft:damage") t.put("damage", i32(value.integer));
            else if (name == "minecraft:custom_name" && value.type == Type::String) t.put("name", value);
            else rest.put(name, value);
        }
    }
    if (!rest.fields.empty()) t.put("components", std::move(rest));
    ItemStack stack = stackFromNbt(t);
    if (stack.isEmpty()) {
        static std::mutex mutex;
        static std::unordered_set<std::string> said;
        const std::lock_guard<std::mutex> lock(mutex);
        if (said.size() < 200 && said.insert(item.getString("id")).second) log::line("the game's world: no item %s here: left out\n", item.getString("id").c_str());
    }
    return stack;
}

std::vector<std::pair<int, ItemStack>> slotsFromGame(const NbtTag* list) {
    std::vector<std::pair<int, ItemStack>> out;
    for (std::size_t i = 0; list != nullptr && i < list->items.size(); ++i)
        if (ItemStack stack = stackFromGame(list->items[i]); !stack.isEmpty()) out.emplace_back(static_cast<int>(list->items[i].getInt("Slot")), std::move(stack));
    return out;
}

// The kinds /data and /setblock do not reach (blockEntityKindOf) but a world holds.
StorageKind kindInWorld(std::string_view block) {
    if (block == "jukebox") return StorageKind::Jukebox;
    if (block == "lectern") return StorageKind::Lectern;
    if (block == "chiseled_bookshelf") return StorageKind::Bookshelf;
    if (block == "beacon") return StorageKind::Beacon;
    if (block == "conduit") return StorageKind::Conduit;
    if (block == "potent_sulfur") return StorageKind::PotentSulfur;
    if (block == "suspicious_sand" || block == "suspicious_gravel") return StorageKind::Brushable;
    if (block.ends_with("copper_golem_statue")) return StorageKind::Statue;
    return isShelfBlock(block) ? StorageKind::Shelf : blockEntityKindOf(block);
}

namespace {
int beaconPower(const std::string& effect) {
    for (const auto& tier : kBeaconTiers)
        for (const BeaconPower& p : tier)
            if (p.name != nullptr && plain(effect) == p.name) return p.code;
    return 0;
}
}  // namespace

bool takeOverBlockEntity(const NbtTag& e, BlockStorages& to, worldgen::ChunkExtras& rest) {
    const int x = static_cast<int>(e.getInt("x")), y = static_cast<int>(e.getInt("y")), z = static_cast<int>(e.getInt("z"));
    const std::string block = e.getString("id");
    if (block == "trial_spawner") {
        const std::string config = plain(e.getString("normal_config"));
        if (!config.empty()) rest.loot.push_back({x, y, z, "trial_spawner:" + config, nullptr});
        return !config.empty();
    }
    if (block == "end_gateway") {
        const NbtTag* exit = e.get("exit_portal");
        if (exit == nullptr || exit->numbers.size() != 3) return false;
        rest.gateways.push_back({x, y, z, {static_cast<int>(exit->numbers[0]), static_cast<int>(exit->numbers[1]), static_cast<int>(exit->numbers[2])}, e.getBool("ExactTeleport")});
        return true;
    }
    const StorageKind kind = kindInWorld(block);
    if (kind == StorageKind::None || kind == StorageKind::EnderChest || to.find({x, y, z}) != nullptr) return false;
    if (const std::string table = plain(e.getString("LootTable")); !table.empty()) {  // (rolled by us, as for a chest we generated)
        rest.loot.push_back({x, y, z, (kind == StorageKind::Brushable ? "archaeology:" : "") + table, nullptr});
        return true;
    }
    const auto slots = slotsFromGame(e.get("Items"));
    // (nothing to keep of an empty chest: it gets its storage when it is opened)
    if ((kind == StorageKind::Chest || kind == StorageKind::Barrel || kind == StorageKind::Brushable) && slots.empty() && e.get("CustomName") == nullptr) return false;

    BlockStorage& s = to.ensure({x, y, z}, kind);
    for (const auto& [slot, stack] : slots)
        if (slot >= 0 && slot < s.items.size()) s.items.item(slot) = stack;
    if (const NbtTag* one = e.get(kind == StorageKind::Jukebox ? "RecordItem" : kind == StorageKind::Lectern ? "Book" : "item"); one != nullptr && s.items.size() == 1) s.items.item(0) = stackFromGame(*one);
    const auto number = [&](const char* key) { return static_cast<int>(e.getInt(key)); };
    const auto times = [&](const char* key, std::array<int, 4>& out) {
        if (const NbtTag* list = e.get(key))
            for (std::size_t i = 0; i < 4 && i < list->numbers.size(); ++i) out[i] = static_cast<int>(list->numbers[i]);
    };
    if (isFurnaceKind(kind)) {
        s.furnace.litTimeRemaining = number("lit_time_remaining"), s.furnace.litTotalTime = number("lit_total_time");
        s.furnace.cookingProgress = number("cooking_time_spent"), s.furnace.cookingTotalTime = number("cooking_total_time");
        if (const NbtTag* used = e.get("RecipesUsed"))
            for (const auto& [id, count] : used->fields) s.furnace.recipesUsed[plain(id)] = static_cast<int>(count.integer);
    } else if (kind == StorageKind::BrewingStand) {
        s.brewing.fuel = number("Fuel"), s.brewing.brewTime = number("BrewTime");
        s.brewing.ingredient = s.items.item(3).item;
    } else if (kind == StorageKind::Campfire) {
        times("CookingTimes", s.timer), times("CookingTotalTimes", s.timerTotal);
    } else if (kind == StorageKind::Lectern) {
        s.data.put("page", i32(e.getInt("Page")));
    } else if (kind == StorageKind::Beacon) {
        s.data.put("primary", i32(beaconPower(e.getString("primary_effect")))).put("secondary", i32(beaconPower(e.getString("secondary_effect"))));
    } else if (kind == StorageKind::Dispenser) {  // (a crafter's slots that are switched off)
        if (const NbtTag* off = e.get("disabled_slots"))
            for (const std::int64_t slot : off->numbers) s.disabledSlots = static_cast<std::uint16_t>(s.disabledSlots | 1u << (slot & 15));
    } else if (kind == StorageKind::Spawner) {
        s.timer[0] = std::max(0, number("Delay"));
    }
    // The rest is kept under the game's own names, which Firecrest's kinds read too (a sign's text, a banner's patterns, a spawner's mob, a vault's config).
    static constexpr const char* kElsewhere[] = {"x", "y", "z", "id", "components", "keepPacked", "Items", "item", "RecordItem", "Book", "Page", "primary_effect", "secondary_effect", "Levels", "CookingTimes",
                                                 "CookingTotalTimes", "RecipesUsed", "lit_time_remaining", "lit_total_time", "cooking_time_spent", "cooking_total_time", "Fuel", "BrewTime", "disabled_slots",
                                                 "ticks_since_song_started", "TransferCooldown", "LootTableSeed", "server_data", "shared_data", "Delay"};
    for (const auto& [key, value] : e.fields)
        if (std::find(std::begin(kElsewhere), std::end(kElsewhere), key) == std::end(kElsewhere)) s.data.put(key, value);
    if (const NbtTag* sherds = e.get("sherds"); sherds != nullptr && sherds->type == Type::Compound) {  // (26.4.1 names the sides; ours is the list it was)
        std::vector<NbtTag> list;
        for (const char* side : {"back", "left", "right", "front"}) {
            const NbtTag* item = sherds->get(side);
            list.push_back(NbtTag::ofString(item != nullptr ? item->getString("id", "minecraft:brick") : "minecraft:brick"));
        }
        s.data.put("sherds", NbtTag::ofList(std::move(list)));
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The world

namespace {
// The way the first chunk of the world's files is packed; 0: there is none.
int packingOf(const fs::path& regions) {
    std::error_code ec;
    for (fs::directory_iterator it(regions, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != ".mca") continue;
        std::ifstream in(it->path(), std::ios::binary);
        std::vector<unsigned char> table(4096);
        if (!in.read(reinterpret_cast<char*>(table.data()), 4096)) continue;
        for (std::size_t i = 0; i < 4096; i += 4) {
            const std::uint32_t sector = static_cast<std::uint32_t>(table[i]) << 16 | static_cast<std::uint32_t>(table[i + 1]) << 8 | table[i + 2];
            char packing = 0;
            if (sector < 2) continue;
            if (in.seekg(static_cast<std::streamoff>(sector) * 4096 + 4) && in.get(packing)) return packing & 127;
            break;
        }
    }
    return 0;
}
}  // namespace

void describeGameWorld(const fs::path& worldDir, const NbtTag& data, const NbtTag* generation, LevelInfo& info) {
    const auto version = static_cast<int>(data.getInt("DataVersion"));
    const NbtTag* named = data.get("Version");
    const std::string name = named != nullptr ? named->getString("Name") : std::string();
    if (version < kCurrentDataVersion) {
        info.unreadable = "It was last played in an older version of the game" + (name.empty() ? "" : " (" + name + ")") + ".";
        info.oldVersion = name.empty() ? "an older version" : name;
        return;
    }
    if (version > kCurrentDataVersion) {
        info.unreadable = "It was played in a newer version of the game" + (name.empty() ? "" : " (" + name + ")") + ".";
        return;
    }
    const NbtTag* dimensions = generation != nullptr ? generation->get("dimensions") : nullptr;
    const auto generator = [&](const char* dimension) {
        const NbtTag* d = dimensions != nullptr ? dimensions->get(dimension) : nullptr;
        return d != nullptr ? d->get("generator") : nullptr;
    };
    const NbtTag* ground = generator("minecraft:overworld");
    if (ground == nullptr) {
        info.unreadable = "Its world_gen_settings.dat is missing or damaged.";
        return;
    }
    const auto settingsOf = [](const NbtTag* g) { return g == nullptr || full(g->getString("type")) != "minecraft:noise" ? std::string() : full(g->getString("settings")); };
    const NbtTag* source = ground->get("biome_source");
    const std::string settings = settingsOf(ground), sourceType = source != nullptr ? full(source->getString("type")) : std::string();
    bool known = true;
    if (full(ground->getString("type")) == "minecraft:flat" && ground->get("settings") != nullptr) {
        info.style = TerrainStyle::Flat;
        const NbtTag* flat = ground->get("settings");
        if (const NbtTag* layers = flat->get("layers"))
            for (const NbtTag& l : layers->items) info.flat += (info.flat.empty() ? "" : ",") + std::to_string(l.getInt("height", 1)) + "*" + l.getString("block", "minecraft:air");
        info.flat += ";" + flat->getString("biome", "minecraft:plains");
    } else if (sourceType == "minecraft:fixed" && settings == "minecraft:overworld") {
        info.preset = "minecraft:single_biome_surface", info.singleBiome = source->getString("biome", "minecraft:plains");
    } else if (sourceType == "minecraft:multi_noise" && full(source->getString("preset")) == "minecraft:overworld" && settings == "minecraft:amplified") {
        info.style = TerrainStyle::Amplified;
    } else if (sourceType == "minecraft:multi_noise" && full(source->getString("preset")) == "minecraft:overworld" && settings == "minecraft:large_biomes") {
        info.preset = "minecraft:large_biomes";
    } else {
        known = sourceType == "minecraft:multi_noise" && full(source->getString("preset")) == "minecraft:overworld" && settings == "minecraft:overworld";
    }
    if (!known || settingsOf(generator("minecraft:the_nether")) != "minecraft:nether" || settingsOf(generator("minecraft:the_end")) != "minecraft:end") {
        info.unreadable = "Its land is made in a way Firecrest does not know.";
        return;
    }
    if (const int packing = packingOf(worldDir / "dimensions" / "minecraft" / "overworld" / "region"); packing > 3) {
        info.unreadable = "Its files are packed with LZ4 or in a way of their own (region-file-compression), which Firecrest cannot read.";
        return;
    }
    info.fromGame = true;
    info.neighbours = true;
    info.bonusChest = false;  // (the game has put it there)
    if (const NbtTag* spawn = data.get("spawn"))
        if (const NbtTag* pos = spawn->get("pos"); pos != nullptr && pos->numbers.size() == 3)
            info.spawn = std::array<double, 3>{static_cast<double>(pos->numbers[0]) + 0.5, static_cast<double>(pos->numbers[1]), static_cast<double>(pos->numbers[2]) + 0.5};
    if (const NbtTag* id = data.get("singleplayer_uuid"); id != nullptr && id->numbers.size() == 4) {
        char text[40];
        const auto n = [&](std::size_t i) { return static_cast<unsigned>(id->numbers[i] & 0xFFFFFFFF); };
        std::snprintf(text, sizeof text, "%08x-%04x-%04x-%04x-%04x%08x", n(0), n(1) >> 16, n(1) & 0xFFFF, n(2) >> 16, n(2) & 0xFFFF, n(3));
        info.player = text;
    }
    if (const NbtTag* features = data.get("enabled_features"))
        for (const NbtTag& f : features->items) info.tradeRebalance = info.tradeRebalance || f.text == "minecraft:trade_rebalance";
}

namespace {
void readPlayer(const NbtTag& p, GameSave& out) {
    WorldSave& save = out.save;
    SavedPlayer& s = save.player;
    save.hasPlayer = true;
    out.dimension = p.getString("Dimension", "minecraft:overworld");
    if (const NbtTag* pos = p.get("Pos"); pos != nullptr && pos->items.size() == 3) s.x = pos->items[0].real, s.y = pos->items[1].real, s.z = pos->items[2].real;
    if (const NbtTag* rot = p.get("Rotation"); rot != nullptr && rot->items.size() == 2) s.yaw = static_cast<float>(rot->items[0].real), s.pitch = static_cast<float>(rot->items[1].real);
    s.health = static_cast<float>(p.getDouble("Health", 20));
    s.food = static_cast<int>(p.getInt("foodLevel", 20));
    s.saturation = static_cast<float>(p.getDouble("foodSaturationLevel", 5));
    s.level = static_cast<int>(p.getInt("XpLevel"));
    s.progress = static_cast<float>(p.getDouble("XpP"));
    s.selectedSlot = static_cast<int>(p.getInt("SelectedItemSlot"));
    s.gameType = static_cast<int>(p.getInt("playerGameType", -1));
    if (const NbtTag* abilities = p.get("abilities")) s.flying = abilities->getBool("flying");
    if (const NbtTag* tags = p.get("Tags"))
        for (const NbtTag& t : tags->items) s.tags.push_back(t.text);
    if (const NbtTag* book = p.get("recipeBook"))
        if (const NbtTag* recipes = book->get("recipes"))
            for (const NbtTag& r : recipes->items) s.recipes.push_back(plain(r.text));
    s.inventory = slotsFromGame(p.get("Inventory"));
    if (const NbtTag* worn = p.get("equipment")) {
        static constexpr const char* kNames[] = {"feet", "legs", "chest", "head", "offhand"};
        for (int i = 0; i < 5; ++i)
            if (const NbtTag* item = worn->get(kNames[i]))
                if (ItemStack stack = stackFromGame(*item); !stack.isEmpty()) s.inventory.emplace_back(36 + i, std::move(stack));
    }
    save.enderChest = slotsFromGame(p.get("EnderItems"));
    save.seenCredits = p.getBool("seenCredits");
    if (const NbtTag* effects = p.get("active_effects")) {
        save.effects = *effects;
        for (NbtTag& e : save.effects.items) e.put("id", NbtTag::ofString(plain(e.getString("id"))));
    }
    // (Firecrest keeps these beside the weather: GameSession::save)
    save.weather.put("EnchantmentSeed", i32(p.getInt("XpSeed")));
    if (const NbtTag* w = p.get("warden_spawn_tracker"))
        save.weather.put("WardenWarningLevel", i32(w->getInt("warning_level"))).put("WardenCooldown", i32(w->getInt("cooldown_ticks"))).put("WardenTicksSinceWarning", i32(w->getInt("ticks_since_last_warning")));
    const auto place = [&](const char* key, const char* prefix) -> std::string {
        const NbtTag* at = p.get(key);
        const NbtTag* pos = at != nullptr ? at->get("pos") : nullptr;
        if (pos == nullptr || pos->numbers.size() != 3) return {};
        for (std::size_t i = 0; i < 3; ++i) save.weather.put(std::string(prefix) + "XYZ"[i], i32(pos->numbers[i]));
        return at->getString("dimension", "minecraft:overworld");
    };
    if (const std::string d = place("respawn", "Bed"); !d.empty()) save.weather.put("BedAnchor", i32(d == "minecraft:the_nether" ? 1 : 0));
    if (const NbtTag* ridden = p.get("RootVehicle"))
        if (const NbtTag* e = ridden->get("Entity")) out.along.items.push_back(*e);
    for (const char* side : {"ShoulderEntityLeft", "ShoulderEntityRight"})
        if (const NbtTag* e = p.get(side); e != nullptr && !e->fields.empty()) out.along.items.push_back(*e);
    if (const std::string d = place("LastDeathLocation", "Death"); !d.empty()) save.weather.put("DeathDimension", i32(d == "minecraft:the_nether" ? 1 : d == "minecraft:the_end" ? 2 : 0));
}

nlohmann::json readJson(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
}
}  // namespace

std::optional<NbtTag> readGameMap(const fs::path& worldDir, int id) {
    NbtTag m = dataOf(worldDir / "data" / "minecraft" / "maps" / (std::to_string(id) + ".dat"));
    if (m.get("colors") == nullptr) return std::nullopt;
    upgradeMap(m);
    const std::string in = m.getString("dimension", "minecraft:overworld");
    m.put("dimension", i32(in == "minecraft:the_nether" ? 1 : in == "minecraft:the_end" ? 2 : 0));
    std::vector<NbtTag> banners;
    if (const NbtTag* list = m.get("banners"))
        for (const NbtTag& b : list->items) {
            const NbtTag* pos = b.get("pos");
            if (pos == nullptr || pos->numbers.size() != 3) continue;
            const NbtTag* name = b.get("name");
            banners.push_back(NbtTag::compound().put("x", i32(pos->numbers[0])).put("y", i32(pos->numbers[1])).put("z", i32(pos->numbers[2])).put("color", NbtTag::ofString(b.getString("color", "white"))).put("name", NbtTag::ofString(name != nullptr ? name->type == Type::String ? name->text : name->getString("text") : "")));
        }
    m.put("banners", NbtTag::ofList(std::move(banners)));
    return m;
}

int nextGameMap(const fs::path& worldDir) { return static_cast<int>(dataOf(worldDir / "data" / "minecraft" / "maps" / "last_id.dat").getInt("map", -1)) + 1; }

std::string gamePlayer(const fs::path& worldDir, const LevelInfo& info, const std::string& account) {
    std::string who;
    std::error_code ec;
    for (const std::string& id : {info.player, account})
        if (who.empty() && !id.empty() && fs::exists(worldDir / "players" / "data" / (id + ".dat"), ec)) who = id;
    if (who.empty()) {
        int found = 0;
        for (fs::directory_iterator it(worldDir / "players" / "data", ec), end; !ec && it != end; it.increment(ec))
            if (it->path().extension() == ".dat") ++found, who = it->path().stem().string();
        if (found != 1) who.clear();
    }
    return who;
}

GameSave readGameSave(const fs::path& worldDir, const LevelInfo& info, const std::string& account) {
    GameSave out;
    WorldSave& save = out.save;
    const fs::path data = worldDir / "data" / "minecraft", dimensions = worldDir / "dimensions" / "minecraft";
    const auto level = readNbtFile(worldDir / "level.dat");
    if (const NbtTag* d = level ? level->get("Data") : nullptr) {
        save.gameTime = d->getInt("Time");
        if (const NbtTag* difficulty = d->get("difficulty_settings")) {
            static constexpr const char* kNames[] = {"peaceful", "easy", "normal", "hard"};
            for (int i = 0; i < 4; ++i)
                if (difficulty->getString("difficulty") == kNames[i]) save.difficulty = i;
        }
    }
    save.dayTime = save.gameTime;
    if (const NbtTag clocks = dataOf(data / "world_clocks.dat"); const NbtTag* c = clocks.get("minecraft:overworld")) save.dayTime = c->getInt("total_ticks", save.dayTime);

    const NbtTag weather = dataOf(data / "weather.dat"), trader = dataOf(data / "wandering_trader.dat");
    Weather w;
    w.clearTime = static_cast<int>(weather.getInt("clear_weather_time")), w.rainTime = static_cast<int>(weather.getInt("rain_time")), w.thunderTime = static_cast<int>(weather.getInt("thunder_time"));
    w.raining = weather.getBool("raining"), w.thundering = weather.getBool("thundering");
    w.rainLevel = w.raining ? 1.0f : 0.0f, w.thunderLevel = w.raining && w.thundering ? 1.0f : 0.0f;
    save.weather = w.toNbt();
    save.weather.put("WanderingTraderSpawnDelay", i32(trader.getInt("spawn_delay", 24000))).put("WanderingTraderSpawnChance", i32(trader.getInt("spawn_chance", 25)));

    if (const NbtTag b = dataOf(dimensions / "overworld" / "data" / "minecraft" / "world_border.dat"); !b.fields.empty()) {
        WorldBorder border;
        border.centerX = b.getDouble("center_x"), border.centerZ = b.getDouble("center_z");
        border.fromSize = b.getDouble("size", WorldBorder::kMaxSize);
        border.lerpTotal = border.lerpLeft = b.getInt("lerp_time");
        border.toSize = border.lerpLeft > 0 ? b.getDouble("lerp_target", border.fromSize) : border.fromSize;
        border.damagePerBlock = b.getDouble("damage_per_block", 0.2), border.safeZone = b.getDouble("safe_zone", 5.0);
        border.warningBlocks = static_cast<int>(b.getInt("warning_blocks", 5)), border.warningTime = static_cast<int>(b.getInt("warning_time", 15));
        save.border = border.toNbt();
    }
    for (const auto& [rule, value] : dataOf(data / "game_rules.dat").fields)
        save.gameRules[plain(rule)] = value.type == Type::Byte ? (value.integer != 0 ? "true" : "false") : std::to_string(value.integer);

    const NbtTag fight = dataOf(dimensions / "the_end" / "data" / "minecraft" / "ender_dragon_fight.dat");
    if (fight.getBool("previously_killed")) {
        if (fight.getBool("dragon_killed", true)) save.dragonState = 2;  // (else it was made to come back)
        if (const NbtTag* left = fight.get("gateways")) save.dragonGateways = std::clamp(20 - static_cast<int>(std::max(left->items.size(), left->numbers.size())), 1, 20);
    }

    save.maps = NbtTag::compound().put("next", i32(nextGameMap(worldDir)));  // (the maps themselves are read when they are looked at)
    if (NbtTag board = dataOf(data / "scoreboard.dat"); !board.fields.empty()) {
        for (auto& [key, list] : board.fields)
            for (NbtTag& e : list.items) {
                for (const char* name : {"DisplayName", "MemberNamePrefix", "MemberNameSuffix", "display"})
                    if (const NbtTag* text = e.get(name); text != nullptr && text->type == Type::Compound) e.put(name, NbtTag::ofString(wordsOf(*text)));
                if (const NbtTag* format = e.get("format"); format != nullptr && format->type == Type::Compound) e.put("format", NbtTag::ofString(toSnbt(*format)));
            }
        save.weather.put("Scoreboard", std::move(board));
    }
    if (const NbtTag bars = dataOf(data / "custom_boss_events.dat"); !bars.fields.empty()) {
        std::vector<NbtTag> list;
        for (const auto& [id, bar] : bars.fields) {
            NbtTag b = bar;
            if (const NbtTag* name = bar.get("Name")) b.put("Name", NbtTag::ofString(wordsOf(*name)));
            if (const NbtTag* players = bar.get("Players")) b.put("Player", NbtTag::ofBool(!players->items.empty()));
            list.push_back(std::move(b.put("id", NbtTag::ofString(id))));
        }
        save.weather.put("Bossbars", NbtTag::ofList(std::move(list)));
    }
    if (const NbtTag numbers = dataOf(data / "random_sequences.dat"); numbers.get("sequences") != nullptr) {
        NbtTag all = NbtTag::compound();
        if (numbers.getInt("salt") != 0 || !numbers.getBool("include_world_seed", true) || !numbers.getBool("include_sequence_id", true))
            all.put("start", NbtTag::compound().put("salt", NbtTag::ofInteger(Type::Long, numbers.getInt("salt"))).put("world_seed", NbtTag::ofBool(numbers.getBool("include_world_seed", true))).put("id", NbtTag::ofBool(numbers.getBool("include_sequence_id", true))));
        for (const auto& [id, s] : numbers.get("sequences")->fields)
            if (const NbtTag* two = s.get("source"); two != nullptr && two->numbers.size() == 2)
                all.put(id, NbtTag::compound().put("lo", NbtTag::ofInteger(Type::Long, two->numbers[0])).put("hi", NbtTag::ofInteger(Type::Long, two->numbers[1])));
        save.weather.put("RandomSequences", std::move(all));
    }
    {
        std::error_code ec;
        save.storage = NbtTag::compound();
        for (fs::directory_iterator it(worldDir / "data", ec), end; !ec && it != end; it.increment(ec)) {
            const NbtTag held = dataOf(it->path() / "command_storage.dat");
            if (const NbtTag* contents = held.get("contents"))
                for (const auto& [path, value] : contents->fields) save.storage.put(it->path().filename().string() + ":" + path, value);
        }
    }

    const std::string who = gamePlayer(worldDir, info, account);
    if (who.empty()) return out;
    if (auto p = readNbtFile(worldDir / "players" / "data" / (who + ".dat"))) upgradePlayer(*p, static_cast<int>(p->getInt("DataVersion"))), readPlayer(*p, out);
    try {
        const nlohmann::json stats = readJson(worldDir / "players" / "stats" / (who + ".json")), done = readJson(worldDir / "players" / "advancements" / (who + ".json"));
        if (stats.is_object() && stats.contains("stats"))
            for (const auto& [group, list] : stats["stats"].items())
                for (const auto& [id, count] : list.items()) save.stats[plain(group) + "/" + plain(id)] = count.get<std::int64_t>();
        if (done.is_object())
            for (const auto& [id, a] : done.items())
                if (a.is_object() && a.value("done", false) && plain(id).rfind("recipes/", 0) != 0) save.advancements.push_back(plain(id));
    } catch (const nlohmann::json::exception& e) {
        log::line("the game's world: its statistics or advancements could not be read (%s)\n", e.what());
    }
    log::line("the game's world: player %s in %s at %.1f %.1f %.1f\n", who.c_str(), out.dimension.c_str(), save.player.x, save.player.y, save.player.z);
    return out;
}

}  // namespace falcon
