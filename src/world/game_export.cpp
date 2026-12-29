#include "falcon/world/game_export.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/replace_file.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/game_entities.hpp"
#include "falcon/world/old_worlds.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/world/world_border.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <fstream>
#include <set>
#include <stdexcept>
#include <unordered_map>

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);  // (stb_image_write)

namespace falcon {
namespace fs = std::filesystem;
using Type = NbtTag::Type;
namespace {

std::string plain(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }
std::string full(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }
NbtTag num(Type type, std::int64_t v) { return NbtTag::ofInteger(type, v); }
NbtTag i32(std::int64_t v) { return num(Type::Int, v); }
NbtTag str(std::string s) { return NbtTag::ofString(std::move(s)); }
NbtTag real(Type type, double v) {
    NbtTag t;
    t.type = type, t.real = v;
    return t;
}
NbtTag array(Type type, std::vector<std::int64_t> v) {
    NbtTag t;
    t.type = type, t.numbers = std::move(v);
    return t;
}
NbtTag* field(NbtTag& t, std::string_view key) {
    for (auto& [name, value] : t.fields)
        if (name == key) return &value;
    return nullptr;
}
void drop(NbtTag& t, std::initializer_list<std::string_view> keys) {
    std::erase_if(t.fields, [&](const auto& f) { return std::find(keys.begin(), keys.end(), f.first) != keys.end(); });
}

std::optional<NbtTag> readNbtFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    const std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    return bytes.empty() ? std::nullopt : parseNbt(bytes);
}
// Whole beside the old one, then in its place; `keep`: the old one stays as <file>_old, as the game keeps its own.
void writeNbtFile(const fs::path& file, const NbtTag& root, bool keep = false) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path fresh = file;
    fresh += "_new";
    {
        std::ofstream out(fresh, std::ios::binary);
        writeNbtGzip(out, root);
        out.flush();
        if (!out) throw std::runtime_error("could not write " + file.filename().string());
    }
    if (keep) {
        fs::path old = file;
        old += "_old";
        replaceFile(file, old, ec);
    }
    replaceFile(fresh, file, ec);
    if (ec) throw std::runtime_error("could not put " + file.filename().string() + " in its place");
}
void writeText(const fs::path& file, const std::string& text) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    fs::path fresh = file;
    fresh += "_new";
    {
        std::ofstream out(fresh, std::ios::binary);
        out << text << std::flush;
        if (!out) throw std::runtime_error("could not write " + file.filename().string());
    }
    replaceFile(fresh, file, ec);
    if (ec) throw std::runtime_error("could not put " + file.filename().string() + " in its place");
}

// ---- what a chunk holds, as a number

class Digest {
public:
    void add(std::uint64_t v) { h_ = (h_ ^ v) * 0x100000001B3ull, h_ ^= h_ >> 29; }
    void add(std::string_view s) {
        for (const char c : s) add(static_cast<std::uint64_t>(static_cast<unsigned char>(c)));
        add(s.size());
    }
    void add(const NbtTag& t) {
        add(static_cast<std::uint64_t>(t.type));
        if (t.isInteger()) add(static_cast<std::uint64_t>(t.integer));
        else if (t.type == Type::Float || t.type == Type::Double) add(static_cast<std::uint64_t>(std::llround(t.real * 4096.0)));
        add(t.text);
        for (const NbtTag& i : t.items) add(i);
        for (const auto& [k, v] : t.fields) add(k), add(v);
        for (const std::int64_t n : t.numbers) add(static_cast<std::uint64_t>(n));
    }
    [[nodiscard]] std::int64_t value() const { return static_cast<std::int64_t>(h_); }

private:
    std::uint64_t h_ = 0xCBF29CE484222325ull;
};

// ---- blocks

std::string stateText(const NbtTag& entry) {
    std::string text = entry.type == Type::String ? entry.text : entry.getString("id", entry.getString(""));
    if (const NbtTag* properties = entry.get("properties"); properties != nullptr && !properties->fields.empty()) {
        text += '[';
        for (const auto& [k, v] : properties->fields) text += k + "=" + v.text + ",";
        text.back() = ']';
    }
    return text;
}

// A palette as the game writes it: names, or {id, properties} for a state with properties (a plain name among those as {"": name}).
NbtTag paletteOf(const std::vector<Block>& states, const BlockRegistry& registry) {
    const bool compounds = std::any_of(states.begin(), states.end(), [&](Block b) { return !registry.type(b).properties.empty(); });
    std::vector<NbtTag> out;
    for (const Block b : states) {
        const auto& type = registry.type(b);
        if (!compounds) {
            out.push_back(str(full(type.name)));
        } else if (type.properties.empty()) {
            out.push_back(NbtTag::compound().put("", str(full(type.name))));
        } else {
            NbtTag props = NbtTag::compound();
            for (const auto& p : type.properties) props.put(p.name, str(std::string(registry.get(b, p.name))));
            out.push_back(NbtTag::compound().put("id", str(full(type.name))).put("properties", std::move(props)));
        }
    }
    return NbtTag::ofList(std::move(out));
}

int bitsFor(std::size_t kinds, int least) {
    int bits = least;
    while ((std::size_t{1} << bits) < kinds) ++bits;
    return bits;
}
// `bits` each, none across two longs.
NbtTag packed(const std::vector<std::uint16_t>& indices, int bits) {
    const auto each = static_cast<std::size_t>(64 / bits);
    std::vector<std::int64_t> words((indices.size() + each - 1) / each);
    for (std::size_t i = 0; i < indices.size(); ++i) words[i / each] = static_cast<std::int64_t>(static_cast<std::uint64_t>(words[i / each]) | static_cast<std::uint64_t>(indices[i]) << (i % each * static_cast<std::size_t>(bits)));
    return array(Type::LongArray, std::move(words));
}

using Changes = std::vector<std::pair<std::array<int, 3>, Block>>;

// Puts the blocks into the saved chunk and leaves everything else of it as it was, blocks Firecrest does not know too. `was`: what stood where they went.
int patchBlocks(NbtTag& chunk, const Changes& blocks, const BlockRegistry& registry, std::vector<std::string>& was) {
    NbtTag* sections = field(chunk, "sections");
    if (sections == nullptr) return 0;
    int changed = 0;
    for (NbtTag& s : sections->items) {
        const int y0 = static_cast<int>(s.getInt("Y")) * 16;
        NbtTag* states = field(s, "block_states");
        NbtTag* palette = states != nullptr ? field(*states, "palette") : nullptr;
        if (palette == nullptr || palette->items.empty()) continue;
        std::vector<std::optional<Block>> known;
        std::vector<std::uint16_t> indices;
        bool touched = false;
        for (const auto& [at, block] : blocks) {
            if (at[1] < y0 || at[1] >= y0 + 16) continue;
            if (indices.empty()) {  // (unpacked at the section's first edit)
                for (const NbtTag& e : palette->items) known.push_back(registry.parse(stateText(e)));
                const NbtTag* data = states->get("data");
                const int bits = bitsFor(palette->items.size(), 4), each = 64 / bits;
                indices.assign(4096, 0);
                for (int i = 0; data != nullptr && i < 4096 && static_cast<std::size_t>(i / each) < data->numbers.size(); ++i)
                    indices[static_cast<std::size_t>(i)] = static_cast<std::uint16_t>((static_cast<std::uint64_t>(data->numbers[static_cast<std::size_t>(i / each)]) >> (i % each * bits)) & ((1ull << bits) - 1));
            }
            std::uint16_t& cell = indices[static_cast<std::size_t>((at[1] - y0) * 256 + (at[2] & 15) * 16 + (at[0] & 15))];
            if (cell < known.size() && known[cell] == block) continue;
            if (cell < palette->items.size()) was.push_back(plain(palette->items[cell].type == Type::String ? palette->items[cell].text : palette->items[cell].getString("id", palette->items[cell].getString(""))));
            std::size_t to = 0;
            while (to < known.size() && known[to] != block) ++to;
            if (to == known.size()) {
                palette->items.push_back(paletteOf({block}, registry).items.front());
                known.emplace_back(block);
            }
            cell = static_cast<std::uint16_t>(to);
            touched = true, ++changed;
        }
        if (!touched) continue;
        if (std::any_of(palette->items.begin(), palette->items.end(), [](const NbtTag& e) { return e.type == Type::Compound; }))  // (a list holds one kind)
            for (NbtTag& e : palette->items)
                if (e.type == Type::String) e = NbtTag::compound().put("", str(e.text));
        const int bits = bitsFor(palette->items.size(), 4);
        states->put("data", packed(indices, bits));
    }
    return changed;
}

// The whole chunk as the game saves it. No heightmaps and no light: the game makes both when it reads a chunk without them.
// ponytail: a structure's bookkeeping is not written (a village that goes on into chunks the game has not made yet ends at this one), and the game's biome of
// every block is that of its 4 x 4 x 4 cell, without the frayed edges.
NbtTag wholeChunk(int cx, int cz, const Chunk& chunk, int dimension, const std::vector<std::string>& biomeNames, const std::string& onlyBiome, const BlockRegistry& registry, std::vector<NbtTag> blockEntities) {
    std::vector<NbtTag> sections;
    std::array<Block, 4096> blocks{};
    const int from = dimension == 0 ? 0 : 4, to = dimension == 0 ? kSectionCount : 20;  // (the Nether and the End: 0 to 255)
    for (int sy = from; sy < to; ++sy) {
        for (int i = 0; i < 4096; ++i) blocks[static_cast<std::size_t>(i)] = chunk.at(i & 15, kMinY + sy * 16 + (i >> 8), (i >> 4) & 15);
        std::vector<Block> palette;
        std::vector<std::uint16_t> indices(4096);
        std::size_t last = 0;
        for (std::size_t i = 0; i < 4096; ++i) {
            if (last >= palette.size() || palette[last] != blocks[i]) {
                last = static_cast<std::size_t>(std::find(palette.begin(), palette.end(), blocks[i]) - palette.begin());
                if (last == palette.size()) palette.push_back(blocks[i]);
            }
            indices[i] = static_cast<std::uint16_t>(last);
        }
        NbtTag states = NbtTag::compound();
        states.put("palette", paletteOf(palette, registry));
        if (palette.size() > 1) states.put("data", packed(indices, bitsFor(palette.size(), 4)));

        std::vector<NbtTag> biomes;
        std::vector<int> ids;
        if (chunk.biomes) {
            for (std::size_t i = 0; i < 4096; ++i) {  // (26.4 keeps one for every block)
                const int id = chunk.biomes->at(static_cast<int>(i & 15), kMinY + sy * 16 + static_cast<int>(i >> 8), static_cast<int>(i >> 4 & 15));
                auto it = std::find(ids.begin(), ids.end(), id);
                if (it == ids.end()) {
                    ids.push_back(id), it = ids.end() - 1;
                    biomes.push_back(str(static_cast<std::size_t>(id) < biomeNames.size() ? full(biomeNames[static_cast<std::size_t>(id)]) : onlyBiome));
                }
                indices[i] = static_cast<std::uint16_t>(it - ids.begin());
            }
        } else {
            biomes.push_back(str(onlyBiome));
        }
        const std::size_t kinds = biomes.size();
        NbtTag biome = NbtTag::compound();
        biome.put("palette", NbtTag::ofList(std::move(biomes)));
        if (kinds > 1) biome.put("data", packed(indices, bitsFor(kinds, 1)));
        sections.push_back(NbtTag::compound().put("Y", num(Type::Byte, sy + kMinY / 16)).put("block_states", std::move(states)).put("biomes", std::move(biome)));
    }
    NbtTag root = NbtTag::compound();
    root.put("DataVersion", i32(kCurrentDataVersion)).put("xPos", i32(cx)).put("zPos", i32(cz)).put("yPos", i32(from + kMinY / 16)).put("status", str("minecraft:full"));
    root.put("sections", NbtTag::ofList(std::move(sections))).put("block_entities", NbtTag::ofList(std::move(blockEntities)));
    return root;
}

// What a structure's loot of ours (ChunkExtras::Loot) is as the block entity of one nobody has opened.
std::optional<NbtTag> unopened(const worldgen::ChunkExtras::Loot& l) {
    const auto after = [&](std::string_view head) { return l.table.substr(head.size()); };
    NbtTag e = NbtTag::compound();
    if (l.entity || l.table.empty()) return std::nullopt;
    if (l.table.starts_with("archaeology:")) return e.put("LootTable", str(full(after("archaeology:"))));
    if (l.table.starts_with("spawner:")) return setSpawnerMob(e, after("spawner:")), e;
    if (l.table.starts_with("geyser:")) return e;
    if (l.table.starts_with("vault:")) {
        if (auto config = parseSnbt(after("vault:"))) e.put("config", std::move(*config));
        return e;
    }
    if (l.table.starts_with("data:")) return parseSnbt(after("data:"));
    if (l.table.starts_with("trial_spawner:")) {
        const std::string normal = full(after("trial_spawner:"));
        std::string ominous = normal;
        if (const std::size_t at = ominous.rfind("/normal"); at != std::string::npos) ominous.replace(at, 7, "/ominous");
        return e.put("normal_config", str(normal)).put("ominous_config", str(ominous));
    }
    return e.put("LootTable", str(full(l.table)));
}

// What of a block entity Firecrest keeps under a name of its own (GameSession's takeOverBlockEntity does the reading), and what it adds for itself.
constexpr std::string_view kKeptElsewhere[] = {"x", "y", "z", "id", "components", "keepPacked", "Items", "item", "RecordItem", "Book", "Page", "primary_effect", "secondary_effect", "Levels", "CookingTimes",
                                               "CookingTotalTimes", "RecipesUsed", "lit_time_remaining", "lit_total_time", "cooking_time_spent", "cooking_total_time", "Fuel", "BrewTime", "disabled_slots",
                                               "ticks_since_song_started", "TransferCooldown", "server_data", "shared_data", "Delay", "bees", "sherds"};
constexpr std::string_view kOnlyOurs[] = {"skin", "skin_of", "ends", "page", "primary", "secondary", "OpenedLoot", "sherds"};

std::string beaconEffect(std::int64_t code) {
    for (const auto& tier : kBeaconTiers)
        for (const BeaconPower& p : tier)
            if (p.name != nullptr && p.code == code) return full(p.name);
    return {};
}

}  // namespace

std::string gameBlockEntityId(std::string_view b) {
    const auto is = [&](std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), b) != names.end(); };
    if (is({"furnace", "ender_chest", "trapped_chest", "jukebox", "dispenser", "dropper", "creaking_heart", "brewing_stand", "enchanting_table", "end_portal", "beacon", "daylight_detector", "hopper", "comparator",
            "structure_block", "end_gateway", "conduit", "barrel", "smoker", "blast_furnace", "lectern", "bell", "jigsaw", "sculk_sensor", "calibrated_sculk_sensor", "sculk_catalyst", "sculk_shrieker",
            "chiseled_bookshelf", "decorated_pot", "crafter", "trial_spawner", "vault", "test_block", "test_instance_block", "potent_sulfur"}))
        return "minecraft:" + std::string(b);
    if (b.ends_with("copper_golem_statue")) return "minecraft:copper_golem_statue";
    if (b == "chest" || b.ends_with("copper_chest")) return "minecraft:chest";
    if (b.ends_with("hanging_sign")) return "minecraft:hanging_sign";
    if (b.ends_with("_sign")) return "minecraft:sign";
    if (b.ends_with("_banner")) return "minecraft:banner";
    if (b == "spawner") return "minecraft:mob_spawner";
    if (b.ends_with("command_block")) return "minecraft:command_block";
    if (b.ends_with("shulker_box")) return "minecraft:shulker_box";
    if (b == "campfire" || b == "soul_campfire") return "minecraft:campfire";
    if (b == "bee_nest" || b == "beehive") return "minecraft:beehive";
    if (b == "suspicious_sand" || b == "suspicious_gravel") return "minecraft:brushable_block";
    if ((b.ends_with("_skull") || b.ends_with("_head") || b.ends_with("_wall_skull")) && b != "piston_head") return "minecraft:skull";
    return isShelfBlock(b) ? "minecraft:shelf" : "";
}

NbtTag gameBlockEntity(const std::string& id, const std::array<int, 3>& pos, BlockStorage& s, const NbtTag* had) {
    NbtTag e = had != nullptr ? *had : NbtTag::compound();
    std::erase_if(e.fields, [&](const auto& f) { return std::find(std::begin(kKeptElsewhere), std::end(kKeptElsewhere), f.first) == std::end(kKeptElsewhere) && s.data.get(f.first) == nullptr; });
    e.put("id", str(id)).put("x", i32(pos[0])).put("y", i32(pos[1])).put("z", i32(pos[2])).put("keepPacked", NbtTag::ofBool(false));
    for (const auto& [key, value] : s.data.fields)
        if (std::find(std::begin(kOnlyOurs), std::end(kOnlyOurs), key) == std::end(kOnlyOurs)) e.put(key, value);
    // Its slots. (What Firecrest does not know, a data pack's own item, stays where it was unless something else is there now.)
    const auto one = [&](const char* key) {
        const ItemStack& stack = s.items.item(0);
        const NbtTag* was = e.get(key);
        if (stack.isEmpty() && was != nullptr && stackFromGame(*was).isEmpty()) return;
        drop(e, {key});
        if (!stack.isEmpty()) e.put(key, gameItem(stack));
    };
    if (s.kind == StorageKind::Jukebox) one("RecordItem");
    else if (s.kind == StorageKind::Lectern) one("Book"), e.put("Page", i32(s.data.getInt("page")));
    else if (s.kind == StorageKind::Pot) one("item");
    else if (s.items.size() > 0) {
        std::vector<NbtTag> items;
        const NbtTag* was = had != nullptr ? had->get("Items") : nullptr;
        for (int i = 0; i < s.items.size(); ++i) {
            NbtTag item;
            if (!s.items.item(i).isEmpty()) item = gameItem(s.items.item(i));
            else if (was != nullptr)
                for (const NbtTag& w : was->items)
                    if (w.getInt("Slot") == i && stackFromGame(w).isEmpty()) item = w;
            if (item.type == Type::Compound) items.push_back(std::move(item.put("Slot", num(Type::Byte, i))));
        }
        e.put("Items", NbtTag::ofList(std::move(items)));
    }
    if (s.items.size() > 0) drop(e, {"LootTable", "LootTableSeed"});
    if (isFurnaceKind(s.kind)) {
        const auto ticks = [](int v) { return num(Type::Short, std::clamp(v, 0, 32767)); };
        e.put("lit_time_remaining", ticks(s.furnace.litTimeRemaining)).put("lit_total_time", ticks(s.furnace.litTotalTime));
        e.put("cooking_time_spent", ticks(s.furnace.cookingProgress)).put("cooking_total_time", ticks(s.furnace.cookingTotalTime));
        NbtTag used = NbtTag::compound();
        for (const auto& [recipe, count] : s.furnace.recipesUsed) used.put(full(recipe), i32(count));
        e.put("RecipesUsed", std::move(used));
    } else if (s.kind == StorageKind::BrewingStand) {
        e.put("Fuel", num(Type::Byte, s.brewing.fuel)).put("BrewTime", num(Type::Short, s.brewing.brewTime));
    } else if (s.kind == StorageKind::Campfire) {
        e.put("CookingTimes", array(Type::IntArray, {s.timer.begin(), s.timer.end()})).put("CookingTotalTimes", array(Type::IntArray, {s.timerTotal.begin(), s.timerTotal.end()}));
    } else if (s.kind == StorageKind::Beacon) {
        drop(e, {"primary_effect", "secondary_effect"});
        if (const std::string p = beaconEffect(s.data.getInt("primary")); !p.empty()) e.put("primary_effect", str(p));
        if (const std::string p = beaconEffect(s.data.getInt("secondary")); !p.empty()) e.put("secondary_effect", str(p));
    } else if (s.kind == StorageKind::Dispenser && id == "minecraft:crafter") {
        std::vector<std::int64_t> off;
        for (int i = 0; i < 9; ++i)
            if ((s.disabledSlots >> i & 1) != 0) off.push_back(i);
        e.put("disabled_slots", array(Type::IntArray, std::move(off)));
    } else if (s.kind == StorageKind::Spawner) {
        e.put("Delay", num(Type::Short, std::clamp(s.timer[0], 0, 32767)));
    }
    if (const NbtTag* list = s.data.get("sherds"); s.kind == StorageKind::Pot && list != nullptr && list->items.size() == 4) {
        NbtTag sides = NbtTag::compound();
        static constexpr const char* kSides[] = {"back", "left", "right", "front"};
        for (std::size_t i = 0; i < 4; ++i)
            if (const std::string item = full(list->items[i].text); item != "minecraft:brick") sides.put(kSides[i], NbtTag::compound().put("id", str(item)).put("count", i32(1)));
        e.put("sherds", std::move(sides));
    }
    return e;
}

// ---------------------------------------------------------------------------------------------------------------
// Region files

struct RegionWriter::File {
    int rx = 0, rz = 0;
    std::fstream file;
    std::array<std::uint32_t, 1024> places{};
    std::vector<bool> used;  // by 4 KB sector
};

RegionWriter::RegionWriter(fs::path folder) : folder_(std::move(folder)) {}
RegionWriter::~RegionWriter() = default;

bool RegionWriter::open(int rx, int rz) {
    if (file_ && file_->rx == rx && file_->rz == rz) return true;
    file_.reset();
    std::error_code ec;
    fs::create_directories(folder_, ec);
    const fs::path path = folder_ / ("r." + std::to_string(rx) + "." + std::to_string(rz) + ".mca");
    auto f = std::make_unique<File>();
    f->rx = rx, f->rz = rz;
    std::uintmax_t size = fs::file_size(path, ec);
    if (ec || size < 8192) {
        const std::vector<char> tables(8192);
        std::ofstream made(path, std::ios::binary);
        if (!made.write(tables.data(), 8192) || !made.flush()) return false;
        size = 8192;
    }
    f->file.open(path, std::ios::binary | std::ios::in | std::ios::out);
    std::array<unsigned char, 4096> table{};
    if (!f->file.read(reinterpret_cast<char*>(table.data()), 4096)) return false;
    f->used.assign(static_cast<std::size_t>((size + 4095) / 4096), false);
    f->used[0] = f->used[1] = true;
    for (std::size_t i = 0; i < 1024; ++i) {
        f->places[i] = static_cast<std::uint32_t>(table[i * 4]) << 24 | static_cast<std::uint32_t>(table[i * 4 + 1]) << 16 | static_cast<std::uint32_t>(table[i * 4 + 2]) << 8 | table[i * 4 + 3];
        for (std::uint32_t s = f->places[i] >> 8; s < (f->places[i] >> 8) + (f->places[i] & 255); ++s) {
            if (s >= f->used.size()) f->used.resize(s + 1, false);
            f->used[s] = true;
        }
    }
    file_ = std::move(f);
    return true;
}

bool RegionWriter::put(int cx, int cz, const NbtTag& root) {
    if (!open(cx >> 5, cz >> 5)) return false;
    File& f = *file_;
    std::vector<unsigned char> body;
    {
        std::vector<unsigned char> raw = serializeNbt(root);
        int size = 0;
        unsigned char* zlib = stbi_zlib_compress(raw.data(), static_cast<int>(raw.size()), &size, 5);
        if (zlib == nullptr) throw std::bad_alloc();
        body.assign(5, 0);
        body.insert(body.end(), zlib, zlib + size);
        std::free(zlib);
    }
    body[4] = 2;
    if (body.size() > 255 * 4096) {  // (over 1 MiB: in a file of its own)
        std::ofstream apart(folder_ / ("c." + std::to_string(cx) + "." + std::to_string(cz) + ".mcc"), std::ios::binary);
        if (!apart.write(reinterpret_cast<const char*>(body.data()) + 5, static_cast<std::streamsize>(body.size() - 5)) || !apart.flush()) return false;
        body.resize(5), body[4] = 130;
    }
    const auto length = static_cast<std::uint32_t>(body.size() - 4);
    for (int i = 0; i < 4; ++i) body[static_cast<std::size_t>(i)] = static_cast<unsigned char>(length >> (24 - 8 * i));
    const std::size_t sectors = (body.size() + 4095) / 4096;
    body.resize(sectors * 4096, 0);
    std::size_t at = 2, run = 0;
    for (std::size_t s = 2; run < sectors; ++s) {
        if (s < f.used.size() && f.used[s]) run = 0, at = s + 1;
        else ++run;
    }
    f.file.clear();
    if (!f.file.seekp(static_cast<std::streamoff>(at) * 4096) || !f.file.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size())) || !f.file.flush()) return false;
    const std::size_t slot = static_cast<std::size_t>((cx & 31) + (cz & 31) * 32);
    const std::uint32_t old = f.places[slot], now = static_cast<std::uint32_t>(at << 8 | sectors);
    const auto four = [&](std::streamoff where, std::uint32_t v) {
        const std::array<char, 4> b = {static_cast<char>(v >> 24), static_cast<char>(v >> 16), static_cast<char>(v >> 8), static_cast<char>(v)};
        return static_cast<bool>(f.file.seekp(where)) && static_cast<bool>(f.file.write(b.data(), 4));
    };
    if (!four(static_cast<std::streamoff>(slot) * 4, now) || !four(4096 + static_cast<std::streamoff>(slot) * 4, static_cast<std::uint32_t>(std::time(nullptr))) || !f.file.flush()) return false;
    f.places[slot] = now;
    if (f.used.size() < at + sectors) f.used.resize(at + sectors, false);
    for (std::size_t s = at; s < at + sectors; ++s) f.used[s] = true;
    for (std::uint32_t s = old >> 8; s < (old >> 8) + (old & 255); ++s)
        if (s >= 2) f.used[s] = false;  // (free for the next one: nothing points at it any more)
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The note

namespace {
constexpr const char* kNoteFile = "falcon_exchange.dat";
std::pair<long long, long long> levelStamp(const fs::path& worldDir) {
    const auto root = readNbtFile(worldDir / "level.dat");
    const NbtTag* data = root ? root->get("Data") : nullptr;
    return data != nullptr ? std::pair{static_cast<long long>(data->getInt("Time")), static_cast<long long>(data->getInt("LastPlayed"))} : std::pair{0LL, 0LL};
}
}  // namespace

ExchangeNote readExchangeNote(const fs::path& worldDir) {
    ExchangeNote note;
    const auto root = readNbtFile(worldDir / kNoteFile);
    if (!root) {
        std::tie(note.time, note.lastPlayed) = levelStamp(worldDir);
        return note;
    }
    note.there = true, note.time = root->getInt("Time"), note.lastPlayed = root->getInt("LastPlayed"), note.from = static_cast<int>(root->getInt("From"));
    if (const NbtTag* dimensions = root->get("dimensions"))
        for (const auto& [id, d] : dimensions->fields) {
            const auto read = [&d = d](const char* key, std::map<std::int64_t, std::int64_t>& to) {
                const NbtTag* list = d.get(key);
                for (std::size_t i = 0; list != nullptr && i + 1 < list->numbers.size(); i += 2) to[list->numbers[i]] = list->numbers[i + 1];
            };
            read("blocks", note.dimensions[id].blocks), read("entities", note.dimensions[id].entities);
        }
    return note;
}

bool writeExchangeNote(const fs::path& worldDir, const ExchangeNote& note) {
    NbtTag dimensions = NbtTag::compound();
    for (const auto& [id, w] : note.dimensions) {
        const auto list = [](const std::map<std::int64_t, std::int64_t>& of) {
            NbtTag t = array(Type::LongArray, {});
            for (const auto& [k, v] : of) t.numbers.push_back(k), t.numbers.push_back(v);
            return t;
        };
        dimensions.put(id, NbtTag::compound().put("blocks", list(w.blocks)).put("entities", list(w.entities)));
    }
    try {
        writeNbtFile(worldDir / kNoteFile, NbtTag::compound().put("Time", num(Type::Long, note.time)).put("LastPlayed", num(Type::Long, note.lastPlayed)).put("From", i32(note.from)).put("dimensions", std::move(dimensions)));
    } catch (const std::runtime_error& e) {
        log::line("the game's world: %s\n", e.what());
        return false;
    }
    return true;
}

bool gameHasOpen(const fs::path& worldDir) {
    std::error_code ec;
    if (!fs::exists(worldDir / "session.lock", ec)) return false;
    std::ifstream in(worldDir / "session.lock", std::ios::binary);
    char c = 0;
    (void)in.read(&c, 1);
    return !in && !in.eof();
}

bool gamePlayedSince(const fs::path& worldDir, const ExchangeNote& note, long long saveTime) {
    const auto [time, played] = levelStamp(worldDir);
    return note.there ? time != note.time || played != note.lastPlayed : time > saveTime;
}

// ---------------------------------------------------------------------------------------------------------------
// The world

namespace {

class WorldWriter {
public:
    WorldWriter(const GameWorldWrite& job, GameWorldWritten& out) : job_(job), out_(out), save_(*job.parts.front().save) {}

    void all() {
        note_ = readExchangeNote(job_.world);
        who_ = gamePlayer(job_.world, *job_.info, job_.account);
        if (who_.empty()) who_ = !job_.info->player.empty() ? job_.info->player : job_.account;
        context_.gameTime = save_.gameTime, context_.player = uuidInts(who_);
        std::deque<Plan> plans;  // (not a vector: their storages cannot be copied)
        std::size_t total = 0;
        for (const GameWorldWrite::Part& part : job_.parts) {
            Plan p = planOf(part);
            total += p.blocks.size() + p.entities.size();
            plans.push_back(std::move(p));
        }
        std::size_t done = 0;
        const auto step = [&] {
            if (job_.progress) job_.progress(static_cast<float>(++done) / static_cast<float>(total + 1));
        };
        for (std::size_t i = 0; i < plans.size(); ++i) {
            const GameWorldWrite::Part& part = job_.parts[i];
            ExchangeNote::Written& written = note_.dimensions[part.id];
            const fs::path dir = part.game->folder();
            {
                RegionWriter region(dir / "region"), poi(dir / "poi");
                for (const auto& [key, digest] : plans[i].blocks) {
                    if (!writeBlocks(part, plans[i], exchangeChunk(key), region, poi)) throw std::runtime_error("could not write a chunk (is the card full?)");
                    if (!std::exchange(skipped_, false)) written.blocks[key] = digest;
                    step();
                }
            }
            RegionWriter entities(dir / "entities");
            for (const auto& [key, digest] : plans[i].entities) {
                if (!writeEntities(part, plans[i], exchangeChunk(key), entities)) throw std::runtime_error("could not write a chunk's entities (is the card full?)");
                written.entities[key] = digest;
                step();
            }
        }
        maps(), board(), rest(), player(), progressFiles();
        level();
    }

private:
    struct Plan {
        std::map<std::int64_t, std::int64_t> blocks, entities;  // the chunks to write, and what will be in them
        std::map<std::int64_t, std::vector<std::array<int, 3>>> held;  // the storages of a chunk
        std::map<std::int64_t, std::vector<NbtTag>> standing;          // the entities of a chunk
        std::map<std::array<int, 3>, std::vector<NbtTag>> bees;        // in each hive
        BlockStorages storages;
    };

    Plan planOf(const GameWorldWrite::Part& part) {
        Plan p;
        p.storages.fromNbt(part.save->containers);
        std::map<std::int64_t, Digest> digests;
        for (const ChunkPos at : part.edits->chunksChanged()) {
            Digest& d = digests[exchangeKey(at)];
            std::uint64_t sum = 0;  // (in no order)
            part.edits->forEachIn(at, [&](int x, int y, int z, Block b) {
                Digest one;
                one.add(static_cast<std::uint64_t>(y & 0xFFFF) << 8 | static_cast<std::uint64_t>((z & 15) << 4 | (x & 15))), one.add(static_cast<std::uint64_t>(b));
                sum += static_cast<std::uint64_t>(one.value());
            });
            d.add(sum), d.add(part.edits->biomesChanged(at) ? 1u : 0u);
        }
        for (const NbtTag& t : part.save->containers.items) {
            const std::array<int, 3> pos = {static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
            const std::int64_t key = exchangeKey({pos[0] >> 4, pos[2] >> 4});
            if (t.getInt("was") == 0 || t.getInt("was") != storageSum(t)) digests[key].add(t);  // (else as it came with the world)
            p.held[key].push_back(pos);
        }
        const NbtTag* mobs = part.save->mobs.type == Type::Compound ? part.save->mobs.get("mobs") : nullptr;
        for (std::size_t i = 0; mobs != nullptr && i < mobs->items.size(); ++i) {
            const NbtTag& m = mobs->items[i];
            const NbtTag* hive = m.get("hive_pos");
            if (hive == nullptr || hive->numbers.size() != 3) continue;
            const std::array<int, 3> at = {static_cast<int>(hive->numbers[0]), static_cast<int>(hive->numbers[1]), static_cast<int>(hive->numbers[2])};
            auto& in = p.bees[at];
            const ChunkPos chunk{at[0] >> 4, at[2] >> 4};
            // (a nest in a chunk the game is still to make gets its bees there, unless the chunk is written anyway)
            if (!digests.contains(exchangeKey(chunk)) && !note_.dimensions[part.id].blocks.contains(exchangeKey(chunk)) && part.game->packed("region", chunk.x, chunk.z).empty()) continue;
            Digest& d = digests[exchangeKey(chunk)];
            d.add(1u);  // (written at least once: the file has them all at home)
            if (m.getInt("inHive") <= 0) continue;
            NbtTag out = m;
            drop(out, {"inHive", "rides"});
            std::vector<PlacedEntity> one;
            mobsToGame(NbtTag::ofList({std::move(out)}), context_, [](ChunkPos) { return false; }, one);
            if (one.empty()) continue;
            drop(one[0].second, {"Pos", "Motion", "Rotation", "UUID", "hive_pos"});
            const int stay = static_cast<int>(m.getInt("hiveStay", 600));
            in.push_back(NbtTag::compound().put("entity_data", std::move(one[0].second)).put("min_ticks_in_hive", i32(stay)).put("ticks_in_hive", i32(m.getInt("inHive"))));
            d.add(static_cast<std::uint64_t>(in.size()));
        }
        const auto& was = note_.dimensions[part.id];
        const std::int64_t nothing = Digest().value();
        for (const auto& [key, digest] : was.blocks) digests[key];  // (and what was written once and is nothing now)
        for (auto& [key, d] : digests) {
            const auto it = was.blocks.find(key);
            if (it == was.blocks.end() ? d.value() != nothing : it->second != d.value()) p.blocks[key] = d.value();
        }

        // The entities, each by the chunk it is in. The game is still to make the animals of a chunk that is not in its files and that we do not write either.
        const auto ours = [&, known = std::map<std::int64_t, bool>()](ChunkPos at) mutable {
            const std::int64_t key = exchangeKey(at);
            if (digests.contains(key) || was.blocks.contains(key)) return false;
            const auto [it, fresh] = known.try_emplace(key, false);
            if (fresh) it->second = part.game->packed("region", at.x, at.z).empty();
            return it->second;
        };
        std::vector<PlacedEntity> placed;
        if (mobs != nullptr) mobsToGame(*mobs, context_, ours, placed);
        std::map<std::int64_t, Digest> stands;
        for (const PlacedEntity& e : placed) stands[exchangeKey(e.first)].add(e.second);
        std::vector<PlacedEntity> loose;  // (these get a new UUID each time: told apart by what else they are)
        itemsToGame(part.save->items, context_, loose);
        if (const NbtTag* orbs = part.save->mobs.type == Type::Compound ? part.save->mobs.get("XpOrbs") : nullptr) orbsToGame(*orbs, loose);
        framesToGame(save_.frames, part.dimension, loose), paintingsToGame(save_.paintings, part.dimension, loose);
        for (const PlacedEntity& e : loose) {
            Digest& d = stands[exchangeKey(e.first)];
            for (const auto& [k, v] : e.second.fields)
                if (k != "UUID") d.add(k), d.add(v);
        }
        placed.insert(placed.end(), std::make_move_iterator(loose.begin()), std::make_move_iterator(loose.end()));
        for (PlacedEntity& e : placed) p.standing[exchangeKey(e.first)].push_back(std::move(e.second));
        // And the chunks they were in: those the game had some in, and those we wrote.
        const NbtTag& taken = part.save->takenMobs;
        for (std::size_t i = 0; i + 1 < taken.numbers.size(); i += 2) stands[exchangeKey({static_cast<int>(taken.numbers[i]), static_cast<int>(taken.numbers[i + 1])})];
        for (const auto& [key, digest] : was.entities) stands[key];
        for (const auto& [key, d] : stands) {
            const auto it = was.entities.find(key);
            if (it != was.entities.end() && it->second == d.value()) continue;
            p.entities[key] = d.value();
            // (before 1.17 they stood in the chunk itself: it is written too, without them)
            if (it == was.entities.end() && note_.from > 0 && note_.from < kEntitiesApart && !p.blocks.contains(key) && part.game->entitiesWithin(exchangeChunk(key))) p.blocks[key] = digests[key].value();
        }
        return p;
    }

    std::optional<NbtTag> unpack(const std::vector<unsigned char>& bytes, bool chunk) const {
        if (bytes.empty()) return std::nullopt;
        NbtPart part;
        part.keep = [chunk](std::string_view name, int) { return !chunk || (name != "Heightmaps" && name != "BlockLight" && name != "SkyLight" && name != "isLightOn"); };
        return parseNbt(bytes.data(), bytes.size(), part);
    }

    bool writeBlocks(const GameWorldWrite::Part& part, Plan& plan, ChunkPos at, RegionWriter& region, RegionWriter& poi) {
        const std::int64_t key = exchangeKey(at);
        Changes changes;
        part.edits->forEachIn(at, [&](int x, int y, int z, Block b) { changes.push_back({{x, y, z}, b}); });
        std::set<std::array<int, 3>> changed;
        for (const auto& c : changes) changed.insert(c.first);
        std::map<std::array<int, 3>, NbtTag> there;  // the game's own block entities
        std::map<std::array<int, 3>, std::string> blocks;  // of the places that matter
        std::vector<std::string> gone;
        std::optional<NbtTag> root = unpack(part.game->packed("region", at.x, at.z), true);
        const bool full26 = root && plain(root->getString("status")) == "full" && root->getInt("DataVersion") == kCurrentDataVersion && !part.edits->biomesChanged(at);
        const BlockRegistry& registry = *job_.registry;
        std::shared_ptr<Chunk> chunk;
        NbtTag structures;
        bool taken = part.game->taken(at);
        if (full26) {
            out_.blocks += patchBlocks(*root, changes, registry, gone);
            if (NbtTag* list = field(*root, "block_entities"))
                for (NbtTag& e : list->items) there[{static_cast<int>(e.getInt("x")), static_cast<int>(e.getInt("y")), static_cast<int>(e.getInt("z"))}] = std::move(e);
        } else {
            // Not finished by the game, or an older version's: all of it, as it is here.
            if (root && root->getInt("DataVersion") >= 2860 && root->get("structures") != nullptr) structures = *root->get("structures");
            root.reset();
            worldgen::ChunkExtras extras;
            std::vector<NbtTag> held;
            part.game->giveBack(at);
            const auto below = [&]() -> std::shared_ptr<const Chunk> { return part.make ? part.make(at.x, at.z, extras) : nullptr; };
            if (note_.from > 0 && note_.from < kEntitiesApart && part.game->packed("entities", at.x, at.z).empty())  // (what stood in the chunk itself gets a file)
                if (NbtTag old = part.game->entitiesAsSaved(at.x, at.z); !old.items.empty()) {
                    RegionWriter apart(part.game->folder() / "entities");
                    if (!apart.put(at.x, at.z, std::move(NbtTag::compound().put("DataVersion", i32(kCurrentDataVersion)).put("Position", array(Type::IntArray, {at.x, at.z})).put("Entities", std::move(old))))) return false;
                }
            chunk = part.game->read(at.x, at.z, held, below);
            std::erase_if(extras.loot, [&](const auto& l) { return chunk && l.y >= 0; });
            if (taken) part.game->take(at);
            for (NbtTag& e : held) {
                const std::array<int, 3> pos = {static_cast<int>(e.getInt("x")), static_cast<int>(e.getInt("y")), static_cast<int>(e.getInt("z"))};
                const std::string id = gameBlockEntityId(plain(e.getString("id")));  // (read() gives the block's name)
                if (!id.empty()) e.put("id", str(id)), there[pos] = std::move(e);
            }
            if (!chunk) {
                const std::shared_ptr<const Chunk> made = part.make ? part.make(at.x, at.z, extras) : nullptr;
                if (!made) return skipped_ = true, log::line("the game's world: chunk %d %d is not made here; it waits for the next time\n", at.x, at.z), true;
                chunk = std::make_shared<Chunk>(*made);
                ++out_.made;
                for (const auto& g : extras.gateways)
                    there[{g.x, g.y, g.z}] = NbtTag::compound().put("id", str("minecraft:end_gateway")).put("x", i32(g.x)).put("y", i32(g.y)).put("z", i32(g.z)).put("exit_portal", array(Type::IntArray, {g.exit[0], g.exit[1], g.exit[2]})).put("ExactTeleport", NbtTag::ofBool(g.exact));
                taken = false;  // (what is made again has not been opened, unless it has a storage)
            }
            for (const auto& l : extras.loot) {
                auto e = unopened(l);
                const std::string id = gameBlockEntityId(plain(registry.type(chunk->at(l.x & 15, l.y, l.z & 15)).name));
                if (e && !id.empty() && l.x >> 4 == at.x && l.z >> 4 == at.z) there[{l.x, l.y, l.z}] = std::move(e->put("id", str(id)).put("x", i32(l.x)).put("y", i32(l.y)).put("z", i32(l.z)));
            }
            part.edits->applyTo(at, *chunk);
            for (int s = 0; s < kSectionCount; ++s) {  // (a block entity for every block that has one)
                const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
                if (!section || section->isUniform()) continue;
                for (int i = 0; i < kSectionVolume; ++i) {
                    const std::string& name = registry.type(section->atIndex(i)).name;
                    if (!entityId(section->atIndex(i), name).empty()) blocks[{at.x * 16 + (i & 15), kMinY + s * 16 + (i >> 8), at.z * 16 + (i >> 4 & 15)}] = plain(name);
                }
            }
        }
        for (const auto& [pos, b] : changes) blocks[pos] = plain(registry.type(b).name);

        // What the blocks hold now: ours over the game's.
        std::map<std::array<int, 3>, NbtTag> now;
        const auto fresh = [](const std::string& id, const std::array<int, 3>& pos) {
            return NbtTag::compound().put("id", str(id)).put("x", i32(pos[0])).put("y", i32(pos[1])).put("z", i32(pos[2]));
        };
        for (auto& [pos, e] : there) {
            const auto block = blocks.find(pos);
            const std::string id = block != blocks.end() ? gameBlockEntityId(block->second) : e.getString("id");
            if (id != e.getString("id")) continue;  // (another block by now)
            const StorageKind kind = block != blocks.end() ? kindInWorld(block->second) : kindOfId(id);
            // (a container that was taken over and has no storage is empty: built anew where the old one was, or never held a thing)
            const bool emptied = taken && plan.storages.find(pos) == nullptr && kind != StorageKind::None && kind != StorageKind::EnderChest && (changed.contains(pos) || e.get("Items") != nullptr);
            now[pos] = emptied ? fresh(id, pos) : std::move(e);
        }
        for (const auto& [pos, block] : blocks)
            if (const std::string id = gameBlockEntityId(block); !id.empty() && !now.contains(pos)) now[pos] = fresh(id, pos);
        if (const auto held = plan.held.find(key); held != plan.held.end()) {
            for (const auto& pos : held->second) {
                BlockStorage* s = plan.storages.find(pos);
                const auto it = now.find(pos);
                if (s == nullptr || it == now.end()) continue;  // (no such block there: left over)
                const NbtTag had = std::move(it->second);
                it->second = gameBlockEntity(had.getString("id"), pos, *s, &had);
                if (s->kind == StorageKind::Vault) rewarded(it->second, pos);
            }
        }
        const bool ourBees = part.game->entitiesTaken(at) || note_.dimensions[part.id].entities.contains(key);
        for (auto& [pos, e] : now) {
            if (e.getString("id") != "minecraft:beehive") continue;
            const auto bees = plan.bees.find(pos);
            if (bees != plan.bees.end()) e.put("bees", NbtTag::ofList(bees->second));
            else if (ourBees) e.put("bees", NbtTag::ofList({}));
        }

        std::vector<NbtTag> list;
        for (auto& [pos, e] : now) list.push_back(std::move(e));
        if (chunk) {
            root = wholeChunk(at.x, at.z, *chunk, part.dimension, part.game->biomeNames(), onlyBiome(), registry, std::move(list));
            if (structures.type == Type::Compound) root->put("structures", std::move(structures));
        } else {
            root->put("block_entities", NbtTag::ofList(std::move(list)));
        }
        root->put("isLightOn", NbtTag::ofBool(false)).put("LastUpdate", num(Type::Long, save_.gameTime));
        ++out_.chunks;
        return region.put(at.x, at.z, *root) && refreshPoi(part, at, gone, blocks, poi);
    }

    // PoiManager: the game keeps beds, portals and work places of a chunk apart, and looks for them again in a section that says it is not valid.
    bool refreshPoi(const GameWorldWrite::Part& part, ChunkPos at, const std::vector<std::string>& gone, const std::map<std::array<int, 3>, std::string>& blocks, RegionWriter& poi) {
        const auto matters = [](std::string_view b) {
            static constexpr std::string_view kSome[] = {"nether_portal", "bell", "lodestone", "beehive", "bee_nest", "composter", "barrel", "smoker", "blast_furnace", "brewing_stand", "cauldron", "water_cauldron", "lava_cauldron",
                                                         "powder_snow_cauldron", "cartography_table", "fletching_table", "smithing_table", "grindstone", "lectern", "loom", "stonecutter", "test_instance_block"};
            return b.ends_with("_bed") || b.ends_with("lightning_rod") || std::find(std::begin(kSome), std::end(kSome), b) != std::end(kSome);
        };
        if (std::none_of(gone.begin(), gone.end(), matters) && std::none_of(blocks.begin(), blocks.end(), [&](const auto& b) { return matters(b.second); })) return true;
        auto root = unpack(part.game->packed("poi", at.x, at.z), false);
        NbtTag* sections = root ? field(*root, "Sections") : nullptr;
        if (sections == nullptr) return true;  // (none kept: it looks by itself)
        for (auto& [y, section] : sections->fields) section.put("Valid", NbtTag::ofBool(false));
        return poi.put(at.x, at.z, *root);
    }

    bool writeEntities(const GameWorldWrite::Part& part, Plan& plan, ChunkPos at, RegionWriter& region) {
        const std::int64_t key = exchangeKey(at);
        std::optional<NbtTag> root = unpack(part.game->packed("entities", at.x, at.z), false);
        std::vector<NbtTag> list;
        const auto& was = note_.dimensions[part.id].entities;
        const bool allOurs = was.contains(key) || part.game->entitiesTaken(at);
        if (root) upgradeEntityChunk(*root);
        std::set<std::vector<std::int64_t>> here;
        auto standing = plan.standing.find(key);
        if (standing != plan.standing.end())
            for (const NbtTag& e : standing->second)
                if (const NbtTag* id = e.get("UUID")) here.insert(id->numbers.list());
        if (NbtTag* old = root ? field(*root, "Entities") : nullptr) {
            for (NbtTag& e : old->items) {
                const NbtTag* id = e.get("UUID");
                if ((!allOurs || !takesEntity(e)) && (id == nullptr || !here.contains(id->numbers.list()))) list.push_back(std::move(e));
            }
            if (list.size() == old->items.size() && standing == plan.standing.end()) return true;  // (nothing of ours was, or is, there)
        } else if (standing == plan.standing.end()) {
            return true;
        }
        if (standing != plan.standing.end())
            for (NbtTag& e : standing->second) list.push_back(std::move(e)), ++out_.entities;
        if (!root || root->getInt("DataVersion") != kCurrentDataVersion) root = NbtTag::compound();  // ponytail: a stranger's entity of an older version keeps that version's form
        root->put("DataVersion", i32(kCurrentDataVersion)).put("Position", array(Type::IntArray, {at.x, at.z})).put("Entities", NbtTag::ofList(std::move(list)));
        ++out_.entityChunks;
        return region.put(at.x, at.z, *root);
    }

    const std::string& entityId(Block b, const std::string& name) {
        const auto [it, fresh] = ids_.try_emplace(static_cast<std::uint32_t>(b));
        if (fresh) it->second = gameBlockEntityId(plain(name));
        return it->second;
    }
    static StorageKind kindOfId(const std::string& id) {
        const std::string k = plain(id);
        return k == "mob_spawner" ? StorageKind::Spawner : k == "shelf" ? StorageKind::Shelf : k == "sign" || k == "hanging_sign" ? StorageKind::Sign : k == "banner" ? StorageKind::Banner : k == "skull" ? StorageKind::Skull : k == "brushable_block" ? StorageKind::Brushable : kindInWorld(k);
    }
    std::string onlyBiome() const {
        const std::size_t at = job_.info->flat.rfind(';');
        return at == std::string::npos ? "minecraft:plains" : full(job_.info->flat.substr(at + 1));
    }
    void rewarded(NbtTag& vault, const std::array<int, 3>& pos) const {
        const NbtTag* used = save_.weather.get("VaultsUsed");
        for (std::size_t i = 0; used != nullptr && i + 2 < used->items.size(); i += 3) {
            if (used->items[i].integer != pos[0] || used->items[i + 1].integer != pos[1] || used->items[i + 2].integer != pos[2]) continue;
            NbtTag data = vault.get("server_data") != nullptr ? *vault.get("server_data") : NbtTag::compound();
            NbtTag list = data.get("rewarded_players") != nullptr ? *data.get("rewarded_players") : NbtTag::ofList({});
            const NbtTag me = playerInts();
            if (std::find(list.items.begin(), list.items.end(), me) == list.items.end()) list.items.push_back(me);
            vault.put("server_data", std::move(data.put("rewarded_players", std::move(list))));
        }
    }
    NbtTag playerInts() const { return array(Type::IntArray, {context_.player[0], context_.player[1], context_.player[2], context_.player[3]}); }

    // ---- what there is one of

    // A file of the game's ({data: {...}}) with `change` made to its data; written only if that changed something.
    void data(const fs::path& file, const std::function<void(NbtTag&)>& change) const {
        auto root = readNbtFile(file);
        const NbtTag* had = root ? root->get("data") : nullptr;
        NbtTag now = had != nullptr ? *had : NbtTag::compound();
        change(now);
        if (had != nullptr ? now == *had : now.fields.empty()) return;
        if (!root) root = NbtTag::compound();
        root->put("data", std::move(now)).put("DataVersion", i32(kCurrentDataVersion));
        writeNbtFile(file, *root);
    }
    [[nodiscard]] fs::path shared(const char* file) const { return job_.world / "data" / "minecraft" / file; }
    [[nodiscard]] fs::path of(const char* dimension, const char* file) const { return job_.world / "dimensions" / "minecraft" / dimension / "data" / "minecraft" / file; }

    void maps() const {
        const NbtTag* list = save_.maps.type == Type::Compound ? save_.maps.get("maps") : nullptr;
        for (std::size_t i = 0; list != nullptr && i < list->items.size(); ++i) {
            const NbtTag& m = list->items[i];
            data(shared("maps") / (std::to_string(m.getInt("id")) + ".dat"), [&](NbtTag& d) {
                upgradeMap(d);
                for (const char* key : {"xCenter", "zCenter", "scale", "locked", "unlimitedTracking", "colors"})
                    if (const NbtTag* v = m.get(key)) d.put(key, *v);
                if (d.get("trackingPosition") == nullptr) d.put("trackingPosition", NbtTag::ofBool(true));
                if (NbtTag* c = field(d, "colors"))
                    for (std::size_t i = 0; i < c->numbers.size(); ++i) c->numbers.set(i, static_cast<signed char>(c->numbers[i]));
                const std::size_t in = static_cast<std::size_t>(m.getInt("dimension"));
                static constexpr const char* kIds[] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
                if (in < 3) d.put("dimension", str(kIds[in]));
                std::vector<NbtTag> banners;
                if (const NbtTag* b = m.get("banners"))
                    for (const NbtTag& one : b->items) {
                        NbtTag e = NbtTag::compound();
                        e.put("pos", array(Type::IntArray, {one.getInt("x"), one.getInt("y"), one.getInt("z")})).put("color", str(one.getString("color", "white")));
                        if (!one.getString("name").empty()) e.put("name", str(one.getString("name")));
                        banners.push_back(std::move(e));
                    }
                d.put("banners", NbtTag::ofList(std::move(banners)));
                if (d.get("frames") == nullptr) d.put("frames", NbtTag::ofList({}));
            });
        }
        if (const std::int64_t next = save_.maps.type == Type::Compound ? save_.maps.getInt("next") : 0; next > 0)
            data(shared("maps") / "last_id.dat", [&](NbtTag& d) { d.put("map", i32(std::max(next - 1, d.getInt("map", -1)))); });
    }

    void board() const {
        if (const NbtTag* b = save_.weather.get("Scoreboard")) {
            data(shared("scoreboard.dat"), [&](NbtTag& d) {
                for (const auto& [key, value] : b->fields) {
                    NbtTag list = value;
                    const NbtTag* had = d.get(key);
                    if (had == nullptr && list.items.empty() && list.fields.empty()) continue;
                    for (NbtTag& e : list.items) {
                        if (const NbtTag* format = e.get("format"); format != nullptr && format->type == Type::String) {
                            if (auto parsed = parseSnbt(format->text)) e.put("format", std::move(*parsed));
                            else drop(e, {"format"});
                        }
                        if (key == "PlayerScores" || had == nullptr) continue;
                        for (const NbtTag& h : had->items) {  // (a name with colours of its own, unless it is another name now)
                            if (h.getString("Name") != e.getString("Name")) continue;
                            for (const auto& [k, v] : h.fields)
                                if (e.get(k) == nullptr || (v.type != Type::String && e.get(k)->type == Type::String)) e.put(k, v);
                        }
                    }
                    d.put(key, std::move(list));
                }
            });
        }
        if (const NbtTag* bars = save_.weather.get("Bossbars")) {
            data(shared("custom_boss_events.dat"), [&](NbtTag& d) {
                NbtTag now = NbtTag::compound();
                for (const NbtTag& b : bars->items) {
                    const NbtTag* had = d.get(b.getString("id"));
                    NbtTag e = had != nullptr ? *had : NbtTag::compound();
                    for (const char* key : {"Color", "Overlay", "Value", "Max", "Visible"})
                        if (const NbtTag* v = b.get(key)) e.put(key, *v);
                    if (e.get("Name") == nullptr || e.get("Name")->type == Type::String) e.put("Name", str(b.getString("Name")));
                    now.put(b.getString("id"), std::move(e));
                }
                d = std::move(now);
            });
        }
        std::map<std::string, NbtTag> storages;  // (a file for each namespace)
        for (const auto& [id, value] : save_.storage.fields) {
            const std::string whole = full(id);
            storages.try_emplace(whole.substr(0, whole.find(':')), NbtTag::compound()).first->second.put(whole.substr(whole.find(':') + 1), value);
        }
        for (const auto& [space, contents] : storages) data(job_.world / "data" / space / "command_storage.dat", [&](NbtTag& d) { d.put("contents", contents); });
        if (const NbtTag* sequences = save_.weather.get("RandomSequences"); sequences != nullptr && !sequences->fields.empty()) {
            data(shared("random_sequences.dat"), [&](NbtTag& d) {
                NbtTag all = d.get("sequences") != nullptr ? *d.get("sequences") : NbtTag::compound();
                for (const auto& [id, s] : sequences->fields) {
                    if (id == "start") d.put("salt", i32(s.getInt("salt"))).put("include_world_seed", NbtTag::ofBool(s.getBool("world_seed"))).put("include_sequence_id", NbtTag::ofBool(s.getBool("id")));
                    else all.put(id, NbtTag::compound().put("source", array(Type::LongArray, {s.getInt("lo"), s.getInt("hi")})));
                }
                d.put("sequences", std::move(all));
            });
        }
    }

    void rest() const {
        data(shared("world_clocks.dat"), [&](NbtTag& d) {
            NbtTag clock = d.get("minecraft:overworld") != nullptr ? *d.get("minecraft:overworld") : NbtTag::compound();
            d.put("minecraft:overworld", std::move(clock.put("total_ticks", num(Type::Long, std::max<long long>(0, save_.dayTime)))));
        });
        if (save_.weather.type == Type::Compound) {
            Weather w;
            w.fromNbt(save_.weather);
            data(shared("weather.dat"), [&](NbtTag& d) {
                d.put("clear_weather_time", i32(w.clearTime)).put("rain_time", i32(w.rainTime)).put("thunder_time", i32(w.thunderTime)).put("raining", NbtTag::ofBool(w.raining)).put("thundering", NbtTag::ofBool(w.thundering));
            });
            if (save_.weather.get("WanderingTraderSpawnDelay") != nullptr)
                data(shared("wandering_trader.dat"), [&](NbtTag& d) { d.put("spawn_delay", i32(save_.weather.getInt("WanderingTraderSpawnDelay"))).put("spawn_chance", i32(save_.weather.getInt("WanderingTraderSpawnChance", 25))); });
        }
        data(shared("game_rules.dat"), [&](NbtTag& d) {
            for (const auto& [rule, value] : save_.gameRules) {
                const bool flag = value == "true" || value == "false";
                const std::string id = full(rule);
                if (d.get(id) == nullptr) continue;  // (one this version of the game does not have)
                d.put(id, flag ? NbtTag::ofBool(value == "true") : i32(std::atoll(value.c_str())));
            }
        });
        if (save_.border.type == Type::Compound) {
            WorldBorder b;
            b.fromNbt(save_.border);
            data(of("overworld", "world_border.dat"), [&](NbtTag& d) {
                const auto dbl = [](double v) { return real(Type::Double, v); };
                d.put("center_x", dbl(b.centerX)).put("center_z", dbl(b.centerZ)).put("size", dbl(b.size())).put("lerp_time", num(Type::Long, b.lerpLeft)).put("lerp_target", dbl(b.lerpLeft > 0 ? b.toSize : b.size()));
                d.put("damage_per_block", dbl(b.damagePerBlock)).put("safe_zone", dbl(b.safeZone)).put("warning_blocks", i32(b.warningBlocks)).put("warning_time", i32(b.warningTime));
            });
        }
        if (save_.dragonState > 0)
            data(of("the_end", "ender_dragon_fight.dat"), [&](NbtTag& d) {
                const bool dead = save_.dragonState >= 2;
                d.put("dragon_killed", NbtTag::ofBool(dead)).put("previously_killed", NbtTag::ofBool(dead || d.getBool("previously_killed")));
                if (d.get("needs_state_scanning") == nullptr) d.put("needs_state_scanning", NbtTag::ofBool(true));  // (it finds the dragon and the portal by itself)
                if (dead) drop(d, {"dragon_uuid"});
                if (NbtTag* left = field(d, "gateways"); left != nullptr && save_.dragonGateways > 0) {
                    const std::size_t keep = static_cast<std::size_t>(std::clamp(20 - save_.dragonGateways, 0, 20));
                    left->numbers.truncate(keep);
                    if (left->items.size() > keep) left->items.resize(keep);
                }
            });
    }

    void player() const {
        if (!save_.hasPlayer || who_.empty()) return;
        const fs::path file = job_.world / "players" / "data" / (who_ + ".dat");
        NbtTag p = readNbtFile(file).value_or(NbtTag::compound());
        upgradePlayer(p, static_cast<int>(p.getInt("DataVersion")));
        const SavedPlayer& s = save_.player;
        const auto flt = [](double v) { return real(Type::Float, v); };
        const auto dbl = [](double v) { return real(Type::Double, v); };
        p.put("DataVersion", i32(kCurrentDataVersion)).put("UUID", playerInts());
        p.put("Pos", NbtTag::ofList({dbl(s.x), dbl(s.y), dbl(s.z)})).put("Motion", NbtTag::ofList({dbl(0), dbl(0), dbl(0)})).put("Rotation", NbtTag::ofList({flt(s.yaw), flt(s.pitch)})).put("fall_distance", dbl(0));
        p.put("Dimension", str(job_.playerIn)).put("Health", flt(s.health)).put("foodLevel", i32(s.food)).put("foodSaturationLevel", flt(s.saturation)).put("DeathTime", num(Type::Short, 0)).put("SleepTimer", num(Type::Short, 0));
        p.put("XpLevel", i32(s.level)).put("XpP", flt(s.progress)).put("SelectedItemSlot", i32(s.selectedSlot)).put("playerGameType", i32(s.gameType < 0 ? job_.info->gameType : s.gameType));
        drop(p, {"RootVehicle", "ShoulderEntityLeft", "ShoulderEntityRight", "sleeping_pos", "Tags"});  // (what they rode stands in the world: writeEntities)
        if (!s.tags.empty()) {
            std::vector<NbtTag> tags;
            for (const std::string& t : s.tags) tags.push_back(str(t));
            p.put("Tags", NbtTag::ofList(std::move(tags)));
        }
        NbtTag abilities = p.get("abilities") != nullptr ? *p.get("abilities") : NbtTag::compound();
        const int mode = s.gameType < 0 ? job_.info->gameType : s.gameType;
        abilities.put("flying", NbtTag::ofBool(s.flying)).put("mayfly", NbtTag::ofBool(mode == 1 || mode == 3)).put("instabuild", NbtTag::ofBool(mode == 1)).put("invulnerable", NbtTag::ofBool(mode == 1 || mode == 3)).put("mayBuild", NbtTag::ofBool(mode != 2 && mode != 3));
        if (abilities.get("walkSpeed") == nullptr) abilities.put("walkSpeed", flt(0.1)).put("flySpeed", flt(0.05));
        p.put("abilities", std::move(abilities));

        // (a stack nobody touched keeps the game's own tag)
        const auto list = [&](const char* key, const std::vector<std::pair<int, ItemStack>>& slots, int upTo) {
            const NbtTag* had = p.get(key);
            std::vector<NbtTag> out;
            std::set<std::int64_t> filled;
            for (const auto& [slot, stack] : slots) {
                if (slot >= upTo) continue;
                out.push_back(std::move(itemOver(stack, slotOf(had, slot)).put("Slot", num(Type::Byte, slot)))), filled.insert(slot);
            }
            for (std::size_t i = 0; had != nullptr && i < had->items.size(); ++i)  // (and one Firecrest does not know stays)
                if (stackFromGame(had->items[i]).isEmpty() && !filled.contains(had->items[i].getInt("Slot"))) out.push_back(had->items[i]);
            p.put(key, NbtTag::ofList(std::move(out)));
        };
        list("Inventory", s.inventory, 36), list("EnderItems", save_.enderChest, 27);
        NbtTag worn = NbtTag::compound();
        static constexpr const char* kNames[] = {"feet", "legs", "chest", "head", "offhand"};
        for (const auto& [slot, stack] : s.inventory)
            if (slot >= 36 && slot <= 40) worn.put(kNames[slot - 36], itemOver(stack, p.get("equipment") != nullptr ? p.get("equipment")->get(kNames[slot - 36]) : nullptr));
        p.put("equipment", std::move(worn));
        NbtTag effects = save_.effects.type == Type::List ? save_.effects : NbtTag::ofList({});
        for (NbtTag& e : effects.items) e.put("id", str(full(e.getString("id"))));
        drop(p, {"active_effects"});
        if (!effects.items.empty()) p.put("active_effects", std::move(effects));
        if (!s.recipes.empty()) {
            NbtTag book = p.get("recipeBook") != nullptr ? *p.get("recipeBook") : NbtTag::compound();
            NbtTag known = book.get("recipes") != nullptr ? *book.get("recipes") : NbtTag::ofList({});
            std::set<std::string> have;
            for (const NbtTag& r : known.items) have.insert(r.text);
            for (const std::string& r : s.recipes)
                if (have.insert(full(r)).second) known.items.push_back(str(full(r)));
            p.put("recipeBook", std::move(book.put("recipes", std::move(known))));
        }
        p.put("seenCredits", NbtTag::ofBool(save_.seenCredits));
        const NbtTag& w = save_.weather;
        if (w.type == Type::Compound) {
            p.put("XpSeed", i32(w.getInt("EnchantmentSeed")));
            NbtTag warden = NbtTag::compound();
            warden.put("warning_level", i32(w.getInt("WardenWarningLevel"))).put("cooldown_ticks", i32(w.getInt("WardenCooldown"))).put("ticks_since_last_warning", i32(w.getInt("WardenTicksSinceWarning")));
            p.put("warden_spawn_tracker", std::move(warden));
            const auto place = [&](const char* key, const char* prefix, const char* dimension) {
                const std::string x = std::string(prefix) + "X", y = std::string(prefix) + "Y", z = std::string(prefix) + "Z";
                if (w.get(x) == nullptr) return drop(p, {key});
                const NbtTag pos = array(Type::IntArray, {w.getInt(x), w.getInt(y), w.getInt(z)});
                NbtTag at = p.get(key) != nullptr ? *p.get(key) : NbtTag::compound();
                if (at.get("pos") != nullptr && *at.get("pos") == pos && at.getString("dimension") == dimension) return;
                p.put(key, std::move(at.put("pos", pos).put("dimension", str(dimension))));
            };
            static constexpr const char* kIds[] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
            place("respawn", "Bed", kIds[w.getInt("BedAnchor") != 0 ? 1 : 0]);
            place("LastDeathLocation", "Death", kIds[std::clamp<std::int64_t>(w.getInt("DeathDimension"), 0, 2)]);
        }
        writeNbtFile(file, p, true);
    }
    static const NbtTag* slotOf(const NbtTag* list, int slot) {
        for (std::size_t i = 0; list != nullptr && i < list->items.size(); ++i)
            if (list->items[i].getInt("Slot") == slot) return &list->items[i];
        return nullptr;
    }
    static NbtTag itemOver(const ItemStack& stack, const NbtTag* had) {
        if (had != nullptr) {
            const ItemStack was = stackFromGame(*had);
            if (!was.isEmpty() && was.item == stack.item && was.count == stack.count && was.damage == stack.damage && was.components == stack.components && was.customName == stack.customName) return *had;
        }
        return gameItem(stack);
    }

    void progressFiles() const {
        if (who_.empty()) return;
        const auto read = [](const fs::path& file) {
            std::ifstream in(file, std::ios::binary);
            auto doc = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json::object();
            return doc.is_object() ? doc : nlohmann::json::object();
        };
        const fs::path statsFile = job_.world / "players" / "stats" / (who_ + ".json"), doneFile = job_.world / "players" / "advancements" / (who_ + ".json");
        nlohmann::json stats = read(statsFile), before = stats;
        for (const auto& [id, count] : save_.stats) {
            const std::size_t slash = id.find('/');
            if (slash != std::string::npos && count != 0) stats["stats"][full(id.substr(0, slash))][full(id.substr(slash + 1))] = count;
        }
        if (stats != before) stats["DataVersion"] = kCurrentDataVersion, writeText(statsFile, stats.dump());
        nlohmann::json done = read(doneFile);
        before = done;
        char now[40] = "2000-01-01 00:00:00 +0000";
        const std::time_t t = std::time(nullptr);
        if (const std::tm* utc = std::gmtime(&t)) (void)std::strftime(now, sizeof now, "%Y-%m-%d %H:%M:%S +0000", utc);
        for (const std::string& id : save_.advancements) {
            const std::string whole = full(id);
            if (done.contains(whole) && done[whole].is_object() && done[whole].value("done", false)) continue;
            const std::size_t colon = whole.find(':');
            const nlohmann::json asks = read(job_.dataRoot / "data" / whole.substr(0, colon) / "advancement" / (whole.substr(colon + 1) + ".json"));
            if (!asks.contains("criteria") || !asks["criteria"].is_object()) continue;  // (a data pack's, or none of the game's)
            nlohmann::json& a = done[whole];
            for (const auto& [name, criterion] : asks["criteria"].items())
                if (!a["criteria"].contains(name)) a["criteria"][name] = now;
            a["done"] = true;
        }
        if (done != before) done["DataVersion"] = kCurrentDataVersion, writeText(doneFile, done.dump());
    }

    // Last: from here on the world is as it was left in Firecrest.
    void level() {
        const fs::path file = job_.world / "level.dat";
        auto root = readNbtFile(file);
        NbtTag* d = root ? field(*root, "Data") : nullptr;
        if (d == nullptr) throw std::runtime_error("level.dat cannot be read");
        const std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        d->put("Time", num(Type::Long, save_.gameTime)).put("LastPlayed", num(Type::Long, now)).put("GameType", i32(job_.info->gameType));
        if (save_.difficulty >= 0 && save_.difficulty < 4) {
            static constexpr const char* kNames[] = {"peaceful", "easy", "normal", "hard"};
            NbtTag difficulty = d->get("difficulty_settings") != nullptr ? *d->get("difficulty_settings") : NbtTag::compound();
            d->put("difficulty_settings", std::move(difficulty.put("difficulty", str(kNames[save_.difficulty]))));
        }
        writeNbtFile(file, *root, true);
        note_.there = true, note_.time = save_.gameTime, note_.lastPlayed = now;
        if (!writeExchangeNote(job_.world, note_)) throw std::runtime_error("could not note what was written");
    }

    const GameWorldWrite& job_;
    GameWorldWritten& out_;
    const WorldSave& save_;
    ExchangeNote note_;
    GameEntityContext context_;
    std::string who_;
    bool skipped_ = false;  // the last chunk could not be made
    std::unordered_map<std::uint32_t, std::string> ids_;
};

}  // namespace

GameWorldWritten writeGameWorld(const GameWorldWrite& job) {
    GameWorldWritten out;
    if (job.parts.empty() || job.info == nullptr || job.registry == nullptr) return out.error = "nothing to write", out;
    for (const auto& part : job.parts) part.game->closeFiles();
    try {
        WorldWriter(job, out).all();
    } catch (const std::bad_alloc&) {
        out.error = "out of memory";
    } catch (const std::exception& e) {
        out.error = e.what();
    }
    for (const auto& part : job.parts) part.game->closeFiles();
    return out;
}

}  // namespace falcon
