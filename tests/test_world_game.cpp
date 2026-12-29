// A world folder of the game itself (falcon/world/game_world.hpp), made here: its region files, what its chests and signs become, its level.dat and player.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/game_entities.hpp"
#include "falcon/world/game_export.hpp"
#include "falcon/world/game_world.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/world/old_worlds.hpp"
#include "falcon/world/level_summary.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>

static int gFailures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) { \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++gFailures; \
        } \
    } while (0)

namespace {
using namespace falcon;
namespace fs = std::filesystem;
using Type = NbtTag::Type;
using Bytes = std::vector<unsigned char>;

NbtTag i32(std::int64_t v) { return NbtTag::ofInteger(Type::Int, v); }
NbtTag str(std::string v) { return NbtTag::ofString(std::move(v)); }
NbtTag tag() { return NbtTag::compound(); }
NbtTag ints(std::vector<std::int64_t> v, Type type = Type::IntArray) {
    NbtTag t;
    t.type = type, t.numbers = std::move(v);
    return t;
}
NbtTag real(double v, Type type = Type::Double) {
    NbtTag t;
    t.type = type, t.real = v;
    return t;
}
// `at(i)` for each of `count` entries, packed as the game does.
template <class At>
NbtTag packed(int count, int bits, const At& at) {
    std::vector<std::int64_t> longs(static_cast<std::size_t>((count + 64 / bits - 1) / (64 / bits)));
    for (int i = 0; i < count; ++i) longs[static_cast<std::size_t>(i / (64 / bits))] |= static_cast<std::int64_t>(static_cast<std::uint64_t>(at(i)) << (i % (64 / bits) * bits));
    return ints(std::move(longs), Type::LongArray);
}
void write(const fs::path& file, const Bytes& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}
void writeNbt(const fs::path& file, const NbtTag& root) { write(file, gzipStored(serializeNbt(root))); }

NbtTag chunkTag(int cx, int cz, const char* status = "minecraft:full") {
    const auto item = [](const char* id, int slot) { return tag().put("id", str(id)).put("count", i32(3)).put("Slot", NbtTag::ofInteger(Type::Byte, slot)); };
    const NbtTag log = tag().put("id", str("minecraft:oak_log")).put("properties", tag().put("axis", str("x")));
    std::vector<NbtTag> sections = {
        tag().put("Y", NbtTag::ofInteger(Type::Byte, 4)).put("block_states", tag().put("palette", NbtTag::ofList({str("minecraft:stone")}))).put("biomes", tag().put("palette", NbtTag::ofList({str("minecraft:desert")}))),
        // y 80 to 95: five kinds, the layer decides; a biome for every block, by the west and the east half
        tag().put("Y", NbtTag::ofInteger(Type::Byte, 5)).put("SkyLight", ints(std::vector<std::int64_t>(2048, 7), Type::ByteArray))
            .put("block_states", tag().put("palette", NbtTag::ofList({tag().put("", str("minecraft:air")), log, tag().put("", str("minecraft:no_such_block")), tag().put("", str("minecraft:chest")), tag().put("", str("minecraft:dirt"))}))
                                     .put("data", packed(4096, 4, [](int i) { return i == 0 ? 3 : i >> 8 < 4 ? i >> 8 : 4; })))
            .put("biomes", tag().put("palette", NbtTag::ofList({str("minecraft:desert"), str("minecraft:forest")})).put("data", packed(4096, 1, [](int i) { return (i & 15) >= 8; })))};
    std::vector<NbtTag> held = {tag().put("id", str("minecraft:chest")).put("x", i32(cx * 16)).put("y", i32(80)).put("z", i32(cz * 16)).put("Items", NbtTag::ofList({item("minecraft:stone", 5), item("minecraft:no_such_item", 6)}))};
    return tag().put("DataVersion", i32(kCurrentDataVersion)).put("status", str(status)).put("xPos", i32(cx)).put("zPos", i32(cz)).put("Heightmaps", tag().put("X", packed(256, 9, [](int) { return 5; })))
        .put("sections", NbtTag::ofList(std::move(sections))).put("block_entities", NbtTag::ofList(std::move(held)));
}

void test_region_files(const BlockRegistry& blocks, const fs::path& dir) {
    // Chunks 0 to 5 in a row: gzip, zlib, not packed, in a file of its own, unfinished, cut off.
    Bytes file(8192, 0);
    const auto put = [&](int cx, unsigned char packing, Bytes body, std::size_t claimed = 0) {
        if ((packing & 128) != 0) write(dir / "region" / ("c." + std::to_string(cx) + ".0.mcc"), body), body.clear();
        const std::size_t at = file.size(), length = (claimed ? claimed : body.size()) + 1, sectors = (body.size() + 5 + 4095) / 4096;
        file.resize(at + sectors * 4096, 0);
        for (std::size_t i = 0; i < 4; ++i) file[at + i] = static_cast<unsigned char>(length >> (24 - 8 * i));
        file[at + 4] = packing;
        std::copy(body.begin(), body.end(), file.begin() + static_cast<std::ptrdiff_t>(at + 5));
        const std::size_t place = at / 4096 << 8 | sectors;
        for (std::size_t i = 0; i < 4; ++i) file[static_cast<std::size_t>(cx) * 4 + i] = static_cast<unsigned char>(place >> (24 - 8 * i));
    };
    const auto zlib = [](const Bytes& raw) {  // (deflate as gzipStored has it, in zlib's wrapping; the sum at its end is not looked at)
        const Bytes gz = gzipStored(raw);
        Bytes out = {0x78, 0x01};
        out.insert(out.end(), gz.begin() + 10, gz.end() - 8);
        return out;
    };
    put(0, 1, gzipStored(serializeNbt(chunkTag(0, 0))));
    put(1, 2, zlib(serializeNbt(chunkTag(1, 0))));
    put(2, 3, serializeNbt(chunkTag(2, 0)));
    put(3, 130, zlib(serializeNbt(chunkTag(3, 0))));
    put(4, 2, zlib(serializeNbt(chunkTag(4, 0, "minecraft:terrain"))));
    Bytes cut = zlib(serializeNbt(chunkTag(5, 0)));
    cut.resize(cut.size() / 2);
    put(5, 2, cut);
    put(6, 4, {1, 2, 3});
    put(7, 2, {1, 2, 3}, 1 << 20);
    write(dir / "region" / "r.0.0.mca", file);

    GameChunks chunks(dir, blocks, {"plains", "desert", "forest"});
    for (int cx = 0; cx < 4; ++cx) {
        std::vector<NbtTag> held;
        const auto c = chunks.read(cx, 0, held);
        CHECK(c != nullptr);
        if (!c) continue;
        CHECK(c->at(3, 70, 9) == *blocks.find("stone") && c->at(3, 63, 9) == Block::Air && c->at(3, 96, 9) == Block::Air);
        CHECK(c->at(1, 80, 0) == Block::Air && blocks.get(c->at(4, 81, 15), "axis") == "x" && c->at(4, 82, 3) == Block::Air && blocks.type(c->at(0, 80, 0)).name == "chest" && c->at(15, 95, 15) == *blocks.find("dirt"));
        const auto biome = [&](int x, int y, int z) { return c->biomes->ids[static_cast<std::size_t>(((z >> 2) * 4 + (x >> 2)) * BiomeGrid::kQuartsY + ((y - kMinY) >> 2))]; };
        CHECK(biome(0, 70, 0) == 1 && biome(0, 85, 0) == 1 && biome(9, 85, 0) == 2 && biome(9, 300, 12) == 2 && biome(9, -60, 12) == 1);  // (above and below: the nearest)
        CHECK(held.size() == 1);
        BlockStorages storages;
        worldgen::ChunkExtras rest;
        CHECK(held.size() == 1 && takeOverBlockEntity(held[0], storages, rest));
        const BlockStorage* chest = storages.find({cx * 16, 80, 0});
        CHECK(chest != nullptr && const_cast<BlockStorage*>(chest)->items.item(5).count == 3 && const_cast<BlockStorage*>(chest)->items.item(6).isEmpty());
    }
    std::vector<NbtTag> held;
    for (const int cx : {4, 5, 6, 7, 8, 40}) CHECK(chunks.read(cx, 0, held) == nullptr);
    // Taken over once: its blocks go on coming, what they held does not, over a save too.
    chunks.take({1, 0}), chunks.take({2, 0});
    CHECK(chunks.read(1, 0, held) != nullptr && held.empty());
    GameChunks again(dir, blocks, {});
    again.takenFromNbt(chunks.takenToNbt({{2, 0}}));
    CHECK(again.taken({1, 0}) && !again.taken({2, 0}));
}

void test_taken_over_blocks() {
    BlockStorages to;
    worldgen::ChunkExtras rest;
    const auto at = [](const char* block, int x) { return tag().put("id", str(block)).put("x", i32(x)).put("y", i32(1)).put("z", i32(2)); };
    CHECK(takeOverBlockEntity(at("chest", 0).put("LootTable", str("minecraft:chests/simple_dungeon")), to, rest) && to.size() == 0);
    CHECK(rest.loot.size() == 1 && rest.loot[0].table == "chests/simple_dungeon");
    CHECK(!takeOverBlockEntity(at("chest", 1), to, rest) && !takeOverBlockEntity(at("sculk_sensor", 1), to, rest));
    CHECK(takeOverBlockEntity(at("oak_wall_sign", 2).put("front_text", tag().put("color", str("red"))), to, rest));
    CHECK(to.find({2, 1, 2}) != nullptr && to.find({2, 1, 2})->kind == StorageKind::Sign && to.find({2, 1, 2})->data.get("front_text") != nullptr && to.find({2, 1, 2})->data.get("x") == nullptr);
    CHECK(takeOverBlockEntity(at("furnace", 3).put("lit_time_remaining", i32(40)).put("cooking_time_spent", i32(7)), to, rest) && to.find({3, 1, 2})->furnace.litTimeRemaining == 40 && to.find({3, 1, 2})->furnace.cookingProgress == 7);
    CHECK(takeOverBlockEntity(at("beacon", 4).put("primary_effect", str("minecraft:haste")), to, rest) && to.find({4, 1, 2})->data.getInt("primary") == 3);
    CHECK(takeOverBlockEntity(at("end_gateway", 5).put("exit_portal", ints({7, 8, 9})), to, rest) && rest.gateways.size() == 1 && rest.gateways[0].exit[1] == 8);
    CHECK(takeOverBlockEntity(at("decorated_pot", 6).put("sherds", tag().put("front", tag().put("id", str("minecraft:heart_pottery_sherd")))), to, rest));
    CHECK(to.find({6, 1, 2})->data.get("sherds")->items.size() == 4 && to.find({6, 1, 2})->data.get("sherds")->items[3].text == "minecraft:heart_pottery_sherd" && to.find({6, 1, 2})->data.get("sherds")->items[0].text == "minecraft:brick");
    to.find({3, 1, 2})->furnace.litTimeRemaining = 1;
    CHECK(!takeOverBlockEntity(at("furnace", 3), to, rest) && to.find({3, 1, 2})->furnace.litTimeRemaining == 1);  // (what we have stays)
}

// Changes into the game's files and back: what we changed is there, and what we know nothing of still is.
void test_written_back(const BlockRegistry& blocks, const fs::path& world, const LevelInfo& info) {
    const fs::path dim = world / "dimensions" / "minecraft" / "overworld";
    const NbtTag cow = tag().put("id", str("minecraft:cow")).put("Pos", NbtTag::ofList({real(5.5), real(84), real(5.5)})).put("Health", real(6, Type::Float)).put("UUID", ints({1, 2, 3, 4})).put("strange", i32(77));
    const NbtTag arrow = tag().put("id", str("minecraft:arrow")).put("Pos", NbtTag::ofList({real(6.5), real(84), real(5.5)})).put("UUID", ints({5, 6, 7, 8}));
    {
        RegionWriter regions(dim / "region"), entities(dim / "entities");
        CHECK(regions.put(0, 0, chunkTag(0, 0)) && regions.put(1, 0, chunkTag(1, 0)));
        CHECK(entities.put(0, 0, tag().put("DataVersion", i32(kCurrentDataVersion)).put("Position", ints({0, 0})).put("Entities", NbtTag::ofList({cow, arrow}))));
    }
    {  // a marker, which data packs keep things in: there and back, and through our own save
        const NbtTag marker = tag().put("id", str("minecraft:marker")).put("Pos", NbtTag::ofList({real(1.5), real(70), real(2.5)})).put("data", tag().put("owner", i32(3))).put("Tags", NbtTag::ofList({str("mine")}));
        GameEntities in;
        takeOverEntities(NbtTag::ofList({marker}), {}, in);
        CHECK(in.items.size() == 1 && in.items[0].marker && !in.items[0].gone() && in.items[0].tags.size() == 1);
        std::vector<PlacedEntity> out;
        itemsToGame(in.items, {}, out);
        CHECK(out.size() == 1 && out[0].second.getString("id") == "minecraft:marker" && out[0].second.get("data")->getInt("owner") == 3 && out[0].second.get("Tags")->items.size() == 1);
        WorldSave kept, back;
        WorldEdits none, noneBack;
        kept.items = in.items;
        std::string error;
        CHECK(writeWorldSave(world / "marker.dat", kept, none, blocks).empty() && readWorldSave(world / "marker.dat", back, noneBack, blocks, error));
        CHECK(back.items.size() == 1 && back.items[0].marker && back.items[0].marker->getInt("owner") == 3 && back.items[0].tags == in.items[0].tags && back.items[0].y == 70.0);
    }
    const auto game = std::make_shared<GameChunks>(dim, blocks, std::vector<std::string>{"minecraft:desert", "minecraft:forest"});
    std::vector<NbtTag> held;
    CHECK(game->read(0, 0, held) != nullptr && held.size() == 1);
    GameEntities there;
    takeOverEntities(game->entities(0, 0), {}, there);
    CHECK(there.mobs.items.size() == 1 && there.mobs.items[0].getString("id") == "cow" && there.mobs.items[0].getDouble("health") == 6.0);
    game->take({0, 0}), game->takeEntities({0, 0});

    WorldSave save;
    WorldEdits edits;
    BlockStorages storages;
    worldgen::ChunkExtras rest;
    CHECK(takeOverBlockEntity(held[0], storages, rest));
    storages.markAsWas({0, 80, 0});
    there.mobs.items[0].put("health", real(3, Type::Float));
    save.mobs = tag().put("mobs", there.mobs), save.gameTime = 6000, save.containers = storages.toNbt(), save.taken = game->takenToNbt(), save.takenMobs = game->entitiesTakenToNbt();
    GameWorldWrite job;
    job.world = world, job.info = &info, job.registry = &blocks, job.playerIn = "minecraft:overworld";
    job.parts.push_back({"minecraft:overworld", 0, game, &save, &edits, {}});
    const auto first = writeGameWorld(job);
    CHECK(first.error.empty() && first.chunks == 0 && first.entityChunks == 1);  // (the chest is as it was)

    edits.set(1, 84, 1, *blocks.parse("oak_log[axis=y]"));
    edits.set(2, 84, 1, *blocks.parse("chest"));
    storages.find({0, 80, 0})->items.item(5).count = 9;
    save.containers = storages.toNbt();
    const auto second = writeGameWorld(job);
    CHECK(second.error.empty() && second.chunks == 1 && second.blocks == 2 && second.entityChunks == 0);
    CHECK(writeGameWorld(job).chunks == 0);

    GameChunks again(dim, blocks, {"minecraft:desert", "minecraft:forest"});
    held.clear();
    const auto chunk = again.read(0, 0, held);
    CHECK(chunk != nullptr && chunk->at(1, 84, 1) == *blocks.parse("oak_log[axis=y]") && chunk->at(3, 84, 1) == *blocks.parse("dirt") && chunk->at(0, 80, 0) == *blocks.parse("chest"));
    CHECK(chunk != nullptr && chunk->biomes && chunk->biomes->at(12, 84, 1) == 1 && chunk->biomes->at(2, 84, 1) == 0);
    const auto raw = again.packed("region", 0, 0);
    NbtPart whole;
    whole.keep = [](std::string_view, int) { return true; };
    const auto root = parseNbt(raw.data(), raw.size(), whole);
    CHECK(root && root->get("block_entities")->items.size() == 2);
    const NbtTag* items = root ? root->get("block_entities")->items[0].get("Items") : nullptr;
    CHECK(items != nullptr && items->items.size() == 2 && items->items[0].getInt("count") == 9 && items->items[1].getString("id") == "minecraft:no_such_item");
    CHECK(root && root->get("sections")->items[1].get("block_states")->get("palette")->items[2].getString("") == "minecraft:no_such_block");
    const NbtTag list = again.entities(0, 0);
    CHECK(list.items.size() == 2);
    for (const NbtTag& e : list.items)
        if (e.getString("id") == "minecraft:cow") CHECK(e.getDouble("Health") == 3.0 && e.getInt("strange") == 77 && e.get("UUID")->numbers == std::vector<std::int64_t>({1, 2, 3, 4}));

    CHECK(!gamePlayedSince(world, readExchangeNote(world), 6000));
    ExchangeNote other = readExchangeNote(world);
    ++other.time;
    CHECK(gamePlayedSince(world, other, 6000));
    const NbtNumbers& bytes = there.mobs.items[0].get("origin")->numbers;
    CHECK(!bytes.empty());
}

// Worlds of older versions (old_worlds.hpp): a few of each form, and a 1.12 and a 1.15 world's folder with a chunk in it.
void test_older_worlds(const BlockRegistry& blocks, const fs::path& dir) {
    CHECK(flatBlock(17, 4) == "oak_log[axis=x]" && flatBlock(5, 1) == "spruce_planks" && currentBiome("minecraft:mountains") == "minecraft:windswept_hills");
    const auto upgraded = [](const char* text, int version, void (*how)(NbtTag&, int)) {
        NbtTag t = parseSnbt(text).value();
        how(t, version);
        return t;
    };
    const NbtTag sword = upgraded("{id:\"minecraft:diamond_sword\",Count:1b,Damage:9s,tag:{ench:[{id:16s,lvl:5s}],display:{Name:\"Old one\"}}}", 1343, upgradeItem);
    const NbtTag* c = sword.get("components");
    CHECK(sword.getInt("count") == 1 && c && c->getInt("minecraft:damage") == 9 && c->get("minecraft:enchantments")->getInt("minecraft:sharpness") == 5 && c->get("minecraft:custom_name")->getString("text") == "Old one");
    const NbtTag dye = upgraded("{id:351s,Count:2b,Damage:4s}", 99, upgradeItem);
    CHECK(dye.getString("id") == "minecraft:lapis_lazuli" && dye.getInt("count") == 2 && dye.get("components") == nullptr);
    const NbtTag pig = upgraded("{id:\"minecraft:zombie_pigman\",UUIDMost:1L,UUIDLeast:2L,HandItems:[{id:\"minecraft:stick\",Count:1b,Damage:0s},{}]}", 1343, upgradeEntity);
    CHECK(pig.getString("id") == "minecraft:zombified_piglin" && pig.get("UUID")->numbers == std::vector<std::int64_t>({0, 1, 0, 2}) && pig.get("equipment")->get("mainhand") != nullptr);

    std::error_code ec;
    for (const int version : {1343, 2225}) {
        const fs::path world = dir / std::to_string(version);
        NbtTag section = tag().put("Y", NbtTag::ofInteger(Type::Byte, 4));
        const auto kind = [](int i) { return i % 17; };
        if (version < kFlattened) {
            NbtTag ids = ints(std::vector<std::int64_t>(4096), Type::ByteArray), data = ints(std::vector<std::int64_t>(2048), Type::ByteArray);
            for (int i = 0; i < 4096; ++i)
                if (kind(i) == 16) ids.numbers.set(static_cast<std::size_t>(i), 17), data.numbers.set(static_cast<std::size_t>(i / 2), data.numbers[static_cast<std::size_t>(i / 2)] | 4 << (i % 2 * 4));  // an oak log lying west to east
                else ids.numbers.set(static_cast<std::size_t>(i), 1);
            section.put("Blocks", std::move(ids)).put("Data", std::move(data));
        } else {  // 17 kinds take 5 bits, and an entry may begin in one long and end in the next
            std::vector<NbtTag> palette(16, tag().put("Name", str("minecraft:stone")));
            palette.push_back(tag().put("Name", str("minecraft:oak_log")).put("Properties", tag().put("axis", str("x"))));
            std::vector<std::int64_t> longs(320);
            for (int i = 0; i < 4096 * 5; ++i)
                if ((kind(i / 5) >> (i % 5) & 1) != 0) longs[static_cast<std::size_t>(i / 64)] |= static_cast<std::int64_t>(std::uint64_t{1} << (i % 64));
            section.put("Palette", NbtTag::ofList(std::move(palette))).put("BlockStates", ints(std::move(longs), Type::LongArray));
        }
        NbtTag level = tag().put("Status", str("full")).put("TerrainPopulated", NbtTag::ofBool(true)).put("Sections", NbtTag::ofList({std::move(section)}));
        level.put("Entities", NbtTag::ofList({parseSnbt("{id:\"minecraft:cow\",UUIDMost:1L,UUIDLeast:2L,Pos:[1d,80d,1d]}").value()}));
        writeNbt(world / "level.dat", tag().put("Data", tag().put("DataVersion", i32(version)).put("RandomSeed", i32(7)).put("generatorName", str("flat")).put("GameRules", tag().put("doDaylightCycle", str("false")))
                                                            .put("Version", tag().put("Name", str("old"))).put("SpawnX", i32(3)).put("SpawnY", i32(70)).put("SpawnZ", i32(4))));
        {
            RegionWriter regions(world / "region");
            CHECK(regions.put(0, 0, tag().put("DataVersion", i32(version)).put("Level", std::move(level))));
        }
        const auto before = readLevelInfo(world);
        CHECK(before && before->oldVersion == "old" && !before->fromGame);
        CHECK(upgradeGameFolder(world).empty() && !fs::exists(world / "region", ec) && fs::exists(world / "level.dat_before", ec));
        const auto after = readLevelInfo(world);
        CHECK(after && after->fromGame && after->unreadable.empty() && after->seed == 7 && after->style == TerrainStyle::Flat && readExchangeNote(world).from == version);
        if (!after) continue;
        CHECK(readGameSave(world, *after, "").save.gameRules.at("advance_time") == "false");

        GameChunks chunks(world / "dimensions" / "minecraft" / "overworld", blocks, {"minecraft:plains"});
        std::vector<NbtTag> held;
        auto under = std::make_shared<Chunk>();
        SectionBuilder bedrock;
        bedrock.fill(commonBlocks().bedrock);
        under->sections[0] = bedrock.build();
        const auto chunk = chunks.read(0, 0, held, [&] { return under; });
        CHECK(chunk && chunk->at(0, 64, 1) == blocks.parse("oak_log[axis=x]") && chunk->at(1, 64, 1) == commonBlocks().stone && chunk->at(3, kMinY, 3) == commonBlocks().bedrock);
        CHECK(chunks.entities(0, 0).items.size() == 1);
    }
}

void test_game_level(const BlockRegistry& blocks, const fs::path& world) {
    const auto noise = [](const char* settings, const char* preset) {
        return tag().put("generator", tag().put("type", str("minecraft:noise")).put("settings", str(settings)).put("biome_source", tag().put("type", str("minecraft:multi_noise")).put("preset", str(preset))));
    };
    NbtTag nether = noise("minecraft:nether", "minecraft:nether"), end = tag().put("generator", tag().put("type", str("minecraft:noise")).put("settings", str("minecraft:end")).put("biome_source", tag().put("type", str("minecraft:the_end"))));
    const auto level = [&](int version, const NbtTag& overworld) {
        writeNbt(world / "level.dat", tag().put("Data", tag().put("LevelName", str("Theirs")).put("DataVersion", i32(version)).put("GameType", i32(0)).put("Time", NbtTag::ofInteger(Type::Long, 5000))
                     .put("difficulty_settings", tag().put("difficulty", str("hard"))).put("spawn", tag().put("pos", ints({10, 70, -4}))).put("singleplayer_uuid", ints({0x01020304, 0x05060708, -1, 2}))));
        writeNbt(world / "data" / "minecraft" / "world_gen_settings.dat", tag().put("data", tag().put("seed", NbtTag::ofInteger(Type::Long, 77)).put("bonus_chest", NbtTag::ofBool(true))
                     .put("dimensions", tag().put("minecraft:overworld", overworld).put("minecraft:the_nether", nether).put("minecraft:the_end", end))));
        return readLevelInfo(world);
    };
    const NbtTag plain = noise("minecraft:overworld", "minecraft:overworld");
    const auto older = level(kCurrentDataVersion - 1, plain), newer = level(kCurrentDataVersion + 1, plain), strange = level(kCurrentDataVersion, noise("minecraft:caves", "minecraft:overworld"));
    CHECK(older && !older->keepsSave() && older->unreadable.find("older") != std::string::npos);
    CHECK(newer && !newer->keepsSave() && newer->unreadable.find("newer") != std::string::npos);
    CHECK(strange && !strange->keepsSave() && !strange->unreadable.empty());
    CHECK(level(kCurrentDataVersion, noise("minecraft:large_biomes", "minecraft:overworld"))->preset == "minecraft:large_biomes");
    CHECK(level(kCurrentDataVersion, noise("minecraft:amplified", "minecraft:overworld"))->style == TerrainStyle::Amplified);
    const auto flat = level(kCurrentDataVersion, tag().put("generator", tag().put("type", str("minecraft:flat")).put("settings", tag().put("biome", str("minecraft:desert")).put("layers", NbtTag::ofList({tag().put("block", str("minecraft:sand")).put("height", i32(3))})))));
    CHECK(flat && flat->fromGame && flat->style == TerrainStyle::Flat && flat->flat == "3*minecraft:sand;minecraft:desert");
    const auto info = level(kCurrentDataVersion, plain);
    CHECK(info && info->fromGame && info->unreadable.empty() && info->seed == 77 && !info->bonusChest && info->neighbours && info->spawn && (*info->spawn)[0] == 10.5 && info->player == "01020304-0506-0708-ffff-ffff00000002");
    if (!info) return;

    writeNbt(world / "data" / "minecraft" / "game_rules.dat", tag().put("data", tag().put("minecraft:keep_inventory", NbtTag::ofBool(true)).put("minecraft:random_tick_speed", i32(5))));
    writeNbt(world / "data" / "minecraft" / "world_clocks.dat", tag().put("data", tag().put("minecraft:overworld", tag().put("total_ticks", NbtTag::ofInteger(Type::Long, 13000)))));
    writeNbt(world / "players" / "data" / (info->player + ".dat"), tag().put("Pos", NbtTag::ofList({real(1.5), real(40), real(-2.5)})).put("Dimension", str("minecraft:the_nether")).put("Health", real(7, Type::Float))
                 .put("Inventory", NbtTag::ofList({tag().put("Slot", NbtTag::ofInteger(Type::Byte, 2)).put("id", str("minecraft:stone")).put("count", i32(9))}))
                 .put("equipment", tag().put("head", tag().put("id", str("minecraft:iron_helmet")).put("count", i32(1)).put("components", tag().put("minecraft:damage", i32(4)))))
                 .put("respawn", tag().put("pos", ints({4, 65, 6})).put("dimension", str("minecraft:overworld"))));
    const GameSave s = readGameSave(world, *info, "");
    CHECK(s.save.hasPlayer && s.dimension == "minecraft:the_nether" && s.save.player.x == 1.5 && s.save.player.health == 7.0f && s.save.difficulty == 3 && s.save.gameTime == 5000 && s.save.dayTime == 13000);
    CHECK(s.save.gameRules.at("keep_inventory") == "true" && s.save.gameRules.at("random_tick_speed") == "5" && s.save.weather.getInt("BedY") == 65);
    CHECK(s.save.player.inventory.size() == 2 && s.save.player.inventory[0].first == 2 && s.save.player.inventory[0].second.count == 9 && s.save.player.inventory[1].first == 39 && s.save.player.inventory[1].second.damage == 4);
    test_written_back(blocks, world, *info);
}
}  // namespace

int testGameWorlds(const falcon::BlockRegistry& blocks) {
    const fs::path dir = fs::temp_directory_path() / "falcon_test_game_world";
    std::error_code ec;
    fs::remove_all(dir, ec);
    test_region_files(blocks, dir / "dimension");
    test_taken_over_blocks();
    test_game_level(blocks, dir / "world");
    test_older_worlds(blocks, dir / "older");
    fs::remove_all(dir, ec);
    return gFailures;
}
