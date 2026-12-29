// Rules of the world on the game's own data: how long blocks take to dig and what they drop, blocks that fall, burn and explode, redstone, and the command tree.
// (Needs the game's exported data; without it the tests say so and pass.)
#include "falcon/packs/pack_store.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/assets/asset_locator.hpp"
#include "falcon/game/command_data.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/dialog_screen.hpp"
#include "falcon/game/mining.hpp"
#include "falcon/game/scoreboard.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/sculk_spread.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/redstone.hpp"
#include "falcon/world/rails.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/random_sequences.hpp"
#include "falcon/world/world_save.hpp"
#include "../src/game/command_runner.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace {
int g_failures = 0;
}

#define CHECK(expr)                                                                        \
    do {                                                                                   \
        if (!(expr)) {                                                                     \
            std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " << #expr << '\n'; \
            ++g_failures;                                                                  \
        }                                                                                  \
    } while (false)

using namespace falcon;

int testFrameComparator(const BlockRegistry& blocks);  // test_world_frames.cpp
int testGameWorlds(const falcon::BlockRegistry& blocks);  // (test_world_game.cpp)
int testPortals(const BlockRegistry& blocks);  // test_world_portals.cpp
int testClientPiston(const BlockRegistry& blocks);
int testStructureLoot(const std::filesystem::path& dataDir, const std::filesystem::path& cacheDir, const BlockRegistry& blocks);  // test_world_structures.cpp

// The game's command tree: what parses, what is suggested, what the usage says.
void test_command_data(const CommandTree& tree, const CommandContext& cheats, const BlockRegistry& blocks);
void test_commands_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto tree = CommandTree::loadFromGameData(dataDir, error);
    CHECK(tree != nullptr);
    if (!tree) {
        std::printf("  commands failed: %s\n", error.c_str());
        return;
    }
    std::vector<std::string> itemNames, blockNames;
    for (const ItemType& t : itemRegistry().items()) itemNames.push_back("minecraft:" + t.name);
    for (const BlockType& t : blocks.blocks()) blockNames.push_back("minecraft:" + t.name);
    CommandContext cheats;
    cheats.playerName = "Steve";
    cheats.cheats = true;
    cheats.names = [&](const std::string& registry) -> const std::vector<std::string>& {
        static const std::vector<std::string> none;
        return registry == "minecraft:item" ? itemNames : registry == "minecraft:block" ? blockNames : none;
    };
    CommandContext plain = cheats;
    plain.cheats = false;
    const auto parses = [&](const char* text) { return parseCommand(*tree, cheats, text).complete; };
    CHECK(parses("give @s diamond 2") && parses("give Steve minecraft:diamond_sword") && parses("gamemode creative") && parses("kill") && parses("seed"));
    CHECK(!parses("give @s diamond 0") && !parses("experience add @s 1.5") && parses("tellraw @a \"hi\"") && parses("scoreboard players reset *"));  // each argument's own limits
    CHECK(parses("tp @s ~ ~ ~") && parses("tp ~ 70 ~") && parses("teleport @s @a") && parses("setblock ~ ~-1 ~ oak_stairs[facing=east]"));
    CHECK(parses("fill 0 0 0 1 1 1 stone replace dirt") && parses("fill ~ ~ ~ ~5 ~5 ~5 glass hollow") && parses("execute as @a run say hi") && parses("gamerule random_tick_speed 0"));
    CHECK(parses("summon tnt ~ ~ ~ {fuse:20}") && parses("xp add @s 5 levels") && parses("say hello  there"));
    CHECK(!parses("give @s") && !parses("give") && !parses("gamemode") && !parses("seed ") && !parses("nonsense 1 2"));
    const CommandParse badMode = parseCommand(*tree, cheats, "gamemode foo");
    CHECK(!badMode.complete && badMode.error == "Invalid game mode 'foo'" && badMode.errorAt == 9);
    const CommandParse badItem = parseCommand(*tree, cheats, "give @s notanitem");
    CHECK(!badItem.complete && badItem.error == "Unknown item 'minecraft:notanitem'");
    const CommandParse badCount = parseCommand(*tree, cheats, "give @s stone abc");
    CHECK(!badCount.complete && badCount.error == "Expected integer");
    CHECK(parseCommand(*tree, cheats, "nonsense").error == "command.unknown.command");
    {  // A function's line is read up to the "run": what follows is read when it is run.
        CommandContext line = cheats;
        line.upToRun = true;
        const CommandParse some = parseCommand(*tree, line, "execute as @a at @s if score @s a matches 1.. run give @s nothing"), all = parseCommand(*tree, cheats, "execute as @a run give @s stone 5");
        CHECK(some.complete && some.parts.back().node->redirectsToRoot && some.parts.size() == 12 && all.complete && all.parts.size() == 8);
        CHECK(!parseCommand(*tree, line, "execute as @a run").complete && !parseCommand(*tree, line, "execute az @a run help").complete && !parseCommand(*tree, line, "give @s nothing").complete);
    }
    {  // type= given more than once: all of them hold
        const auto passes = [](std::vector<std::string> wanted, const std::string& type) {
            std::multimap<std::string, std::string> options{{"limit", "5"}};
            for (const std::string& w : wanted) options.emplace("type", w);
            return selectorTypesPass(options, [&](const std::string& w) { return w == type; });
        };
        CHECK(!passes({"!player", "!villager", "!cat"}, "player") && !passes({"!player", "!villager", "!cat"}, "villager") && !passes({"!player", "!villager", "!cat"}, "cat"));
        CHECK(passes({"!player", "!villager", "!cat"}, "zombie") && passes({"zombie"}, "zombie") && !passes({"zombie"}, "cat") && passes({}, "cat"));
    }
    CHECK(parseCommand(*tree, cheats, "give @s").error == "command.unknown.command" && parseCommand(*tree, cheats, "give @s").errorAt == 7);
    // Without cheats only the commands anyone may use are there.
    CHECK(!parseCommand(*tree, plain, "give @s stone").complete && parseCommand(*tree, plain, "help").complete);
    // The parts of a command, for the colours and for running it.
    const CommandParse give = parseCommand(*tree, cheats, "give @s stone 5");
    CHECK(give.parts.size() == 4 && give.parts[0].node->name == "give" && !give.parts[0].node->isArgument() && give.parts[1].node->name == "targets" && give.parts[3].node->name == "count");
    CHECK(give.parts[3].start == 14 && give.parts[3].end == 15);
    // Suggestions: the words of a node, the values an argument knows, the rest of a name.
    const auto has = [](const CommandSuggestions& s, const char* what) { return std::find(s.list.begin(), s.list.end(), what) != s.list.end(); };
    const CommandSuggestions root = suggestCommands(*tree, cheats, "");
    CHECK(has(root, "give") && has(root, "gamemode") && has(root, "tp") && has(root, "help") && root.start == 0);
    CHECK(!has(suggestCommands(*tree, plain, ""), "give") && has(suggestCommands(*tree, plain, ""), "help"));
    CHECK(suggestCommands(*tree, cheats, "gamem").list == std::vector<std::string>{"gamemode"} && suggestCommands(*tree, cheats, "gamem").start == 0);
    const CommandSuggestions modes = suggestCommands(*tree, cheats, "gamemode c");
    CHECK(modes.list == std::vector<std::string>{"creative"} && modes.start == 9);
    const CommandSuggestions diamonds = suggestCommands(*tree, cheats, "give @s dia");
    CHECK(has(diamonds, "minecraft:diamond") && has(diamonds, "minecraft:diamond_pickaxe") && !has(diamonds, "minecraft:stone") && diamonds.start == 8);
    CHECK(has(suggestCommands(*tree, cheats, "give @s pick"), "minecraft:iron_pickaxe"));  // (the start of any word of the name)
    CHECK(has(suggestCommands(*tree, cheats, "setblock ~ ~ "), "~") && has(suggestCommands(*tree, cheats, "setblock ~ ~ ~ gla"), "minecraft:glass"));
    const CommandSuggestions tp = suggestCommands(*tree, cheats, "tp @s ");
    CHECK(has(tp, "@a") && has(tp, "~") && has(tp, "Steve"));  // an entity to go to, or a position
    CHECK(has(suggestCommands(*tree, cheats, "fill ~ ~ ~ ~ ~ ~ stone "), "replace") && has(suggestCommands(*tree, cheats, "execute "), "as"));
    CHECK(has(suggestCommands(*tree, cheats, "gamerule random"), "random_tick_speed") && has(suggestCommands(*tree, cheats, "gamerule keep_inventory "), "true"));
    // Usage: what could come next.
    const auto usage = commandUsage(*tree, cheats, "give @s diamond ");
    CHECK(usage.size() == 1 && usage[0] == "<count>");
    CHECK(commandUsage(*tree, cheats, "give ")[0] == "<item> [<count>]" || commandUsage(*tree, cheats, "give @s ")[0] == "<item> [<count>]");
    const CommandNode* giveNode = tree->resolve({"give"});
    CHECK(giveNode != nullptr && commandUsageLine(*tree, *giveNode, true) == "/give <targets> <item> [<count>]");
    test_command_data(*tree, cheats, blocks);
}

// What the commands keep and work out: a data pack's functions, macros, number providers, changed attributes, random sequences, and the state saved with the world.
void test_command_data(const CommandTree& tree, const CommandContext& cheats, const BlockRegistry& blocks) {
    namespace fs = std::filesystem;
    const fs::path packs = fs::temp_directory_path() / "falcon_test_packs";
    fs::remove_all(packs);
    const auto write = [&](const char* path, const char* text) {
        fs::create_directories((packs / path).parent_path());
        std::ofstream(packs / path, std::ios::binary) << text;
    };
    write("a/pack.mcmeta", R"({"pack":{"description":"First","min_format":88,"max_format":88}})");
    write("a/data/t/function/hello.mcfunction", "# a comment\nsay one \\\n  two\r\n\n$say $(who)\n");
    write("a/data/minecraft/tags/function/tick.json", R"({"values":["t:hello"]})");
    write("b/pack.mcmeta", R"({"pack":{"description":"Second","min_format":88,"max_format":88}})");
    write("b/data/t/function/hello.mcfunction", "say over\n");
    DataPacks read;
    read.read(packs, {"file/b"}, {});
    CHECK(read.found().size() == 2 && read.description("file/a") == "First");
    const DataPacks::Lines hello = read.function("t:hello");
    CHECK(hello != nullptr && hello->size() == 2 && (*hello)[0] == "say one two" && (*hello)[1] == "$say $(who)");
    CHECK(read.named("#minecraft:tick") == std::vector<std::string>{"t:hello"} && read.named("t:nothing").empty());
    read.read(packs, {}, {});
    CHECK(read.function("t:hello") != nullptr && (*read.function("t:hello"))[0] == "say over");  // (the later pack wins)
    {  // Hundreds of functions with much the same names: each is found by its own, and one asked for again is the one that was kept.
        for (int i = 0; i < 300; ++i) write(("b/data/t/function/a/long/way/down/number_" + std::to_string(i) + ".mcfunction").c_str(), ("say " + std::to_string(i)).c_str());
        read.read(packs, {}, {});
        bool all = read.functionNames().size() == 302;  // (with t:hello and the tag)
        for (int i = 0; i < 300; ++i) {
            const DataPacks::Lines lines = read.function("t:a/long/way/down/number_" + std::to_string(i));
            all = all && lines != nullptr && lines->size() == 1 && (*lines)[0] == "say " + std::to_string(i);
        }
        CHECK(all && read.function("t:hello") == read.function("t:hello"));
        CHECK(read.function("t:a/long/way/down/number_300") == nullptr && read.function("t:a/long/way") == nullptr && read.function("a:a") == nullptr);
    }
    fs::remove_all(packs);
    {  // The pack browser: what is asked, and what is taken from an answer.
        using namespace packstore;
        CHECK(searchPath(Kind::Data, "a b&c", Order::Best, 20) ==
              "/v2/search?limit=20&offset=20&index=relevance&facets=%5B%5B%22project_type%3Adatapack%22%5D%2C%5B%22versions%3A26.4.1%22%2C%22versions%3A26.4%22%5D%5D&query=a%20b%26c");
        CHECK(filesPath(Kind::Data, "../../x", "26.4.1").empty() && !filesPath(Kind::Resource, "123", "26.4.1").empty());
        CHECK(safeFileName("../..\\a:b?.zip") == "a_b_.zip" && safeFileName("") == "pack.zip" && safeFileName("T v3.0.0+26.4.zip") == "T v3.0.0+26.4.zip" && safeFileName("..zip") == "pack.zip");
        CHECK(ownServer("https://cdn.modrinth.com/data/a.zip") && !ownServer("http://cdn.modrinth.com/a.zip") && !ownServer("https://cdn.modrinth.com.evil.example/a.zip"));
        const Page page = readPage(R"({"hits":[{"project_id":"ab","title":"T","author":"me","description":"line\none","downloads":12,"color":255,"versions":["1"]},{"title":"no id"},7],"total_hits":31})");
        CHECK(page.error.empty() && page.total == 31 && page.items.size() == 1 && page.items[0].about == "line one" && page.items[0].downloads == 12 && page.items[0].color == 255);
        CHECK(!readPage("<html>").error.empty() && !readPage("[]").error.empty());
        const std::string sha(40, 'A');
        const auto modrinth = [&](const std::string& url, const std::string& name) {
            return readFile(R"([{"version_number":"3","files":[{"primary":false},{"primary":true,"filename":")" + name + R"(","url":")" + url + R"(","size":9,"hashes":{"sha1":")" + sha + R"("}}]}])");
        };
        const File good = modrinth("https://cdn.modrinth.com/a.zip", "a.zip");
        CHECK(good.error.empty() && good.size == 9 && good.version == "3" && good.sha1 == std::string(40, 'a'));
        CHECK(!modrinth("https://other.example/a.zip", "a.zip").error.empty() && !modrinth("https://cdn.modrinth.com/a.jar", "a.jar").error.empty() && !readFile("[]").error.empty());
    }
    {  // An array's numbers take the room the widest needs, and say the same whatever that is.
        NbtNumbers n;
        std::vector<std::int64_t> same;
        for (const std::int64_t v : {std::int64_t{0}, std::int64_t{-128}, std::int64_t{127}, std::int64_t{128}, std::int64_t{-32769}, std::int64_t{5}, std::int64_t{1} << 40, std::int64_t{-1}}) {
            n.push_back(v), same.push_back(v);
            CHECK(n.list() == same && n.size() == same.size() && n[0] == 0);
        }
        n.set(1, 70000), same[1] = 70000;
        CHECK(n == NbtNumbers(same) && !(n == NbtNumbers{0, 1}));
        n.truncate(2);
        CHECK(n == NbtNumbers({0, 70000}));
    }

    {  // What is asked of every entity: the quick questions first, each without its "!"; and what keeps what was read: what is asked for every tick stays.
        const auto sel = CommandRunner::readySelector("@e[type=!pig,nbt={a:[1,2]},scores={x=1..},tag=!done,dx=3,tag=mine,limit=2]");
        std::string tests;
        for (const auto& t : sel->tests) tests += std::string(t.key) + (t.negate ? "!" : "=") + t.value + ";";
        CHECK(sel->kind == 'e' && sel->box && sel->error.empty() && sel->options.size() == 7 && tests == "tag!done;tag=mine;scores={x=1..};nbt={a:[1,2]};");
        CommandCache::Kept<std::shared_ptr<const int>> kept;
        int made = 0;
        const auto get = [&](const std::string& key) { return CommandCache::of(kept, key, [&] { return std::make_shared<const int>(++made); }); };
        const auto first = get("one");
        CHECK(*get("one") == 1 && made == 1);
        for (std::size_t i = 0; i < CommandCache::kMost * 5; ++i) {
            (void)get(std::to_string(i));
            if (i % 100 == 0) CHECK(*get("one") == 1);
        }
        CHECK(kept.now.size() + kept.before.size() <= CommandCache::kMost * 2 && *first == 1 && made == 1 + static_cast<int>(CommandCache::kMost) * 5);
        (void)get("0");
        CHECK(made == 2 + static_cast<int>(CommandCache::kMost) * 5);
    }

    std::string missing;
    const NbtTag arguments = NbtTag::compound().put("who", NbtTag::ofString("Ty")).put("n", NbtTag::ofInteger(NbtTag::Type::Int, 4));
    CHECK(fillMacro("$say $(who) $(n)", arguments, missing) == std::optional<std::string>("say Ty 4"));
    CHECK(!fillMacro("$say $(what)", arguments, missing) && missing == "what");
    CHECK(DialogScreen::fillTemplate("say $(a) and $(b", {{"a", "x"}}) == "say x and $(b");

    AttributeChange change;
    change.base = 10.0;
    change.modifiers["a"] = {2.0, 0};
    change.modifiers["b"] = {0.5, 1};
    change.modifiers["c"] = {1.0, 2};
    CHECK(std::abs(change.apply(4.0, 4.0) - (12.0 + 5.0 * 0.0 + 12.0 * 0.5) * 2.0) < 1e-9);  // (base + added, half of that again, doubled)

    RandomSequences sequences;
    sequences.setWorldSeed(1234);
    const int first = sequences.get("t:a").nextIntBetweenInclusive(0, 1000000);
    CHECK(sequences.get("t:a").nextIntBetweenInclusive(0, 1000000) != first);
    sequences.reset("t:a", sequences.usual());
    CHECK(sequences.get("t:a").nextIntBetweenInclusive(0, 1000000) == first);
    const RandomSequences::Start alone{5, false, false};
    sequences.reset("t:a", alone);
    sequences.reset("t:b", alone);
    CHECK(sequences.get("t:a").nextIntBetweenInclusive(0, 1000000) == sequences.get("t:b").nextIntBetweenInclusive(0, 1000000));  // (without its name, each is the same)

    CommandState state;
    CHECK(state.toNbt().fields.empty());  // (a world without them saves nothing more)
    state.scheduled.push_back({"t:hello", 900});
    state.stopwatches["t:watch"] = 1.5;
    state.forced[1].insert({-3, 4});
    state.attributes[0]["movement_speed"] = change;
    state.packsOff.insert("file/b");
    CommandState back;
    back.fromNbt(state.toNbt());
    CHECK(back.scheduled.size() == 1 && back.scheduled[0].at == 900 && std::abs(back.stopwatches["t:watch"] - 1.5) < 1e-9 && back.forced[1].count({-3, 4}) == 1);
    CHECK(back.packsOff.count("file/b") == 1 && back.attributes[0]["movement_speed"].modifiers.size() == 3 && back.attributes[0]["movement_speed"].base == 10.0);

    Scoreboard board;
    board.objectives.push_back({"a", "dummy", "A"});
    board.displays["sidebar.team.red"] = "a";
    board.sidebar = "b";
    Team red;
    red.name = "r", red.color = "red", red.members = {"Ty"};
    board.teams.push_back(red);
    CHECK(board.sidebarFor("Ty") == "a" && board.sidebarFor("Other") == "b");
    Scoreboard again;
    again.fromNbt(board.toNbt());
    CHECK(again.displays["sidebar.team.red"] == "a" && again.sidebar == "b");

    WorldEdits edits;
    CHECK(edits.biome(5, 16, -1) == -1);
    edits.setBiome(5, 16, -1, 7);
    WorldEdits loaded;
    CHECK(loaded.fromNbt(edits.toNbt(blocks), blocks) && loaded.biome(5, 16, -1) == 7 && loaded.biome(5, 17, -1) == -1 && loaded.biome(5, 16, 3) == -1);
    // The same biomes after an update of the game: 26.3 saved bare numbers and had no Ice Caves; since then a save has the names.
    edits.setBiome(6, 16, -1, 1);
    WorldEdits updated, later;
    updated.nameBiomes({"a", "b", "c", "d", "ice_caves", "e", "f", "g", "h"});
    CHECK(updated.fromNbt(edits.toNbt(blocks), blocks) && updated.biome(5, 16, -1) == 8 && updated.biome(6, 16, -1) == 1);
    later.nameBiomes({"0", "a", "c", "d", "h"});
    CHECK(later.fromNbt(updated.toNbt(blocks), blocks) && later.biome(5, 16, -1) == 4 && later.biome(6, 16, -1) == -1);  // ("b" is no more)

    // The words of the tree: a server's own commands are not in singleplayer, and what the world made is there to pick.
    CommandContext alone1 = cheats;
    alone1.singleplayer = true;
    alone1.live = [](const std::string& kind) { return kind == "objective" ? std::vector<std::string>{"kills"} : std::vector<std::string>{}; };
    const auto has = [&](const char* text, const char* what) {
        const auto list = suggestCommands(tree, alone1, text).list;
        return std::find(list.begin(), list.end(), what) != list.end();
    };
    CHECK(!has("", "ban") && !has("", "whitelist") && has("", "save-all") && has("", "tick") && has("", "function"));
    CHECK(has("scoreboard objectives remove ", "kills") && has("scoreboard objectives setdisplay ", "sidebar.team.red") && has("place template minecraft:x ~ ~ ~ ", "clockwise_90"));
    CHECK(has("item replace entity @s ", "armor.head") && has("setblock ~ ", "~") && !has("setblock ~ ", "~ ~ ~") && has("setblock ", "~ ~ ~"));
    CHECK(parseCommand(tree, alone1, "compute default integer {type:\"minecraft:constant\",value:3}").complete);  // (a provider written out)
}

// Blocks that fall, burn and explode, with the game's own tables: which blocks do what, and a small world in which they do it.
void test_block_physics_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto behaviours = BlockBehaviours::loadFromGameData(dataDir, blocks, error);
    CHECK(behaviours != nullptr);
    if (!behaviours) {
        std::printf("  block behaviours failed: %s\n", error.c_str());
        return;
    }
    const auto index = [&](const char* name) { return blocks.findBlock(name).value_or(-1); };
    CHECK(behaviours->isFallable(index("sand")) && behaviours->isFallable(index("gravel")) && behaviours->isFallable(index("anvil")) &&
          behaviours->isFallable(index("white_concrete_powder")) && !behaviours->isFallable(index("stone")));
    CHECK(behaviours->isAnvil(index("chipped_anvil")) && behaviours->isTnt(index("tnt")) && behaviours->isFire(index("soul_fire")) && behaviours->isSpreadingFire(index("fire")));
    CHECK(!behaviours->isSpreadingFire(index("soul_fire")) && behaviours->concreteOf(index("white_concrete_powder")) == index("white_concrete"));
    CHECK(behaviours->igniteOdds(index("oak_planks")) == 5 && behaviours->burnOdds(index("oak_planks")) == 20);
    CHECK(behaviours->igniteOdds(index("tnt")) == 15 && behaviours->burnOdds(index("tnt")) == 100 && behaviours->burnOdds(index("oak_leaves")) == 60);
    CHECK(behaviours->igniteOdds(index("stone")) == 0);

    // A small world: one chunk, a stone floor at y = 60.
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    ItemEntities items;
    BlockPhysics* self = nullptr;
    BlockPhysics::Host host;
    int sounds = 0, seen = 0;
    host.setBlock = [&](int x, int y, int z, Block b) {  // (what GameSession::setBlock does: the block, then its neighbours are told)
        if (!level.setBlock(x, y, z, b)) return false;
        self->blockPlaced(x, y, z);
        static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        const BlockPhysics::Reader at = [&](int bx, int by, int bz) { return level.block(bx, by, bz); };
        for (const auto& d : kDir) {
            const Block n = level.block(x + d[0], y + d[1], z + d[2]);
            const Block now = self->afterNeighborChange(n, x + d[0], y + d[1], z + d[2], at);
            if (now != n) level.setBlock(x + d[0], y + d[1], z + d[2], now);
        }
        return true;
    };
    host.sound = [&](const std::string&, float, float, double, double, double) { ++sounds; };
    std::vector<std::string> hatched;  // (the sniffers that come out of sniffer eggs)
    host.spawnMob = [&](const std::string& id, double x, double y, double z, bool baby) {
        if (id == "sniffer" && baby && x == 12.5 && y == 61.0 && z == 3.5) hatched.push_back(id);
    };
    std::vector<std::array<int, 3>> infestedOut;  // (the cells whose silverfish comes out)
    host.infestedBreak = [&](int x, int y, int z) { infestedOut.push_back({x, y, z}); };
    host.player = [] { return PhysicsPlayer{Aabb{8, 70, 8, 8.6, 71.8, 8.6}, 71.6, false}; };  // (near the fires: the game rule fire_spread_radius_around_player is 128)
    host.exploded = [&](double, double, double, float power, bool) { seen += power == 4.0f ? 1 : 0; };
    float crushed = 0.0f;
    host.crush = [&](const Aabb&, float amount, const char*) { crushed = amount; };
    host.destroyBlock = [&](int x, int y, int z) { host.setBlock(x, y, z, Block::Air); };
    int blockLight = 0;
    host.light = [&](int, int, int, int& sky, int& lit) { sky = 15, lit = blockLight; };
    BlockPhysics physics(level, behaviours, items, host, 1234);
    self = &physics;

    // Sand over a hole falls and lands on the floor; the block above it follows; gravel on the floor stays.
    const Block sand = blocks.find("sand").value(), gravel = blocks.find("gravel").value();
    host.setBlock(4, 70, 4, sand);
    host.setBlock(4, 71, 4, gravel);
    host.setBlock(8, 61, 8, gravel);
    for (int i = 0; i < 120; ++i) physics.tick();
    CHECK(level.block(4, 61, 4) == sand && level.block(4, 62, 4) == gravel);  // the lower one lands first, the one above follows it down
    CHECK(level.block(4, 70, 4) == air && level.block(4, 71, 4) == air && level.block(8, 61, 8) == gravel);
    CHECK(physics.fallingBlocks().empty());
    // Primed TNT in a cell keeps frosted ice out of it (Level.isUnobstructed); the cell beside it, touching only, is free.
    physics.spawnTnt(20.5, 61.0, 20.5);
    CHECK(physics.occupied(Aabb{20, 61, 20, 21, 62, 21}) && !physics.occupied(Aabb{21, 61, 20, 22, 62, 21}));
    physics.killTnt([](const PrimedTnt&) { return true; });

    // A big dripleaf stepped on tilts: unstable, then partial 10 ticks on, full 100 later, and none 100 after that. A tilting leaf is not restarted.
    host.setBlock(12, 61, 12, blocks.find("big_dripleaf").value());
    physics.bigDripleafStepOn(12, 61, 12);
    physics.bigDripleafStepOn(12, 61, 12);
    const auto tiltAt = [&] { return std::string(blocks.get(level.block(12, 61, 12), "tilt")); };
    CHECK(tiltAt() == "unstable");
    for (int i = 0; i < 10; ++i) physics.tick();
    CHECK(tiltAt() == "partial");
    for (int i = 0; i < 100; ++i) physics.tick();
    CHECK(tiltAt() == "full");
    for (int i = 0; i < 100; ++i) physics.tick();
    CHECK(tiltAt() == "none");

    // Soul sand under still water makes a bubble column all the way up, magma one that drags, and without either it is water again.
    {
        const Block still = blocks.find("water").value();
        for (int y = 61; y < 66; ++y) level.setBlock(1, y, 1, still);
        host.setBlock(1, 60, 1, blocks.find("soul_sand").value());
        for (int i = 0; i < 25; ++i) physics.tick();
        CHECK(blocks.get(level.block(1, 61, 1), "drag") == "false" && blocks.get(level.block(1, 65, 1), "drag") == "false" && level.block(1, 66, 1) == air);
        host.setBlock(1, 60, 1, blocks.find("magma_block").value());
        for (int i = 0; i < 25; ++i) physics.tick();
        CHECK(blocks.get(level.block(1, 61, 1), "drag") == "true" && blocks.get(level.block(1, 65, 1), "drag") == "true");
        host.setBlock(1, 60, 1, stone);
        for (int i = 0; i < 25; ++i) physics.tick();
        CHECK(level.block(1, 61, 1) == still && level.block(1, 65, 1) == still);
        for (int y = 61; y < 66; ++y) level.setBlock(1, y, 1, air);
    }

    // Mycelium spreads to dirt in the light and is dirt under a block; nylium under a block is netherrack.
    {
        const Block mycelium = blocks.find("mycelium").value(), dirt = blocks.find("dirt").value();
        level.setBlock(2, 90, 14, mycelium);
        level.setBlock(3, 90, 14, dirt);
        for (int i = 0; i < 4000 && level.block(3, 90, 14) == dirt; ++i) physics.growthRandomTick(2, 90, 14, mycelium);
        CHECK(level.block(3, 90, 14) == mycelium);
        level.setBlock(2, 91, 14, stone);
        physics.growthRandomTick(2, 90, 14, mycelium);
        CHECK(level.block(2, 90, 14) == dirt);
        for (const char* name : {"crimson_nylium", "warped_nylium"}) {
            const Block nylium = blocks.find(name).value();
            level.setBlock(2, 90, 14, nylium);
            level.setBlock(2, 91, 14, air);
            physics.growthRandomTick(2, 90, 14, nylium);
            CHECK(level.block(2, 90, 14) == nylium);
            level.setBlock(2, 91, 14, stone);
            physics.growthRandomTick(2, 90, 14, nylium);
            CHECK(level.block(2, 90, 14) == blocks.find("netherrack").value());
        }
        for (int x = 2; x < 4; ++x) level.setBlock(x, 90, 14, air), level.setBlock(x, 91, 14, air);
    }

    // Torchflower and pitcher crops ripen by their random ticks (they do have them), and a chorus flower grows into a plant and is done.
    {
        const Block farmland = blocks.with(blocks.find("farmland").value(), "moisture", "7");
        const auto crop = [&](const char* name) {
            const Block b = blocks.find(name).value();
            CHECK(blocks.state(b).has(kStateRandomTicks));
            return b;
        };
        level.setBlock(3, 60, 1, farmland);
        level.setBlock(5, 60, 1, farmland);
        level.setBlock(3, 61, 1, crop("torchflower_crop"));
        level.setBlock(5, 61, 1, crop("pitcher_crop"));
        const auto grow = [&](int x, int y, int z) {
            if (const Block b = level.block(x, y, z); blocks.state(b).has(kStateRandomTicks)) physics.growthRandomTick(x, y, z, b);
        };
        for (int i = 0; i < 2000; ++i) grow(3, 61, 1), grow(5, 61, 1);
        CHECK(level.block(3, 61, 1) == blocks.find("torchflower").value());
        CHECK(blocks.get(level.block(5, 61, 1), "age") == "4" && blocks.get(level.block(5, 62, 1), "age") == "4" && blocks.get(level.block(5, 62, 1), "half") == "upper");
        CHECK(!physics.growPitcher(5, 61, 1));  // (ripe)
        level.setBlock(8, 60, 8, blocks.find("end_stone").value());
        level.setBlock(8, 61, 8, crop("chorus_flower"));
        for (int i = 0; i < 400; ++i) {
            for (int x = 0; x < 16; ++x) {
                for (int z = 0; z < 16; ++z) {
                    for (int y = 61; y < 90; ++y) {
                        if (const Block b = level.block(x, y, z); blocks.type(b).name == "chorus_flower") physics.growthRandomTick(x, y, z, b);
                    }
                }
            }
        }
        int stems = 0, dead = 0, live = 0;
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                for (int y = 61; y < 90; ++y) {
                    const Block b = level.block(x, y, z);
                    stems += blocks.type(b).name == "chorus_plant";
                    if (blocks.type(b).name == "chorus_flower") ++(blocks.get(b, "age") == "5" ? dead : live);
                    if (y > 60 && (blocks.type(b).name == "chorus_plant" || blocks.type(b).name == "chorus_flower")) level.setBlock(x, y, z, air);
                }
            }
        }
        CHECK(blocks.type(level.block(8, 61, 8)).name == "air" && stems >= 1 && dead >= 1 && live == 0);
        for (const auto& p : {std::array<int, 2>{3, 61}, {5, 61}, {5, 62}}) level.setBlock(p[0], p[1], 1, air);
        level.setBlock(3, 60, 1, stone), level.setBlock(5, 60, 1, stone), level.setBlock(8, 60, 8, stone);
    }

    // A sculk catalyst's charge: it turns the stone it moves over into sculk, one point a block, and dies away.
    {
        struct World {
            Level& level;
            const BlockRegistry& blocks;
            int sounds = 0;
            Block get(int x, int y, int z) const { return level.block(x, y, z); }
            void set(int x, int y, int z, Block b) { level.setBlock(x, y, z, b); }
            bool fullFace(Block b, int) const { return blocks.state(b).has(kStateFullCollision); }
            bool replaceable(Block b) const { return blocks.type(b).name == "stone"; }
            bool spreadsInto(Block b) const { return replaceable(b); }
            bool inhibits(Block b) const { return blocks.type(b).name == "sculk_sensor" || blocks.type(b).name == "sculk_shrieker"; }
            bool fire(Block) const { return false; }
            void spread(const std::array<int, 3>&) { ++sounds; }
        } world{level, blocks};
        struct Random {
            std::mt19937 rng{7};
            int nextInt(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }
        } random;
        SculkRules rules;
        rules.sculkBlock = static_cast<int>(*blocks.findBlock("sculk")), rules.veinBlock = static_cast<int>(*blocks.findBlock("sculk_vein")), rules.catalystBlock = static_cast<int>(*blocks.findBlock("sculk_catalyst"));
        rules.waterBlock = static_cast<int>(*blocks.findBlock("water"));
        rules.sculk = blocks.find("sculk").value(), rules.vein = blocks.find("sculk_vein").value(), rules.sensor = blocks.find("sculk_sensor").value(), rules.shrieker = blocks.find("sculk_shrieker").value();
        SculkCursor c;
        c.pos = {8, 61, 8}, c.charge = 20;
        for (int i = 0; i < 4000 && c.charge > 0; ++i) updateSculkCursor(c, world, random, blocks, rules, {8, 61, 9}, true);
        int sculk = 0;
        for (int x = 0; x < 16; ++x) {
            for (int z = 0; z < 16; ++z) {
                const Block b = level.block(x, 60, z);
                sculk += b == rules.sculk;
                CHECK(b == rules.sculk || blocks.type(b).name == "stone" || blocks.type(b).name == "soul_sand");
                level.setBlock(x, 60, z, stone);
                for (int y = 59; y < 64; ++y) {
                    if (y != 60) level.setBlock(x, y, z, air);
                }
            }
        }
        CHECK(c.charge <= 0 && sculk >= 2 && sculk <= 20 && world.sounds >= sculk);
    }

    // Concrete powder that lands in water sets.
    const Block water = blocks.find("water").value(), powder = blocks.find("white_concrete_powder").value();
    host.setBlock(10, 61, 10, water);
    host.setBlock(10, 66, 10, powder);
    for (int i = 0; i < 80; ++i) physics.tick();
    CHECK(level.block(10, 61, 10) == blocks.find("white_concrete").value() || level.block(10, 62, 10) == blocks.find("white_concrete").value());

    // TNT: a block of dirt round the middle is gone (stone would swallow the rays), and the TNT beside it is set off.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 61; y <= 70; ++y) level.setBlock(x, y, z, air);
        }
    }
    const Block dirt = blocks.find("dirt").value();
    for (int x = 5; x <= 11; ++x) {
        for (int z = 5; z <= 11; ++z) {
            for (int y = 61; y <= 66; ++y) level.setBlock(x, y, z, dirt);
        }
    }
    const Block tnt = blocks.find("tnt").value();
    level.setBlock(13, 61, 8, tnt);
    physics.explode(8.5, 63.5, 8.5, 4.0f);
    CHECK(level.block(8, 63, 8) == air && level.block(8, 64, 8) == air);   // the middle
    CHECK(level.block(8, 60, 8) == stone);  // the floor under it holds (stone: resistance 6, the rays run out)
    int dirtLeft = 0;
    for (int x = 5; x <= 11; ++x) {
        for (int z = 5; z <= 11; ++z) {
            for (int y = 61; y <= 66; ++y) dirtLeft += level.block(x, y, z) == dirt ? 1 : 0;
        }
    }
    CHECK(dirtLeft > 0 && dirtLeft < 7 * 7 * 6 - 60);  // a crater, not the whole lot
    CHECK(sounds > 0 && seen == 1);  // heard, and reported to be drawn
    // The TNT block was reached by the blast only if the rays got that far; a second explosion right beside it surely does.
    physics.explode(12.5, 61.5, 8.5, 4.0f);
    CHECK(level.block(13, 61, 8) == air && physics.primedTnt().size() == 1 && physics.primedTnt()[0].fuse >= 10 && physics.primedTnt()[0].fuse < 30);
    for (int i = 0; i < 40; ++i) physics.tick();
    CHECK(physics.primedTnt().empty());  // it went off

    // A blast destroys what lies there, not what those it kills drop: the player's things were gone with the creeper that killed them.
    {
        ItemEntities lying;
        const ItemStack thing(itemRegistry().find("stick").value(), 1);
        lying.spawn(thing, 8.5, 80.0, 8.5, 0.0, 0.0, 0.0, 10, 0.0f);
        BlockPhysics::Host creeper = host;
        creeper.player = [] { return PhysicsPlayer{Aabb{8.2, 80.0, 8.2, 8.8, 81.8, 8.8}, 81.6, true}; };
        creeper.hurtPlayer = [&](float) { lying.spawn(thing, 8.5, 81.3, 8.5, 0.0, 0.2, 0.0, 40, 0.0f); };
        BlockPhysics blast(level, behaviours, lying, creeper, 99);
        blast.explode(8.5, 80.1, 8.0, 3.0f, false);
        CHECK(lying.items().size() == 2 && lying.items()[0].stack.isEmpty() && !lying.items()[1].stack.isEmpty());
    }

    // A blue wither skull's blast (power 1, resistances capped at 0.8): obsidian beside it goes, bedrock stays; a plain power-1 blast leaves both.
    const Block obsidian = blocks.find("obsidian").value(), bedrock = blocks.find("bedrock").value();
    level.setBlock(4, 70, 4, obsidian);
    level.setBlock(4, 70, 6, bedrock);
    physics.explode(4.5, 70.5, 5.0, 1.0f);
    CHECK(level.block(4, 70, 4) == obsidian && level.block(4, 70, 6) == bedrock);
    physics.explode(4.5, 70.5, 5.0, 1.0f, true, false, 0.8f);
    CHECK(level.block(4, 70, 4) == air && level.block(4, 70, 6) == bedrock);
    // A blast that breaks infested stone calls for its silverfish there; plain stone breaking calls for none.
    level.setBlock(14, 64, 14, blocks.find("infested_stone").value());
    physics.explode(14.5, 64.5, 14.5, 4.0f);
    CHECK(level.block(14, 64, 14) == air && infestedOut.size() == 1 && infestedOut[0][0] == 14 && infestedOut[0][1] == 64 && infestedOut[0][2] == 14);
    level.setBlock(1, 64, 1, stone);
    physics.explode(1.5, 64.5, 1.5, 4.0f);
    CHECK(infestedOut.size() == 1);

    // Fire: a flame next to a plank burns on for a while and, with leaves round it, they go (statistically); it cannot stand on nothing.
    const Block planks = blocks.find("oak_planks").value();
    level.setBlock(2, 61, 2, planks);
    level.setBlock(2, 62, 2, planks);
    CHECK(physics.canPlaceFireAt(3, 61, 2) && physics.canPlaceFireAt(2, 63, 2) && !physics.canPlaceFireAt(2, 62, 2) && !physics.canPlaceFireAt(14, 80, 14));
    // On a floor the flames stand on it; hanging off the side of a plank in the air they show on that side.
    CHECK(blocks.get(physics.fireStateAt(3, 61, 2), "west") == "false");
    level.setBlock(2, 70, 2, planks);
    const Block sideFire = physics.fireStateAt(3, 70, 2);
    CHECK(physics.canPlaceFireAt(3, 70, 2) && blocks.type(sideFire).name == "fire" && blocks.get(sideFire, "west") == "true" && blocks.get(sideFire, "up") == "false");
    level.setBlock(2, 70, 2, air);
    for (int attempt = 0; attempt < 12; ++attempt) {  // (a fire lives about a minute and burns what is next to it by chance: light it again until the wood goes)
        if (blocks.isAir(level.block(3, 61, 2))) host.setBlock(3, 61, 2, physics.fireStateAt(3, 61, 2));
        for (int i = 0; i < 400; ++i) physics.tick();
    }
    int planksLeft = (level.block(2, 61, 2) == planks ? 1 : 0) + (level.block(2, 62, 2) == planks ? 1 : 0);
    CHECK(planksLeft < 2);  // wood next to a fire for minutes does not survive

    // A fire with nothing to stand on or burn goes out when its floor goes.
    level.setBlock(12, 61, 12, stone);
    host.setBlock(12, 62, 12, physics.fireStateAt(12, 62, 12));
    CHECK(blocks.type(level.block(12, 62, 12)).name == "fire");
    host.setBlock(12, 61, 12, air);
    const BlockPhysics::Reader at = [&](int x, int y, int z) { return level.block(x, y, z); };
    CHECK(physics.afterNeighborChange(level.block(12, 62, 12), 12, 62, 12, at) == air);

    // Pointed dripstone under a dripstone block with water over it drips into the cauldron below its tip, and grows (down, or a stalagmite up).
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            level.setBlock(x, 60, z, stone);  // (the blasts above may have made holes in the floor)
            for (int y = 61; y <= 75; ++y) level.setBlock(x, y, z, air);
        }
    }
    level.setBlock(5, 72, 5, blocks.find("dripstone_block").value());
    level.setBlock(5, 73, 5, water);
    level.setBlock(5, 71, 5, blocks.with(blocks.with(blocks.find("pointed_dripstone").value(), "vertical_direction", "down"), "thickness", "tip"));
    level.setBlock(5, 61, 5, blocks.find("cauldron").value());
    physics.setRandomTickSpeed(4096);
    int pieces = 1;
    for (int i = 0; i < 400 && (blocks.type(level.block(5, 61, 5)).name == "cauldron" || pieces < 2); ++i) {
        physics.tick();
        pieces = 0;
        for (int y = 62; y <= 71; ++y) pieces += blocks.type(level.block(5, y, 5)).name == "pointed_dripstone" ? 1 : 0;
    }
    CHECK(blocks.type(level.block(5, 61, 5)).name == "water_cauldron");
    CHECK(pieces >= 2);
    CHECK(blocks.get(level.block(5, 71, 5), "thickness") != "tip" || blocks.type(level.block(5, 70, 5)).name != "pointed_dripstone");  // (a piece behind a new tip is reshaped)

    // An icicle under packed ice grows down to five pieces; in light the ones not on the rock fall; without the rock all of it falls, breaks and hurts.
    const auto isIcicle = [&](int y) { return blocks.type(level.block(9, y, 9)).name == "icicle"; };
    level.setBlock(9, 72, 9, blocks.find("packed_ice").value());
    level.setBlock(9, 71, 9, blocks.with(blocks.with(blocks.find("icicle").value(), "vertical_direction", "down"), "thickness", "tip"));
    for (int i = 0; i < 600 && !isIcicle(67); ++i) physics.tick();
    for (int i = 0; i < 100; ++i) physics.tick();
    CHECK(isIcicle(71) && isIcicle(70) && isIcicle(69) && isIcicle(67) && !isIcicle(66) && blocks.type(level.block(9, 61, 9)).name != "icicle");
    CHECK(blocks.get(level.block(9, 67, 9), "thickness") == "tip" && blocks.get(level.block(9, 68, 9), "thickness") == "frustum");
    physics.setRandomTickSpeed(0);
    items.clear();
    host.setBlock(9, 72, 9, air);
    for (int i = 0; i < 60; ++i) physics.tick();
    CHECK(!isIcicle(71) && !isIcicle(67) && !isIcicle(61) && physics.fallingBlocks().empty() && items.items().size() == 5);
    CHECK(crushed == 25.0f);  // (five pieces: 5 a block, for the six it fell less the first)
    level.setBlock(9, 72, 9, blocks.find("packed_ice").value());
    for (int y = 70; y <= 71; ++y) level.setBlock(9, y, 9, blocks.with(blocks.with(blocks.find("icicle").value(), "vertical_direction", "down"), "thickness", y == 70 ? "tip" : "frustum"));
    blockLight = 5;
    physics.setRandomTickSpeed(4096);
    for (int i = 0; i < 40; ++i) physics.tick();
    CHECK(isIcicle(71) && !isIcicle(70));

    // Brittle ice cracks a stage every 24 ticks it is stood on, breaks at the fourth and cracks what is beside it.
    blockLight = 0;
    physics.setRandomTickSpeed(0);
    const Block brittle = blocks.find("brittle_ice").value();
    level.setBlock(2, 65, 12, brittle);
    level.setBlock(3, 65, 12, brittle);
    int stood = 0;
    while (stood < 200 && level.block(2, 65, 12) != air) {
        physics.stepOnIce(2, 65, 12);
        physics.tick();
        ++stood;
    }
    CHECK(stood == 73 && blocks.get(level.block(3, 65, 12), "age") == "1");
    physics.setRandomTickSpeed(4096);

    // A sniffer egg: its random ticks crack it (hatch 0 to 2), and the one after the last hatches a baby sniffer where it was.
    const Block snifferEgg = blocks.with(blocks.find("sniffer_egg").value(), "hatch", "0");
    level.setBlock(12, 61, 3, snifferEgg);
    for (int i = 0; i < 400 && level.block(12, 61, 3) != air; ++i) physics.tick();
    CHECK(hatched.size() == 1 && level.block(12, 61, 3) == air);
    // Glowing redstone ore goes dark on a random tick, the dark one stays as it is.
    const Block ore = blocks.with(blocks.find("redstone_ore").value(), "lit", "false");
    level.setBlock(12, 61, 3, blocks.with(ore, "lit", "true"));
    for (int i = 0; i < 100 && level.block(12, 61, 3) != ore; ++i) physics.tick();
    CHECK(level.block(12, 61, 3) == ore);
    physics.setRandomTickSpeed(3);
}

// How long blocks take to dig and what they drop, from the game's tags and loot tables.
// A table's random_sequence (a zombie's death loot): the same world seed gives the same drops, and only that table's stream moves on.
void test_entity_loot_sequences(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    const BlockLoot loot(dataDir, blocks);
    BlockLoot::EntityKill kill;
    kill.byPlayer = true;
    const auto drops = [&](RandomSequences& seqs) {
        std::mt19937 rng(7);
        std::string out;
        for (int i = 0; i < 20; ++i) {
            for (const ItemStack& s : loot.entityDrops("entities/zombie", kill, rng, &seqs)) out += s.type().name + "x" + std::to_string(s.count) + ";";
        }
        return out;
    };
    RandomSequences a, b, fresh;
    a.setWorldSeed(1234);
    b.setWorldSeed(1234);
    fresh.setWorldSeed(1234);
    const std::string first = drops(a);
    CHECK(!first.empty() && first == drops(b));
    CHECK(a.get("minecraft:entities/creeper").nextInt() == fresh.get("minecraft:entities/creeper").nextInt());
    CHECK(a.get("minecraft:entities/zombie").nextInt() != fresh.get("minecraft:entities/zombie").nextInt());
}

void test_mining_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks, const ItemRegistry& items) {
    const BlockTags tags(dataDir / "data" / "minecraft" / "tags" / "block", blocks);
    const MiningRules mining(blocks, tags);
    const BlockLoot loot(dataDir, blocks);
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto stack = [&](const char* name) {
        const auto item = items.find(name);
        CHECK(item.has_value());
        return item ? ItemStack(*item, 1) : ItemStack();
    };
    const ItemStack hand, wooden = stack("wooden_pickaxe"), iron = stack("iron_pickaxe"), diamond = stack("diamond_pickaxe"), shears = stack("shears");
    const auto near = [](float a, float c) { return std::fabs(a - c) < 1.0e-5f * std::max(1.0f, std::fabs(c)); };
    // Tags follow other tags: #ns:logs holds oak logs through #ns:oak_logs.
    CHECK(tags.contains("#minecraft:logs", static_cast<std::size_t>(*blocks.findBlock("oak_log"))));
    CHECK(tags.contains("minecraft:mineable/pickaxe", static_cast<std::size_t>(*blocks.findBlock("stone"))));
    CHECK(!tags.contains("#minecraft:mineable/pickaxe", static_cast<std::size_t>(*blocks.findBlock("dirt"))));
    // Dirt (hardness 0.5) by hand: no tool is needed, and a shovel is faster. Stone (1.5): the pickaxe is the right tool, by hand it is 100 not 30.
    const Block dirt = b("dirt"), stone = b("stone");
    CHECK(mining.correctForDrops(hand, dirt) && near(mining.progressPerTick(hand, dirt, true, false), 1.0f / 0.5f / 30.0f));
    CHECK(!mining.correctForDrops(hand, stone) && near(mining.progressPerTick(hand, stone, true, false), 1.0f / 1.5f / 100.0f));
    CHECK(mining.correctForDrops(wooden, stone) && near(mining.progressPerTick(wooden, stone, true, false), 2.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(iron, stone, true, false), 6.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(wooden, stone, false, false), 2.0f / 1.5f / 30.0f / 5.0f));  // in the air: a fifth
    // Iron ore needs a stone pickaxe; a wooden one digs it at its speed but gets no drops. Obsidian wants diamond. Bedrock never breaks; a flower is instant.
    CHECK(!mining.correctForDrops(wooden, b("iron_ore")) && mining.correctForDrops(stack("stone_pickaxe"), b("iron_ore")));
    CHECK(!mining.correctForDrops(iron, b("obsidian")) && mining.correctForDrops(diamond, b("obsidian")));
    CHECK(mining.progressPerTick(diamond, b("bedrock"), true, false) == 0.0f);
    CHECK(mining.progressPerTick(hand, b("poppy"), true, false) >= 1.0f);
    CHECK(destroyStage(0.0f) == -1 && destroyStage(0.05f) == 0 && destroyStage(0.55f) == 5 && destroyStage(0.99f) == 9);
    // Loot: stone gives cobblestone, grass block gives dirt, a log gives itself, leaves give nothing by hand and themselves with shears.
    std::mt19937 random(7);
    const auto only = [&](const std::vector<ItemStack>& drops, const char* name, int count) {
        return drops.size() == 1 && drops[0].item == *items.find(name) && drops[0].count == count;
    };
    CHECK(only(loot.drops(stone, wooden, random), "cobblestone", 1));
    CHECK(only(loot.drops(b("grass_block[snowy=false]"), hand, random), "dirt", 1));
    CHECK(only(loot.drops(b("oak_log[axis=y]"), hand, random), "oak_log", 1));
    CHECK(only(loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), shears, random), "oak_leaves", 1));
    int leafDrops = 0;
    for (int i = 0; i < 400; ++i) leafDrops += loot.drops(b("oak_leaves[distance=1,persistent=true,waterlogged=false]"), hand, random).empty() ? 0 : 1;
    CHECK(leafDrops > 0 && leafDrops < 100);  // a sapling, sticks or an apple now and then (a few in a hundred)
    // Infested stone drops only with silk touch (the stone itself); without it nothing, and its silverfish comes out instead (breakBlockAt).
    ItemStack silkPick = stack("iron_pickaxe");
    silkPick.components = "{\"minecraft:enchantments\":{\"minecraft:silk_touch\":1}}";
    CHECK(only(loot.drops(b("infested_stone"), silkPick, random), "stone", 1));
    CHECK(loot.drops(b("infested_stone"), iron, random).empty());
    CHECK(loot.drops(b("bedrock"), diamond, random).empty());
    // 26.4.1's blocks: each drops itself with the tool it needs, but brittle ice only with silk touch.
    for (const char* n : {"calcite_pillar", "calcite_stairs", "calcite_wall", "chiseled_packed_ice", "chiseled_soulshale", "ice_crystal", "icicle", "packed_ice_bricks", "polished_calcite_bricks", "snow_bricks", "snow_brick_wall"}) {
        const ItemStack tool = std::string_view(n).starts_with("snow_") ? stack("iron_shovel") : iron;
        CHECK(only(loot.drops(b(n), tool, random), n, 1) && mining.correctForDrops(tool, b(n)));
    }
    CHECK(loot.drops(b("brittle_ice"), iron, random).empty() && only(loot.drops(b("brittle_ice"), silkPick, random), "brittle_ice", 1));
    // A slab: two slabs when it is double.
    CHECK(only(loot.drops(b("oak_slab[type=double,waterlogged=false]"), hand, random), "oak_slab", 2));
    // A sniffer egg breaks into its item at any stage, and the item places the block of its own name.
    CHECK(only(loot.drops(b("sniffer_egg[hatch=1]"), hand, random), "sniffer_egg", 1));
    CHECK(items.blockOf(*items.find("sniffer_egg")) == blocks.findBlock("sniffer_egg"));
    // Tall grass gives its seeds only while its other half stands (location_check), and a blast of radius r keeps a block one time in r.
    {
        BlockLoot placed(dataDir, blocks);
        const Block lower = b("tall_grass[half=lower]"), upper = b("tall_grass[half=upper]");
        bool whole = true;
        placed.blockAt = [&](int, int y, int) { return y == 1 && whole ? upper : lower; };
        const std::array<int, 3> at = {0, 0, 0};
        int with = 0, without = 0, kept = 0;
        for (int i = 0; i < 400; ++i) {
            whole = true;
            with += placed.drops(lower, hand, random, &at).empty() ? 0 : 1;
            whole = false;
            without += placed.drops(lower, hand, random, &at).empty() ? 0 : 1;
            kept += placed.drops(b("dirt"), hand, random, nullptr, 4.0f).empty() ? 0 : 1;
        }
        CHECK(with > 10 && without == 0);
        CHECK(kept > 60 && kept < 150);
    }
    // The attribute adds to a tool's own speed, not to a hand's.
    CHECK(near(mining.progressPerTick(iron, stone, true, false, 6.0f), 12.0f / 1.5f / 30.0f));
    CHECK(near(mining.progressPerTick(hand, dirt, true, false, 6.0f), 1.0f / 0.5f / 30.0f));
    // A chest's table, laid out in its 27 slots: the bonus chest always has an axe and a pickaxe; nothing is lost to the splitting; a table of
    // nested tables (the trial chambers' reward) gives something; an unknown table gives an empty chest.
    for (int i = 0; i < 20; ++i) {
        const std::vector<ItemStack> chest = loot.containerLoot("chests/spawn_bonus_chest", 27, random);
        CHECK(chest.size() == 27);
        int axes = 0, pickaxes = 0, stacks = 0;
        for (const ItemStack& s : chest) {
            if (s.isEmpty()) continue;
            ++stacks;
            CHECK(s.count >= 1 && s.count <= s.maxStackSize());
            const std::string& name = s.type().name;
            axes += name == "wooden_axe" || name == "stone_axe" ? 1 : 0;
            pickaxes += name == "wooden_pickaxe" || name == "stone_pickaxe" ? 1 : 0;
        }
        CHECK(axes == 1 && pickaxes == 1 && stacks >= 9);  // (2 tools, 3 food rolls and 4 wood rolls, before any splitting)
    }
    int rewardStacks = 0;
    for (const ItemStack& s : loot.containerLoot("chests/trial_chambers/reward", 27, random)) rewardStacks += s.isEmpty() ? 0 : 1;
    CHECK(rewardStacks >= 2);
    {  // A pack's items with several components and enchantments of their own, through a nested table (this ended the game: the list was gone while it was walked).
        namespace fs = std::filesystem;
        const fs::path pack = fs::temp_directory_path() / "falcon_loot_pack", tables = pack / "data/minecraft/loot_table/chests";
        fs::create_directories(tables);
        std::ofstream(tables / "outer.json") << R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:loot_table","value":"minecraft:chests/inner"}]}]})";
        std::ofstream(tables / "inner.json") << R"({"pools":[{"rolls":1,"entries":[{"type":"minecraft:item","name":"minecraft:iron_sword","modifier":[)"
                                                R"({"type":"minecraft:set_components","components":{"minecraft:rarity":"epic","minecraft:repair_cost":7,"minecraft:unbreakable":{}}},)"
                                                R"({"type":"minecraft:set_enchantments","enchantments":{"minecraft:sharpness":3,"minecraft:unbreaking":2}}]}]}]})";
        BlockLoot packed(dataDir, blocks);
        packed.pack = pack;
        std::string all;
        for (const ItemStack& s : packed.containerLoot("chests/outer", 27, random)) all += s.components;
        for (const char* const part : {"rarity", "repair_cost", "unbreakable", "sharpness", "unbreaking"}) CHECK(all.find(part) != std::string::npos);
        fs::remove_all(pack);
    }
    const std::vector<ItemStack> none = loot.containerLoot("chests/no_such_table", 27, random);
    CHECK(none.size() == 27 && std::all_of(none.begin(), none.end(), [](const ItemStack& s) { return s.isEmpty(); }));
    // Fishing: one catch a time; treasure (a name tag, a saddle, a nautilus shell ...) only from open water, fish most of the time.
    int fish = 0, treasureShut = 0, catches = 0;
    for (int i = 0; i < 400; ++i) {
        for (const bool open : {false, true}) {
            const std::vector<ItemStack> caught = loot.rollTable("gameplay/fishing", random, open);
            catches += caught.size() == 1 ? 1 : 0;
            for (const ItemStack& s : caught) {
                const std::string& n = s.type().name;
                fish += n == "cod" || n == "salmon" || n == "tropical_fish" || n == "pufferfish";
                treasureShut += !open && (n == "name_tag" || n == "saddle" || n == "nautilus_shell");
            }
        }
    }
    CHECK(catches == 800 && fish > 600 && treasureShut == 0);
    // Luck of the sea III moves the open-water treasure up (5 + 2 x 3 of 100 + ... ) and the junk down; treasure gear comes enchanted.
    {
        std::string enchantError;
        installEnchantments(Enchantments::load(dataDir, enchantError));
        int treasure[2] = {0, 0}, enchanted = 0, gear = 0;
        static const char* const kTreasure[] = {"name_tag", "saddle", "bow", "fishing_rod", "book", "enchanted_book", "nautilus_shell"};
        for (int luck : {0, 3}) {
            for (int i = 0; i < 3000; ++i) {
                for (const ItemStack& st : loot.rollTable("gameplay/fishing", random, true, luck)) {
                    const std::string& n = st.type().name;
                    const bool t = std::any_of(std::begin(kTreasure), std::end(kTreasure), [&](const char* k) { return n == k; }) && (n != "fishing_rod" || isEnchanted(st));
                    treasure[luck == 3] += t;
                    if (luck == 3 && (n == "bow" || n == "enchanted_book")) ++gear, enchanted += isEnchanted(st) || !enchantmentList(st, true).empty();
                }
            }
        }
        CHECK(treasure[1] > treasure[0] + 100 && gear > 0 && enchanted == gear);
        installEnchantments(nullptr);
    }
    CHECK(only(loot.drops(b("oak_slab[type=bottom,waterlogged=false]"), hand, random), "oak_slab", 1));
}

// Redstone: a lever through dust and a repeater to a lamp, a button's pulse, a door, TNT, a pressure plate and an observer.
// Rails take their shapes from the rails round them (a corner, a slope up to a higher one), and a minecart pushed along a straight rail stays on
// its line and slows (0.96 a tick without a rider).
void test_rails_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), rail = blocks.find("rail").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const rails::Reader at = [&](int x, int y, int z) { return level.block(x, y, z); };
    const auto put = [&](int x, int y, int z) {
        level.setBlock(x, y, z, rail);
        rails::placed(at, blocks, x, y, z, [&](int bx, int by, int bz, Block b) { level.setBlock(bx, by, bz, b); });
    };
    put(2, 61, 2);
    put(3, 61, 2);
    CHECK(blocks.get(level.block(2, 61, 2), "shape") == "east_west" && blocks.get(level.block(3, 61, 2), "shape") == "east_west");
    put(3, 61, 3);  // (south of the end one: it turns the corner)
    CHECK(blocks.get(level.block(3, 61, 2), "shape") == "south_west" && blocks.get(level.block(3, 61, 3), "shape") == "north_south");
    level.setBlock(6, 61, 8, stone);
    put(6, 62, 8);
    put(5, 61, 8);  // (beside a rail one up: it slopes up to it)
    CHECK(blocks.get(level.block(5, 61, 8), "shape") == "ascending_east");

    for (int x = 0; x < 16; ++x) {
        level.setBlock(x, 61, 12, rail);
    }
    for (int x = 0; x < 16; ++x) rails::placed(at, blocks, x, 61, 12, [&](int bx, int by, int bz, Block b) { level.setBlock(bx, by, bz, b); });
    Mobs mobs(MobsHost{}, 3);
    Mob* cart = mobs.spawn("minecart", 1.5, 61.0625, 12.5, true);
    CHECK(cart != nullptr);
    if (cart == nullptr) return;
    const int id = cart->id;
    cart->vx = 0.3;
    MobTick in;
    in.level = &level;
    in.player = {8.5, 70.0, 2.5};
    in.playerEyeY = 71.62;
    in.spawnMobs = in.spawnMonsters = false;
    for (int t = 0; t < 100; ++t) mobs.tick(in);
    const Mob* c = mobs.find(id);
    CHECK(c != nullptr && c->x > 5.0 && c->x < 10.0 && std::abs(c->z - 12.5) < 0.01 && std::abs(c->y - 61.0625) < 0.01);
    // A furnace minecart given coal by a player to its west sets off east by itself, and keeps going on its fuel.
    Mob* furnace = mobs.spawn("furnace_minecart", 2.5, 61.0625, 12.5, true);
    CHECK(furnace != nullptr);
    if (furnace == nullptr) return;
    const int fid = furnace->id;
    CHECK(mobs.interact(fid, "coal", false) == 1 && furnace->cartFuel == 3600);
    in.player = {0.5, 61.0, 12.5};
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    const Mob* f = mobs.find(fid);
    CHECK(f != nullptr && f->x > 6.0 && f->vx > 0.1 && f->cartFuel == 3560);
    // Carts on a rail and what they meet, tick by tick as in the game (26.4.1, 2026-12-28): a pig is picked up, a golem is shoved and stops the
    // cart, a cart with goods stops at what stands there, two carts share their speed.
    struct Seen {
        int tick, who;
        double x, y, z;
    };
    struct Meeting {
        const char *name, *first, *second;
        double vx, x, y, z;
        std::vector<Seen> seen;
    };
    const Meeting meetings[] = {
        {"cart at pig", "minecart", "pig", 0.3, 3.5, 0.0625, 0.5,
         {{5, 0, 1.88470, 0.06250, 0.50000}, {5, 1, 3.50000, 0.00000, 0.50000}, {8, 0, 2.53322, 0.06250, 0.50000}, {8, 1, 2.53322, 0.25000, 0.50000}, {12, 0, 3.20447, 0.06250, 0.50000}, {12, 1, 3.20447, 0.25000, 0.50000}}},
        {"cart at golem", "minecart", "iron_golem", 0.3, 3.5, 0.0625, 0.5,
         {{5, 0, 1.88470, 0.06250, 0.50000}, {5, 1, 3.50000, 0.00000, 0.50000}, {8, 0, 2.43730, 0.06250, 0.50000}, {8, 1, 3.66951, 0.00000, 0.50000}, {12, 0, 2.43730, 0.06250, 0.50000}, {12, 1, 3.71575, 0.00000, 0.50000}}},
        {"pig in cart", "minecart", "pig", 0.0, 0.8, 0.0625, 0.6,
         {{3, 0, 0.35296, 0.06250, 0.50000}, {3, 1, 0.83466, 0.00000, 0.61100}, {5, 0, 0.10815, 0.06250, 0.50000}, {5, 1, 0.10815, 0.25000, 0.50000}, {8, 0, -0.19744, 0.06250, 0.50000}, {8, 1, -0.19744, 0.25000, 0.50000}}},
        {"golem in cart", "minecart", "iron_golem", 0.0, 0.8, 0.0625, 0.6,
         {{3, 0, 0.35296, 0.06250, 0.50000}, {3, 1, 0.83466, 0.00000, 0.61100}, {5, 0, -0.01527, 0.06250, 0.50000}, {5, 1, 0.99391, 0.00000, 0.64090}, {8, 0, -1.01685, 0.06250, 0.50000}, {8, 1, 1.20430, 0.00000, 0.67018}}},
        {"chest cart at pig", "chest_minecart", "pig", 0.3, 3.5, 0.0625, 0.5,
         {{5, 0, 1.98507, 0.06250, 0.50000}, {5, 1, 3.50000, 0.00000, 0.50000}, {8, 0, 2.56000, 0.06250, 0.50000}, {8, 1, 3.50000, 0.00000, 0.50000}, {12, 0, 2.56000, 0.06250, 0.50000}, {12, 1, 3.50000, 0.00000, 0.50000}}},
        {"chest at cart", "chest_minecart", "minecart", 0.3, 3.5, 0.0625, 0.5,
         {{5, 0, 1.98507, 0.06250, 0.50000}, {5, 1, 3.50000, 0.06250, 0.50000}, {7, 0, 2.52000, 0.06250, 0.50000}, {7, 1, 3.55000, 0.06250, 0.50000}, {8, 0, 2.46046, 0.06250, 0.50000}, {8, 1, 3.60627, 0.06250, 0.50000}, {12, 0, 2.23106, 0.06250, 0.50000}, {12, 1, 3.80232, 0.06250, 0.50000}}},
        {"furnace at cart", "furnace_minecart", "chest_minecart", 0.3, 3.5, 0.0625, 0.5,
         {{5, 0, 1.50000, 0.06250, 0.50000}, {5, 1, 3.50000, 0.06250, 0.50000}, {8, 0, 2.09571, 0.06250, 0.50000}, {8, 1, 3.50000, 0.06250, 0.50000}, {12, 0, 2.74623, 0.06250, 0.50000}, {12, 1, 4.17540, 0.06250, 0.50000}}},
    };
    Level line;  // (x from 13 to 23 has the rail, as x -3 to 7 there)
    for (int cx = 0; cx < 3; ++cx) line.putChunk({cx, 0}, std::make_shared<Chunk>());
    for (int x = 0; x < 48; ++x) {
        for (int z = 0; z < 16; ++z) line.setBlock(x, 60, z, stone);
    }
    for (int x = 13; x <= 23; ++x) line.setBlock(x, 61, 8, rail);
    for (int x = 13; x <= 23; ++x) rails::placed([&](int bx, int by, int bz) { return line.block(bx, by, bz); }, blocks, x, 61, 8, [&](int bx, int by, int bz, Block b) { line.setBlock(bx, by, bz, b); });
    const bool print = std::getenv("FALCON_PUSH_TRACE") != nullptr;
    for (const Meeting& w : meetings) {
        Mobs two(MobsHost{}, 11);
        MobTick at2 = in;
        at2.level = &line;
        at2.player = {200.5, 61.0, 200.5};
        at2.renderDistance = 32;
        int ids[2] = {0, 0};
        for (int i = 0; i < 2; ++i) {
            Mob* m = i == 0 ? two.spawn(w.first, 16.5, 61.0625, 8.5, true) : two.spawn(w.second, 16.0 + w.x, 61.0 + w.y, 8.0 + w.z, true);
            CHECK(m != nullptr);
            if (m == nullptr) return;
            m->yaw = m->yawo = 0.0f;
            m->growth = 0;
            m->fitSize();
            m->celebrating = 1000000;  // (it stands and does nothing of its own)
            if (i == 0) m->vx = w.vx;
            ids[i] = m->id;
        }
        for (int t = 1; t <= 12; ++t) {
            two.tick(at2);
            const Mob* m[2] = {two.find(ids[0]), two.find(ids[1])};
            CHECK(m[0] != nullptr && m[1] != nullptr);
            if (m[0] == nullptr || m[1] == nullptr) break;
            if (print) std::printf("T%d|rail %s|%.5f %.5f %.5f v %.5f|%.5f %.5f %.5f v %.5f%s\n", t, w.name, m[0]->x - 16.0, m[0]->y - 61.0, m[0]->z - 8.0, m[0]->vx, m[1]->x - 16.0, m[1]->y - 61.0, m[1]->z - 8.0, m[1]->vx, m[1]->vehicle != 0 ? " riding" : "");
            for (const Seen& s : w.seen) {
                if (s.tick != t) continue;
                const bool right = std::abs(m[s.who]->x - 16.0 - s.x) < 2.0e-3 && std::abs(m[s.who]->y - 61.0 - s.y) < 2.0e-3 && std::abs(m[s.who]->z - 8.0 - s.z) < 2.0e-3;
                if (!right) std::printf("rail %s, tick %d, %d: %.5f %.5f %.5f, not %.5f %.5f %.5f\n", w.name, t, s.who, m[s.who]->x - 16.0, m[s.who]->y - 61.0, m[s.who]->z - 8.0, s.x, s.y, s.z);
                CHECK(right);
            }
        }
    }
}

// LivingEntity.pushEntities: two cows in one spot drift apart; a collision rule that forbids it keeps them together.
void test_mob_push_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    double gaps[2] = {0.0, 0.0};
    for (const bool allowed : {true, false}) {  // (the same seed both times: the only difference is the push)
        MobsHost host;
        host.mayPush = [allowed](int, int) { return allowed; };
        Mobs mobs(host, 7);
        Mob* a = mobs.spawn("cow", 8.0, 61.0, 8.0, true);
        Mob* b = mobs.spawn("cow", 8.2, 61.0, 8.0, true);
        CHECK(a != nullptr && b != nullptr);
        if (a == nullptr || b == nullptr) return;
        const int ia = a->id, ib = b->id;
        MobTick in;
        in.level = &level;
        in.player = {2.5, 61.0, 2.5};
        in.playerEyeY = 62.62;
        in.spawnMobs = in.spawnMonsters = false;
        for (int t = 0; t < 20; ++t) mobs.tick(in);
        const double dx = mobs.find(ib)->x - mobs.find(ia)->x, dz = mobs.find(ib)->z - mobs.find(ia)->z;
        gaps[allowed ? 0 : 1] = std::sqrt(dx * dx + dz * dz);
    }
    std::printf("  mob push: %.2f apart pushed, %.2f not\n", gaps[0], gaps[1]);
    CHECK(gaps[0] > gaps[1] + 0.2);
    // NoAI: it stays put
    {
        MobsHost host;
        Mobs mobs(host, 8);
        Mob* c = mobs.spawn("cow", 8.5, 64.0, 8.5, true);
        CHECK(c != nullptr);
        if (c != nullptr) {
            c->noAi = true;
            const int ic = c->id;
            MobTick in;
            in.level = &level;
            in.player = {2.5, 61.0, 2.5};
            in.playerEyeY = 62.62;
            in.spawnMobs = in.spawnMonsters = false;
            for (int t = 0; t < 20; ++t) mobs.tick(in);
            CHECK(std::abs(mobs.find(ic)->y - 64.0) < 1e-9);
        }
    }
}

// A silverfish hit by a player wakes the infested block 3 blocks away 20 ticks later, and with mob griefing off it turns back into stone; it is
// still alive (Silverfish.hurtServer, SilverfishWakeUpFriendsGoal, Mobs::hurt).
void test_silverfish_hurt_wakes_friends(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), infested = blocks.find("infested_stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    level.setBlock(8, 61, 5, infested);
    MobsHost host;
    host.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b); };
    Mobs mobs(host, 21);
    Mob* fish = mobs.spawn("silverfish", 5.5, 61.0, 5.5, false);
    CHECK(fish != nullptr);
    if (fish == nullptr) return;
    const int id = fish->id;
    MobTick in;
    in.level = &level;
    in.player = {14.5, 61.0, 14.5};
    in.playerEyeY = 62.62;
    in.mobGriefing = false;
    in.spawnMobs = in.spawnMonsters = false;
    CHECK(mobs.hurt(id, 1.0f, 14.5, 14.5, 0.0f, true, true));
    for (int t = 0; t < 19; ++t) mobs.tick(in);
    CHECK(level.block(8, 61, 5) == infested);  // (not yet: 20 ticks)
    mobs.tick(in);
    CHECK(level.block(8, 61, 5) == stone);
    CHECK(mobs.find(id) != nullptr && mobs.find(id)->health > 0.0f);
}

// A silverfish with stone on all six sides, mob griefing on, hides in one of them: that block becomes its infested twin and the silverfish is
// gone (SilverfishMergeWithStoneGoal, Mobs::tickMob).
void test_silverfish_merges_into_stone(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), infested = blocks.find("infested_stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const int sides[5][3] = {{4, 61, 5}, {6, 61, 5}, {5, 61, 4}, {5, 61, 6}, {5, 62, 5}};
    for (const auto& w : sides) level.setBlock(w[0], w[1], w[2], stone);
    MobsHost host;
    host.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b); };
    Mobs mobs(host, 21);
    Mob* fish = mobs.spawn("silverfish", 5.5, 61.0, 5.5, false);
    CHECK(fish != nullptr);
    if (fish == nullptr) return;
    const int id = fish->id;
    MobTick in;
    in.level = &level;
    in.player = {14.5, 61.0, 14.5};
    in.playerEyeY = 62.62;
    in.spawnMobs = in.spawnMonsters = false;
    for (int t = 0; t < 400 && mobs.find(id) != nullptr && !mobs.find(id)->dead(); ++t) mobs.tick(in);
    int hidden = 0;
    for (const auto& w : sides) hidden += level.block(w[0], w[1], w[2]) == infested ? 1 : 0;
    CHECK(hidden == 1);
    CHECK(mobs.find(id) == nullptr || mobs.find(id)->dead());
}

// A silverfish with a target (the player) does not hide in the stone next to it, however long it stays there (SilverfishMergeWithStoneGoal:
// can_use needs no target).
void test_silverfish_with_target_does_not_merge(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), infested = blocks.find("infested_stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const int sides[5][3] = {{4, 61, 5}, {6, 61, 5}, {5, 61, 4}, {5, 61, 6}, {5, 62, 5}};
    for (const auto& w : sides) level.setBlock(w[0], w[1], w[2], stone);
    MobsHost host;
    host.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b); };
    Mobs mobs(host, 21);
    Mob* fish = mobs.spawn("silverfish", 5.5, 61.0, 5.5, false);
    CHECK(fish != nullptr);
    if (fish == nullptr) return;
    const int id = fish->id;
    MobTick in;
    in.level = &level;
    in.player = {14.5, 61.0, 14.5};
    in.playerEyeY = 62.62;
    in.difficulty = 2;
    in.playerTargetable = true;  // (the player stays a target to it)
    in.spawnMobs = in.spawnMonsters = false;
    CHECK(mobs.hurt(id, 1.0f, 14.5, 14.5, 0.0f, true, true));  // (hurt by a player: HurtByTarget, so it has a target)
    CHECK(mobs.find(id) != nullptr && mobs.find(id)->target == 1);
    // (40 ticks: walled in, it cannot see the player, and a chaser forgets its target after 60 of those)
    for (int t = 0; t < 40 && mobs.find(id) != nullptr; ++t) mobs.tick(in);
    CHECK(mobs.find(id) != nullptr && mobs.find(id)->target == 1);
    int hidden = 0;
    for (const auto& w : sides) hidden += level.block(w[0], w[1], w[2]) == infested ? 1 : 0;
    CHECK(hidden == 0);
    CHECK(mobs.find(id) != nullptr && mobs.find(id)->health > 0.0f);
}

// Poison on a silverfish (a magic hit, no player or mob) starts its 20-tick wake countdown: the infested block 3 blocks away turns back into
// stone (Mobs::tickEffects -> hurt, magic).
void test_silverfish_poison_wakes_friends(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), infested = blocks.find("infested_stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    level.setBlock(8, 61, 5, infested);
    MobsHost host;
    host.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b); };
    Mobs mobs(host, 21);
    Mob* fish = mobs.spawn("silverfish", 5.5, 61.0, 5.5, false);
    CHECK(fish != nullptr);
    if (fish == nullptr) return;
    const int id = fish->id;
    CHECK(mobs.addEffect(id, StatusEffect{"poison", 0, 200, true}));
    MobTick in;
    in.level = &level;
    in.player = {14.5, 61.0, 14.5};
    in.playerEyeY = 62.62;
    in.mobGriefing = false;
    in.spawnMobs = in.spawnMonsters = false;
    // (poison's first hit comes within 25 ticks; the countdown then needs 20 more)
    for (int t = 0; t < 80; ++t) mobs.tick(in);
    CHECK(level.block(8, 61, 5) == stone);
    CHECK(mobs.find(id) != nullptr && mobs.find(id)->health > 0.0f);
}

// Wither is not magic for a silverfish (Horizon's silverfish_hurt counts DamageKind::Magic only): a withered silverfish does not start the
// countdown, so the infested block 3 blocks away stays infested.
void test_silverfish_wither_does_not_wake_friends(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), infested = blocks.find("infested_stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    level.setBlock(8, 61, 5, infested);
    MobsHost host;
    host.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b); };
    Mobs mobs(host, 21);
    Mob* fish = mobs.spawn("silverfish", 5.5, 61.0, 5.5, false);
    CHECK(fish != nullptr);
    if (fish == nullptr) return;
    const int id = fish->id;
    CHECK(mobs.addEffect(id, StatusEffect{"wither", 0, 200, true}));
    MobTick in;
    in.level = &level;
    in.player = {14.5, 61.0, 14.5};
    in.playerEyeY = 62.62;
    in.mobGriefing = false;
    in.spawnMobs = in.spawnMonsters = false;
    for (int t = 0; t < 80; ++t) mobs.tick(in);
    CHECK(level.block(8, 61, 5) == infested);
}

// Frosted ice melts back to water only when fewer than four of its sides are frosted ice (FrostedIceBlock.tick).
void test_frosted_ice_melt_rule() {
    CHECK(frostedIceMelts(0) && frostedIceMelts(3));
    CHECK(!frostedIceMelts(4) && !frostedIceMelts(6));
}

// The feature runs' writes going into a chunk (world/world_pipeline.hpp): a neighbour's grass does not replace a trunk's log.
void test_run_merge(const BlockRegistry& blocks) {
    const Block air = blocks.find("air").value(), log = blocks.find("oak_log").value(), grass = blocks.find("short_grass").value(), leaves = blocks.find("oak_leaves").value();
    const Block tall = blocks.find("tall_grass").value();
    const Block lower = blocks.with(tall, "half", "lower"), upper = blocks.with(tall, "half", "upper");
    const auto shapes = CollisionShapes::makeFromBoxes(blocks, {{grass, {}}, {lower, {}}, {upper, {}}});
    {
        std::array<std::int16_t, 256> surface;
        surface.fill(70);
        surface[5 + 16 * 3] = 90;  // a pillar
        const auto light = draftLight(surface);
        CHECK(light->skyAt(0, 70, 0) == 15 && light->skyAt(0, 69, 0) == 14 && light->skyAt(0, 55, 0) == 0 && light->skyAt(0, -60, 0) == 0);
        CHECK(light->skyAt(5, 89, 3) == 14 && light->skyAt(5, 90, 3) == 15 && light->skyAt(6, 80, 3) == 15 && light->skyAt(5, 200, 3) == 15);
    }
    RunMerge merge(blocks, *shapes);
    Block cell = air;
    std::uint8_t writer = 0;
    const auto put = [&](Block b, std::uint8_t run, int y) {
        if (merge.write(cell, writer, b, run, 3, y, 4)) cell = b;
        return cell;
    };
    // Tall seagrass stands in water, its top too; other two-block plants need air there.
    const Block water = blocks.find("water").value(), seagrass = blocks.find("tall_seagrass").value();
    CHECK(upperHalfFits(blocks, seagrass, water) && upperHalfFits(blocks, seagrass, air) && !upperHalfFits(blocks, seagrass, log));
    CHECK(upperHalfFits(blocks, lower, air) && !upperHalfFits(blocks, lower, water));
    CHECK(put(log, 1, 70) == log);
    CHECK(put(grass, 2, 70) == log);    // another run's plant
    CHECK(put(leaves, 2, 70) == log);   // another tree's leaves
    CHECK(put(leaves, 1, 70) == leaves && put(leaves, 2, 70) == leaves && put(log, 1, 70) == log);  // (its own, leaves over leaves, a trunk over leaves)
    const Block stone = blocks.find("stone").value();
    CHECK(put(stone, 2, 70) == stone);  // anything else: the last run wins
    CHECK(put(grass, 2, 70) == grass);  // the run's own plant over its own block
    CHECK(put(log, 3, 70) == log);      // a trunk over an earlier plant
    CHECK(put(lower, 4, 70) == log);
    cell = air, writer = 0;
    CHECK(put(upper, 4, 71) == air);    // the refused plant's upper half goes too
    CHECK(put(grass, RunMerge::kStructures, 70) == grass);
    cell = log, writer = 0;
    CHECK(put(grass, 1, 70) == grass);  // over the terrain: the run saw it
}

void test_mob_hunting(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    MobsHost host;
    Mobs mobs(host, 11);
    Mob* wolf = mobs.spawn("wolf", 4.5, 61.0, 4.5, true);
    Mob* sheep = mobs.spawn("sheep", 8.5, 61.0, 4.5, true);
    Mob* cod = mobs.spawn("cod", 12.5, 61.0, 12.5, true);
    CHECK(wolf != nullptr && sheep != nullptr && cod != nullptr);
    if (wolf == nullptr || sheep == nullptr || cod == nullptr) return;
    const int is = sheep->id, ic = cod->id;
    MobTick in;
    in.level = &level;
    in.player = {2.5, 61.0, 14.5};
    in.playerEyeY = 62.62;
    in.difficulty = 2;
    in.spawnMobs = in.spawnMonsters = false;
    for (int t = 0; t < 200; ++t) mobs.tick(in);
    const Mob* s = mobs.find(is);
    CHECK(s == nullptr || s->health < 8.0f);
    for (int t = 0; t < 200; ++t) mobs.tick(in);
    const Mob* c = mobs.find(ic);
    std::printf("  hunting: sheep %.1f health, cod %.1f after 400 ticks on land\n", s ? s->health : 0.0f, c ? c->health : 0.0f);
    CHECK(c == nullptr || c->health < 3.0f);
    // A tadpole near its time becomes a frog; a frog takes a small slime; a goat rams a cow; a hurt armadillo rolls up.
    Mobs more(host, 12);
    Mob* tadpole = more.spawn("tadpole", 2.5, 61.0, 2.5, true);
    Mob* frog = more.spawn("frog", 8.5, 61.0, 8.5, true);
    Mob* slime = more.spawn("slime", 10.5, 61.0, 8.5, true);
    Mob* goat = more.spawn("goat", 3.5, 61.0, 12.5, true);
    Mob* cow = more.spawn("cow", 3.5, 61.0, 6.5, true);
    Mob* armadillo = more.spawn("armadillo", 13.5, 61.0, 2.5, true);
    CHECK(tadpole && frog && slime && goat && cow && armadillo);
    if (!(tadpole && frog && slime && goat && cow && armadillo)) return;
    tadpole->growth = 2;
    more.resize(slime->id, 1);
    goat->ramCooldown = 0;
    const int islime = slime->id, icow = cow->id, iarm = armadillo->id;
    more.hurt(iarm, 1.0f, 13.5, 3.5, 0.0f, true);
    for (int t = 0; t < 300; ++t) more.tick(in);
    int frogs = 0;
    for (const Mob& m : more.mobs()) frogs += !m.dead() && std::string_view(m.species->id) == "frog";
    const Mob* sl = more.find(islime);
    const Mob* cw = more.find(icow);
    std::printf("  land: %d frogs, slime %s, cow health %.1f, armadillo rolled %d\n", frogs, sl && !sl->dead() ? "alive" : "eaten", cw ? cw->health : 0.0f, more.find(iarm) ? more.find(iarm)->rolled : -1);
    CHECK(frogs == 2);
    CHECK(sl == nullptr || sl->dead());
    CHECK(cw == nullptr || cw->health < 10.0f);
    // Panda genes: brown and weak show only twice over. A frog with spawn lays it on still water; a door-breaking zombie on Hard gets
    // through a wooden door; a fox under a roof by day, nobody near, falls asleep.
    Mob probe;
    probe.variant = "brown", probe.hiddenGene = "normal";
    CHECK(pandaGene(probe) == "normal");
    probe.hiddenGene = "brown";
    CHECK(pandaGene(probe) == "brown");
    probe.variant = "lazy";
    CHECK(pandaGene(probe) == "lazy");
    const Block water = blocks.find("water").value(), air = blocks.find("air").value();
    const Block door = blocks.find("oak_door").value();
    level.setBlock(6, 60, 8, water);
    for (int x = 0; x < 16; ++x) {
        if (x == 8) continue;
        level.setBlock(x, 61, 11, stone), level.setBlock(x, 62, 11, stone);
    }
    level.setBlock(8, 61, 11, blocks.with(door, "half", "lower"));
    level.setBlock(8, 62, 11, blocks.with(door, "half", "upper"));
    installCollisionShapes(CollisionShapes::makeFromBoxes(blocks, {{blocks.with(door, "half", "lower"), {Aabb{0, 0, 0.8125, 1, 1, 1}}},
                                                                   {blocks.with(door, "half", "upper"), {Aabb{0, 0, 0.8125, 1, 1, 1}}}}));  // (a closed door's slab)
    for (int x = 10; x < 16; ++x) {
        for (int z = 0; z < 6; ++z) level.setBlock(x, 64, z, stone);
    }
    {  // (WalkNodeEvaluator: a closed wooden door stops a path unless the mob opens doors)
        const auto shut = findMobPath(level, {8, 61, 13}, {8, 61, 5}, 0.6f, 1.95f, 800, false, false);
        const auto through = findMobPath(level, {8, 61, 13}, {8, 61, 5}, 0.6f, 1.95f, 800, false, true);
        CHECK(std::none_of(shut.begin(), shut.end(), [](const std::array<int, 3>& c) { return c[2] < 11; }));
        CHECK(!through.empty() && through.back()[2] < 11);
    }
    MobsHost world;
    world.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b); };
    Mobs third(world, 13);
    Mob* mother = third.spawn("frog", 8.5, 61.0, 8.5, true);
    Mob* zombie = third.spawn("zombie", 8.5, 61.0, 13.5, true);
    Mobs foxes(world, 14);  // (apart: the zombie would keep it awake)
    Mob* fox = foxes.spawn("fox", 13.5, 61.0, 2.5, true);
    CHECK(mother && zombie && fox);
    if (!(mother && zombie && fox)) return;
    mother->hasEgg = true;
    zombie->breaksDoors = true;
    zombie->target = 1;
    const int ifox = fox->id;
    in.difficulty = 3;
    in.playerTargetable = true;
    in.player = {8.5, 61.0, 3.5};
    in.playerEyeY = 62.62;
    for (int t = 0; t < 400; ++t) third.tick(in);
    for (int t = 0; t < 40; ++t) foxes.tick(in);
    const bool spawnLaid = blocks.type(level.block(6, 61, 8)).name == "frogspawn";
    const bool doorGone = level.block(8, 61, 11) == air;
    installCollisionShapes(nullptr);
    const Mob* fx = foxes.find(ifox);
    std::printf("  land 2: frogspawn %s, door %s, fox %s\n", spawnLaid ? "laid" : "not laid", doorGone ? "broken" : "standing", fx && fx->foxSleeping ? "asleep" : "awake");
    CHECK(spawnLaid);
    CHECK(doorGone);
    CHECK(fx != nullptr && fx->foxSleeping);
    // Water: a pufferfish with the player beside it puffs right up; cod come together as a school; a dolphin under water uses up its air.
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            for (int y = 80; y <= 86; ++y) level.setBlock(x, y, z, water);
        }
    }
    Mobs sea(world, 15);
    const Mob* puffer = sea.spawn("pufferfish", 8.5, 82.0, 8.5, true);
    const Mob* dolphin = sea.spawn("dolphin", 13.5, 81.0, 13.5, true);
    CHECK(puffer && dolphin);
    if (!(puffer && dolphin)) return;
    const int ipuffer = puffer->id, idolphin = dolphin->id;
    for (int i = 0; i < 4; ++i) sea.spawn("cod", 2.5 + i, 83.0, 2.5, true);
    for (int t = 0; t < 60; ++t) {  // (the player keeps beside it)
        if (const Mob* p = sea.find(ipuffer)) in.player = {p->x + 1.0, p->y, p->z};
        sea.tick(in);
    }
    int schooled = 0;
    for (const Mob& m : sea.mobs()) schooled += std::string_view(m.species->id) == "cod" && m.leader != 0 ? 1 : 0;
    std::printf("  water: puff %d, %d cod following, dolphin air %d\n", sea.find(ipuffer) ? sea.find(ipuffer)->puff : -1, schooled, sea.find(idolphin) ? sea.find(idolphin)->air : -1);
    CHECK(sea.find(ipuffer) && sea.find(ipuffer)->puff == 2);
    CHECK(schooled == 3);
    CHECK(sea.find(idolphin) && sea.find(idolphin)->air < 4800);
    // A strider on stone is cold; a parrot is one of the five colours and a cookie kills it; a turtle's home is where it came into the world.
    Mobs misc(world, 16);
    const Mob* strider = misc.spawn("strider", 3.5, 61.0, 13.5, true);
    Mob* parrot = misc.spawn("parrot", 5.5, 63.0, 13.5, true);
    const Mob* turtle = misc.spawn("turtle", 1.5, 61.0, 14.5, true);
    CHECK(strider && parrot && turtle);
    if (!(strider && parrot && turtle)) return;
    const int istrider = strider->id, iparrot = parrot->id;
    CHECK(!parrot->variant.empty() && turtle->home.has_value() && (*turtle->home)[0] == 1);
    for (int t = 0; t < 5; ++t) misc.tick(in);
    CHECK(misc.find(istrider) && misc.find(istrider)->cold);
    CHECK(misc.interact(iparrot, "cookie", false) == 1 && (misc.find(iparrot) == nullptr || misc.find(iparrot)->dead()));
    // Two tamed parrots the player stands in land on the two shoulders; they get off once the player falls (not before 20 ticks there).
    Mobs perch(world, 19);
    Mob* p1 = perch.spawn("parrot", 6.5, 61.0, 6.5, true);
    Mob* p2 = perch.spawn("parrot", 6.5, 61.0, 6.5, true);
    CHECK(p1 && p2);
    if (!(p1 && p2)) return;
    p1->tamed = p2->tamed = true;
    p1->shoulderWait = p2->shoulderWait = 200;
    const int ip1 = p1->id, ip2 = p2->id;
    MobTick at = in;
    at.player = {6.5, 61.0, 6.5};
    at.shoulderLand = true;
    for (int t = 0; t < 3; ++t) perch.tick(at);
    const int s1 = perch.find(ip1) ? perch.find(ip1)->shoulder : -1, s2 = perch.find(ip2) ? perch.find(ip2)->shoulder : -1;
    at.shoulderLand = false;
    at.shoulderDrop = true;
    for (int t = 0; t < 25; ++t) perch.tick(at);
    std::printf("  parrots: shoulders %d and %d, then %d and %d\n", s1, s2, perch.find(ip1) ? perch.find(ip1)->shoulder : -1, perch.find(ip2) ? perch.find(ip2)->shoulder : -1);
    CHECK(s1 + s2 == 3);
    CHECK(perch.find(ip1) && perch.find(ip1)->shoulder == 0 && perch.find(ip2) && perch.find(ip2)->shoulder == 0);
    // A bee finds the hive, pollinates the flower, takes the nectar home and the hive fills a level when it comes out.
    const Block hiveBlock = blocks.with(blocks.find("beehive").value(), "facing", "south");
    level.setBlock(12, 72, 12, hiveBlock);
    level.setBlock(12, 70, 8, stone);
    level.setBlock(12, 71, 8, blocks.find("dandelion").value());
    Mobs bees(world, 17);
    const Mob* bee = bees.spawn("bee", 12.5, 71.0, 10.5, true);
    CHECK(bee != nullptr);
    if (bee == nullptr) return;
    const int ibee = bee->id;
    in.night = false;
    int entered = 0;
    for (int t = 0; t < 3600; ++t) {
        bees.tick(in);
        if (const Mob* b = bees.find(ibee); b && b->inHive > 0) entered = 1;
    }
    std::printf("  bee: %s the hive, honey level %s\n", entered ? "went into" : "never went into", std::string(blocks.get(level.block(12, 72, 12), "honey_level")).c_str());
    CHECK(entered == 1);
    CHECK(blocks.get(level.block(12, 72, 12), "honey_level") != "0");
    // A happy ghast takes a harness, is ridden, and flies the way the rider looks while forward is held.
    Mobs sky(world, 18);
    const Mob* ghast = sky.spawn("happy_ghast", 8.5, 100.0, 8.5, true);
    CHECK(ghast != nullptr);
    if (ghast == nullptr) return;
    const int ighast = ghast->id;
    CHECK(sky.interact(ighast, "blue_harness", false) == 1);
    CHECK(sky.interact(ighast, "", false) == 6);
    in.mount = ighast;
    in.mountForward = 1.0f;
    in.playerYaw = 0.0f, in.playerPitch = 0.0f;
    for (int t = 0; t < 40; ++t) sky.tick(in);
    std::printf("  happy ghast: %.2f blocks along z in 2 s\n", sky.find(ighast) ? sky.find(ighast)->z - 8.5 : -1.0);
    CHECK(sky.find(ighast) && sky.find(ighast)->z > 12.0);
    in.mount = 0;
    in.mountForward = 0.0f;
    // A player standing on top of it keeps it still; a tropical fish comes with one of the game's packed variants.
    if (Mob* g = sky.find(ighast)) {
        g->vx = 0.1;
        in.player = {g->x + 1.0, g->y + g->height, g->z};
        in.playerPushable = true;
    }
    sky.tick(in);
    CHECK(sky.find(ighast) && sky.find(ighast)->stillTimeout == 10 && sky.find(ighast)->vx == 0.0);
    const Mob* fish = sky.spawn("tropical_fish", 4.5, 90.0, 4.5, true);
    CHECK(fish != nullptr && !fish->variant.empty() && (std::atoll(fish->variant.c_str()) & 0xFF) <= 1 && (std::atoll(fish->variant.c_str()) >> 8 & 0xFF) <= 5);
}

// A bee's way round a wall (findFlyPath), and a hive taken with silk touch keeps its bees (Mobs::takeBees, putBees).
void test_bee_path_and_hive(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int y = 60; y < 66; ++y) {
        for (int z = 0; z < 16; ++z) level.setBlock(8, y, z, stone);  // a wall across the chunk, open above y 65
    }
    const auto path = findFlyPath(level, {4, 62, 8}, {12, 62, 8}, 2000);
    CHECK(!path.empty() && std::abs(path.back()[0] - 12) <= 1);
    bool over = false;
    for (const auto& n : path) over = over || (n[0] == 8 && (n[1] >= 66 || n[1] < 60));  // (over it or under it: the world is air below)
    CHECK(over);
    const Block nest = blocks.find("bee_nest").value();
    level.setBlock(2, 61, 2, nest);
    MobsHost host;
    Mobs mobs(host, 5);
    mobs.putBees(2, 61, 2, 2);
    CHECK(mobs.mobs().size() == 2 && mobs.mobs()[0].inHive > 0);
    CHECK(mobs.takeBees(2, 61, 2) == 2 && mobs.mobs().empty());
}

// TraderLlama: led by its trader, it leaves a tick before it, and spits at what hurt the trader.
void test_trader_llama_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    MobsHost host;
    Mobs mobs(host, 5);
    Mob* trader = mobs.spawn("wandering_trader", 6.5, 61.0, 6.5, true);
    Mob* llama = mobs.spawn("trader_llama", 8.5, 61.0, 6.5, true);
    Mob* zombie = mobs.spawn("zombie", 6.5, 61.0, 10.5, true);
    CHECK(trader != nullptr && llama != nullptr && zombie != nullptr);
    if (trader == nullptr || llama == nullptr || zombie == nullptr) return;
    const int tid = trader->id, lid = llama->id, zid = zombie->id;
    llama->leash = 3;
    llama->leashHolder = tid;
    trader->despawnDelay = 60;
    MobTick in;
    in.level = &level;
    in.player = {8.5, 70.0, 30.5};
    in.playerEyeY = 71.62;
    in.dayTime = 4000;
    in.spawnMobs = in.spawnMonsters = false;
    CHECK(mobs.hurt(tid, 1.0f, 6.5, 10.5, 0.4f, false, false, zid));
    for (int t = 0; t < 5; ++t) mobs.tick(in);
    CHECK(mobs.find(lid) != nullptr && mobs.find(lid)->targetMob == zid && mobs.find(lid)->despawnDelay > 0);
    for (int t = 0; t < 80; ++t) mobs.tick(in);
    CHECK(mobs.find(tid) == nullptr && mobs.find(lid) == nullptr);
}

// A farmer at work (HarvestFarmland): grown wheat round it is broken (the drops lie there) and wheat seeds are planted in its place.
void test_farmer_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), farmland = blocks.find("farmland").value();
    const Block grown = blocks.with(blocks.find("wheat").value(), "age", "7");
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    for (int x = 4; x <= 8; ++x) {
        for (int z = 4; z <= 8; ++z) {
            level.setBlock(x, 60, z, farmland);
            level.setBlock(x, 61, z, grown);
        }
    }
    installCollisionShapes(CollisionShapes::makeFromBoxes(blocks, {{farmland, {Aabb{0, 0, 0, 1, 15.0 / 16.0, 1}}}}));
    MobsHost host;
    int broken = 0;
    host.villagerFarm = [&](int x, int y, int z, const char* block) {
        broken += block == nullptr ? 1 : 0;
        level.setBlock(x, y, z, block != nullptr ? blocks.find(block).value() : Block::Air);
    };
    Mobs mobs(host, 3);
    Mob* v = mobs.spawn("villager", 6.5, 61.0, 6.5, true);
    CHECK(v != nullptr);
    if (v == nullptr) return;
    v->profession = "farmer";
    v->farmItems[0] = 5;
    const int id = v->id;
    MobTick in;
    in.level = &level;
    in.player = {8.5, 70.0, 30.5};
    in.playerEyeY = 71.62;
    in.dayTime = 4000;  // (work)
    in.spawnMobs = in.spawnMonsters = false;
    for (int t = 0; t < 400; ++t) mobs.tick(in);
    int young = 0;
    for (int x = 4; x <= 8; ++x) {
        for (int z = 4; z <= 8; ++z) young += blocks.type(level.block(x, 61, z)).name == "wheat" && blocks.get(level.block(x, 61, z), "age") == "0" ? 1 : 0;
    }
    std::printf("  a farmer: %d crops broken, %d planted, %d seeds left\n", broken, young, mobs.find(id)->farmItems[0]);
    CHECK(broken >= 1 && young >= 1 && mobs.find(id)->farmItems[0] == 5 - young);
    // WorkAtComposter: at its composter a farmer empties it when full and composts the wheat seeds past 10 (here 15: five go in)
    {
        MobsHost h2;
        int put = 0, emptied = 0;
        h2.compost = [&](int, int, int, const char* item) { return item == nullptr ? (++emptied, 0) : (++put, 1); };
        Mobs farm(h2, 4);
        Mob* f = farm.spawn("villager", 2.5, 61.0, 2.5, true);
        CHECK(f != nullptr);
        if (f != nullptr) {
            f->profession = "farmer";
            f->jobSite = std::array<int, 3>{2, 61, 3};
            f->farmItems[0] = 15;
            const int fid = f->id;
            for (int t = 0; t < 650; ++t) farm.tick(in);
            CHECK(put == 5 && emptied >= 1 && farm.find(fid)->farmItems[0] == 10);
        }
    }
    // TradeWithVillager: a farmer with 40 wheat that meets another villager throws it half
    {
        MobsHost h3;
        int wheat = 0;
        h3.dropItem = [&](ItemStack st, double, double, double) { wheat += st.type().name == "wheat" ? st.count : 0; };
        Mobs town(h3, 6);
        Mob* f = town.spawn("villager", 2.5, 61.0, 12.5, true);
        Mob* g = town.spawn("villager", 3.5, 61.0, 12.5, true);
        CHECK(f != nullptr && g != nullptr);
        if (f != nullptr && g != nullptr) {
            f->profession = "farmer";
            f->farmItems[2] = 40;
            f->mate = g->id;
            const int fid = f->id;
            MobTick in2 = in;
            in2.dayTime = 10000;  // (not at work)
            for (int t = 0; t < 40 && wheat == 0; ++t) town.tick(in2);
            CHECK(wheat == 20 && town.find(fid)->farmItems[2] == 20);
        }
    }
    installCollisionShapes(nullptr);
}

void test_redstone_real(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), air = Block::Air;
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    Redstone* self = nullptr;
    bool plateInside = false;
    Aabb standing{5.2, 61.0, 11.2, 5.8, 62.8, 11.8};
    int primed = 0;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        const Block old = level.block(x, y, z);
        if (!level.setBlock(x, y, z, block)) return false;
        self->changed(x, y, z, old);
        return true;
    };
    host.primeTnt = [&](int, int, int) { ++primed; };
    host.forEachEntity = [&](const std::function<void(const Aabb&, bool, bool)>& see) {
        if (plateInside) see(standing, true, false);
    };
    Redstone redstone(level, host, 5);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, b(text)); };

    // A lever on the floor, four pieces of dust, a repeater (its input is on the west, where the dust is) and a lamp on its output side.
    put(8, 61, 2, "redstone_lamp");
    put(7, 61, 2, "repeater[facing=west,delay=1]");
    for (int x = 3; x <= 6; ++x) put(x, 61, 2, "redstone_wire");
    CHECK(get(3, 61, 2, "power") == "0" && get(8, 61, 2, "lit") == "false");
    put(2, 61, 2, "lever[face=floor,facing=east,powered=false]");
    CHECK(redstone.use(2, 61, 2) && get(2, 61, 2, "powered") == "true");  // a click on the lever
    CHECK(get(3, 61, 2, "power") == "15" && get(4, 61, 2, "power") == "14" && get(5, 61, 2, "power") == "13" && get(6, 61, 2, "power") == "12");  // the dust loses one a block
    CHECK(get(7, 61, 2, "powered") == "false");  // the repeater has not answered yet
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(7, 61, 2, "powered") == "true" && get(8, 61, 2, "lit") == "true");  // two ticks later it has, and the lamp is on
    CHECK(redstone.use(2, 61, 2) && get(2, 61, 2, "powered") == "false");
    for (int i = 0; i < 12; ++i) redstone.tick();
    CHECK(get(3, 61, 2, "power") == "0" && get(6, 61, 2, "power") == "0" && get(7, 61, 2, "powered") == "false" && get(8, 61, 2, "lit") == "false");

    // A button gives a pulse: 20 ticks for stone.
    put(3, 61, 8, "redstone_lamp");
    put(2, 61, 8, "stone_button[face=floor,facing=north,powered=false]");
    CHECK(redstone.use(2, 61, 8) && get(2, 61, 8, "powered") == "true" && get(3, 61, 8, "lit") == "true");
    for (int i = 0; i < 19; ++i) redstone.tick();
    CHECK(get(2, 61, 8, "powered") == "true");
    for (int i = 0; i < 8; ++i) redstone.tick();
    CHECK(get(2, 61, 8, "powered") == "false" && get(3, 61, 8, "lit") == "false");

    // A lectern's pulse is strong into the block under it: the stone takes it and the lamp beside the stone lights; the lamp is off after the pulse.
    put(4, 61, 6, "stone");
    put(4, 62, 6, "lectern[facing=north,has_book=true,powered=false]");
    put(5, 61, 6, "redstone_lamp");
    redstone.pulseLectern(4, 62, 6);
    CHECK(get(4, 62, 6, "powered") == "true" && get(5, 61, 6, "lit") == "true");
    for (int i = 0; i < 10; ++i) redstone.tick();
    CHECK(get(4, 62, 6, "powered") == "false" && get(5, 61, 6, "lit") == "false");

    // A door opens with power, both halves, and shuts when it goes.
    put(12, 61, 2, "oak_door[facing=east,half=lower,hinge=left,open=false,powered=false]");
    put(12, 62, 2, "oak_door[facing=east,half=upper,hinge=left,open=false,powered=false]");
    put(12, 61, 3, "redstone_block");
    CHECK(get(12, 61, 2, "open") == "true" && get(12, 62, 2, "open") == "true" && get(12, 61, 2, "powered") == "true");
    host.setBlock(12, 61, 3, air);
    CHECK(get(12, 61, 2, "open") == "false" && get(12, 62, 2, "open") == "false");
    CHECK(redstone.use(12, 61, 2) && get(12, 61, 2, "open") == "true" && get(12, 62, 2, "open") == "true");  // by hand
    put(12, 61, 5, "iron_door[facing=east,half=lower,hinge=left,open=false,powered=false]");
    CHECK(!redstone.use(12, 61, 5));  // an iron door does not answer to a hand

    // TNT next to a block of redstone is lit.
    put(14, 61, 2, "tnt");
    put(14, 61, 3, "redstone_block");
    CHECK(primed == 1 && level.block(14, 61, 2) == air);

    // A pressure plate under a lamp's neighbour: pressed while something stands on it.
    put(4, 61, 11, "redstone_lamp");
    put(5, 61, 11, "oak_pressure_plate[powered=false]");
    plateInside = true;
    redstone.tick();
    CHECK(get(5, 61, 11, "powered") == "true" && get(4, 61, 11, "lit") == "true");
    plateInside = false;
    for (int i = 0; i < 26; ++i) redstone.tick();  // (it looks again every 20 ticks)
    CHECK(get(5, 61, 11, "powered") == "false" && get(4, 61, 11, "lit") == "false");

    // An observer gives a two tick pulse when what it looks at changes.
    put(9, 61, 12, "observer[facing=north,powered=false]");
    CHECK(get(9, 61, 12, "powered") == "false");
    put(9, 61, 11, "stone");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(9, 61, 12, "powered") == "true");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(9, 61, 12, "powered") == "false");

    // A torch is lit, and goes out when the block it stands on is powered (an inverter).
    put(1, 61, 14, "redstone_block");
    put(1, 62, 14, "redstone_torch[lit=true]");
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(get(1, 62, 14, "lit") == "false");  // a block of redstone gives its signal to the torch on it, which goes out
    put(3, 61, 14, "stone");
    put(3, 62, 14, "redstone_torch[lit=true]");
    put(4, 61, 14, "lever[face=wall,facing=east,powered=false]");  // on the east side of the stone block (facing away from it)
    CHECK(redstone.use(4, 61, 14));
    for (int i = 0; i < 4; ++i) redstone.tick();
    CHECK(get(3, 62, 14, "lit") == "false");  // the lever powers the stone block strongly, so the torch on top goes out

    // Pistons: a lever beside a piston pushes the stone in front of it out a block and the head takes its place; off again, a sticky
    // piston pulls the stone back, a plain one leaves it. Twelve is the most a piston moves; obsidian does not move. A torch in the way breaks.
    const auto pistonAt = [&](int x, const char* kind) {
        put(x, 61, 10, (std::string(kind) + "[facing=south,extended=false]").c_str());
        put(x, 61, 11, "stone");
        put(x + 1, 61, 10, "lever[face=floor,facing=east,powered=false]");
    };
    const auto name = [&](int x, int y, int z) { return blocks.type(level.block(x, y, z)).name; };
    pistonAt(2, "sticky_piston");
    CHECK(redstone.use(3, 61, 10));
    CHECK(name(2, 61, 11) == "stone");  // (a block event: the move comes at the end of the tick)
    const auto ticks = [&](int n) {
        for (int i = 0; i < n; ++i) redstone.tick();
    };
    redstone.tick();
    // The move takes two more ticks: the stone and the head are moving pistons, drawn sliding, half a block a tick (a quarter at half a tick).
    CHECK(get(2, 61, 10, "extended") == "true" && name(2, 61, 11) == "moving_piston" && name(2, 61, 12) == "moving_piston");
    const auto draws = redstone.movingDraws(0.5f);
    CHECK(draws.size() == 2 && blocks.type(draws[0].first).name == "stone" && std::abs(draws[0].second[2] - 11.25) < 1e-6 && draws[0].second[0] == 2.0);
    CHECK(draws.size() == 2 && blocks.type(draws[1].first).name == "piston_head" && std::string(blocks.get(draws[1].first, "short")) == "true" &&
          std::abs(draws[1].second[2] - 10.25) < 1e-6);
    redstone.tick();
    CHECK(name(2, 61, 12) == "moving_piston" && redstone.movingDraws(1.0f).size() == 2 && std::abs(redstone.movingDraws(1.0f)[0].second[2] - 12.0) < 1e-6);
    redstone.tick();  // (it lands at the end of the second tick after the event)
    CHECK(name(2, 61, 11) == "piston_head" && name(2, 61, 12) == "stone" && redstone.movingBlocks().empty());
    CHECK(redstone.takeLanded().size() == 2 && redstone.takeLanded().empty());  // (drawn on their own until the mesh has them)
    CHECK(redstone.use(3, 61, 10));
    redstone.tick();
    CHECK(name(2, 61, 10) == "moving_piston" && name(2, 61, 11) == "moving_piston" && name(2, 61, 12) == "air");  // the base draws its head in
    ticks(2);
    CHECK(get(2, 61, 10, "extended") == "false" && name(2, 61, 11) == "stone" && name(2, 61, 12) == "air");  // (pulled back)
    // A pulse too short: the retraction comes while the stone is still sliding out, and it is dropped where it was going.
    CHECK(redstone.use(3, 61, 10));
    redstone.tick();
    CHECK(redstone.use(3, 61, 10));
    ticks(3);
    CHECK(get(2, 61, 10, "extended") == "false" && name(2, 61, 11) == "air" && name(2, 61, 12) == "stone");
    pistonAt(6, "piston");
    CHECK(redstone.use(7, 61, 10));
    ticks(3);
    CHECK(name(6, 61, 12) == "stone");
    CHECK(redstone.use(7, 61, 10));
    ticks(3);
    CHECK(name(6, 61, 11) == "air" && name(6, 61, 12) == "stone");  // (a plain piston leaves it)
    // Mid-slide the stone collides where it has got to (half way into 13), and the slide is kept by a save; landAll puts it where it was going.
    put(6, 61, 11, "stone");
    CHECK(redstone.use(7, 61, 10));
    redstone.tick();
    CHECK(name(6, 61, 13) == "moving_piston" && !redstone.movingBlocks().empty());
    CHECK(aabbCollides(level, Aabb{6.2, 61.2, 12.6, 6.8, 61.8, 12.9}) && !aabbCollides(level, Aabb{6.2, 61.2, 13.6, 6.8, 61.8, 13.9}));
    const NbtTag slides = redstone.movingToNbt();
    redstone.movingFromNbt(NbtTag::ofList({}));
    CHECK(redstone.movingBlocks().empty() && !aabbCollides(level, Aabb{6.2, 61.2, 12.6, 6.8, 61.8, 12.9}));
    redstone.movingFromNbt(slides);
    CHECK(redstone.movingBlocks().size() == slides.items.size() && aabbCollides(level, Aabb{6.2, 61.2, 12.6, 6.8, 61.8, 12.9}));
    redstone.landAll();
    CHECK(name(6, 61, 13) == "stone" && name(6, 61, 12) == "stone" && name(6, 61, 11) == "piston_head" && redstone.movingBlocks().empty());
    CHECK(redstone.use(7, 61, 10));
    ticks(3);
    // Quasi-connectivity: power beside the block above a piston drives it too.
    put(10, 61, 10, "piston[facing=south,extended=false]");
    put(11, 62, 10, "redstone_block");
    redstone.tick();
    CHECK(get(10, 61, 10, "extended") == "false");  // (nothing beside it changed: it does not know yet)
    put(10, 62, 10, "glass");
    ticks(3);
    CHECK(get(10, 61, 10, "extended") == "true");
    // Obsidian stops a piston; a torch in the way breaks.
    put(13, 61, 10, "piston[facing=south,extended=false]");
    put(13, 61, 11, "obsidian");
    put(14, 61, 10, "redstone_block");
    redstone.tick();
    CHECK(get(13, 61, 10, "extended") == "false");
    put(13, 61, 11, "torch");
    redstone.blockChanged(13, 61, 10);
    ticks(3);
    CHECK(get(13, 61, 10, "extended") == "true" && name(13, 61, 11) == "piston_head");
    // A comparator passes its back input on two ticks later; in subtract mode a full side input takes it all away.
    put(9, 61, 13, "redstone_lamp");
    put(8, 61, 13, "comparator[facing=west,mode=compare,powered=false]");
    put(7, 61, 13, "redstone_block");
    for (int i = 0; i < 3; ++i) redstone.tick();
    CHECK(get(8, 61, 13, "powered") == "true" && get(9, 61, 13, "lit") == "true");
    put(8, 61, 12, "redstone_block");
    CHECK(redstone.use(8, 61, 13) && get(8, 61, 13, "mode") == "subtract");
    for (int i = 0; i < 8; ++i) redstone.tick();
    CHECK(get(8, 61, 13, "powered") == "false" && get(9, 61, 13, "lit") == "false");
    // Tripwire: two hooks facing each other with string between attach; something in the string powers them.
    put(2, 61, 15, "tripwire_hook[facing=east,attached=false,powered=false]");
    for (int x = 3; x <= 5; ++x) put(x, 61, 15, "tripwire[attached=false,powered=false,disarmed=false]");
    put(6, 61, 15, "tripwire_hook[facing=west,attached=false,powered=false]");
    CHECK(get(2, 61, 15, "attached") == "true" && get(6, 61, 15, "attached") == "true" && get(4, 61, 15, "attached") == "true");
    plateInside = true;
    standing = {4.2, 61.0, 15.2, 4.8, 62.8, 15.8};
    redstone.tick();
    CHECK(get(2, 61, 15, "powered") == "true" && get(6, 61, 15, "powered") == "true");
    plateInside = false;
    for (int i = 0; i < 22; ++i) redstone.tick();  // (the string looks again every 10 ticks, the hook 10 after it)
    CHECK(get(2, 61, 15, "powered") == "false");
    // A note block: a right click moves its note on.
    put(12, 61, 13, "note_block[note=0,powered=false,instrument=harp]");
    CHECK(redstone.use(12, 61, 13) && get(12, 61, 13, "note") == "1");
}

// With the game's own per-state data: repeaters are set and locked, dust drives what it points into, whole nets settle, rails join and turn,
// and what leans on a block breaks with it.
void test_redstone_parity(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto support = BlockSupport::loadFromGameData(dataDir, blocks, error);
    CHECK(support != nullptr);
    if (!support) return;
    struct World {
        const BlockRegistry& blocks;
        Level level;
        int sets = 0, burnouts = 0;
        std::vector<std::pair<Aabb, bool>> on;
        std::unique_ptr<Redstone> redstone;
        World(const BlockRegistry& r, const std::shared_ptr<const BlockSupport>& support) : blocks(r) {
            level.putChunk({0, 0}, std::make_shared<Chunk>());
            for (int i = 0; i < 256; ++i) level.setBlock(i % 16, 60, i / 16, blocks.find("stone").value());
            Redstone::Host host;
            host.setBlock = [this](int x, int y, int z, Block b) { return set(x, y, z, b); };
            host.destroyBlock = [this](int x, int y, int z) { set(x, y, z, Block::Air); };
            host.sound = [this](const std::string& e, float, float, double, double, double) { burnouts += e == "block.redstone_torch.burnout"; };
            host.forEachEntity = [this](const std::function<void(const Aabb&, bool, bool)>& see) {
                for (const auto& [box, living] : on) see(box, living, false);
            };
            redstone = std::make_unique<Redstone>(level, host, 5);
            redstone->setSupport(support);
        }
        bool set(int x, int y, int z, Block b) {
            const Block old = level.block(x, y, z);
            if (!level.setBlock(x, y, z, b)) return false;
            ++sets;
            redstone->changed(x, y, z, old);
            return true;
        }
        void put(int x, int y, int z, const char* text) {
            const auto b = blocks.parse(text);
            CHECK(b.has_value());
            set(x, y, z, b.value_or(Block::Air));
        }
        std::string get(int x, int y, int z, const char* p) const { return std::string(blocks.get(level.block(x, y, z), p)); }
        void ticks(int n) {
            for (int i = 0; i < n; ++i) redstone->tick();
        }
    };
    {   // A repeater: each click one more tick, 4 and round to 1. A powered repeater in its side holds it as it is.
        World w(blocks, support);
        w.put(4, 61, 4, "repeater[facing=west,delay=1]");
        for (const char* d : {"2", "3", "4", "1", "2"}) CHECK(w.redstone->use(4, 61, 4) && w.get(4, 61, 4, "delay") == d);
        w.put(3, 61, 4, "redstone_block");
        w.ticks(3);
        CHECK(w.get(4, 61, 4, "powered") == "false");  // (delay 2: four ticks)
        w.ticks(2);
        CHECK(w.get(4, 61, 4, "powered") == "true");
        w.put(4, 61, 5, "repeater[facing=south,delay=1]");
        CHECK(w.get(4, 61, 4, "locked") == "false");
        w.put(4, 61, 6, "redstone_block");
        w.ticks(3);
        CHECK(w.get(4, 61, 4, "locked") == "true");
        w.put(3, 61, 4, "air");
        w.ticks(10);
        CHECK(w.get(4, 61, 4, "powered") == "true");  // (locked on)
        w.put(4, 61, 6, "air");
        w.ticks(10);
        CHECK(w.get(4, 61, 4, "locked") == "false" && w.get(4, 61, 4, "powered") == "false");
    }
    {   // Dust drives the block it points into: the lamp beyond lights, the torch on it goes out.
        World w(blocks, support);
        w.put(8, 61, 2, "stone");
        w.put(9, 61, 2, "redstone_lamp");
        w.put(8, 62, 2, "redstone_torch[lit=true]");
        for (int x = 1; x <= 7; ++x) w.put(x, 61, 2, "redstone_wire");
        w.put(0, 61, 2, "redstone_block");
        CHECK(w.get(7, 61, 2, "power") == "9" && w.get(9, 61, 2, "lit") == "true");
        w.ticks(3);
        CHECK(w.get(8, 62, 2, "lit") == "false");
        w.put(0, 61, 2, "air");
        CHECK(w.get(1, 61, 2, "power") == "0" && w.get(7, 61, 2, "power") == "0");
        w.ticks(5);
        CHECK(w.get(9, 61, 2, "lit") == "false" && w.get(8, 62, 2, "lit") == "true");
        // Dust alone is a cross; a click makes it a dot, another a cross.
        w.put(4, 61, 8, "redstone_wire[north=side,south=side,east=side,west=side]");
        CHECK(w.get(4, 61, 8, "north") == "side" && w.redstone->use(4, 61, 8) && w.get(4, 61, 8, "north") == "none" && w.redstone->use(4, 61, 8) && w.get(4, 61, 8, "west") == "side");
    }
    for (const bool sticky : {false, true}) {  // A piston breaks dust, torches and repeaters where they stand, and pushes stone; a sticky one brings the stone back.
        World w(blocks, support);
        w.put(4, 61, 4, sticky ? "sticky_piston[facing=east]" : "piston[facing=east]");
        w.put(5, 61, 4, "stone");
        w.put(6, 61, 4, "redstone_wire");
        w.put(3, 61, 4, "redstone_block");
        w.ticks(4);
        CHECK(blocks.type(w.level.block(6, 61, 4)).name == "stone" && blocks.isAir(w.level.block(7, 61, 4)));
        w.put(3, 61, 4, "air");
        w.ticks(4);
        CHECK(blocks.type(w.level.block(sticky ? 5 : 6, 61, 4)).name == "stone" && blocks.isAir(w.level.block(sticky ? 6 : 5, 61, 4)));
        for (const char* part : {"redstone_torch", "repeater[facing=north]", "comparator[facing=north]", "lever[face=floor]"}) {
            World v(blocks, support);
            v.put(4, 61, 4, "piston[facing=east]");
            v.put(5, 61, 4, part);
            v.put(4, 61, 5, "redstone_block");
            v.ticks(4);
            CHECK(blocks.type(v.level.block(5, 61, 4)).name == "piston_head" && blocks.isAir(v.level.block(6, 61, 4)));
        }
    }
    for (const int steps : {600, 0}) {  // Any order of changes leaves a net as it would be if it had been built just so: a piece at a time, or all at once.
        std::mt19937 rng(7);
        const char* const kinds[] = {"air", "stone", "glass", "redstone_wire", "redstone_wire", "redstone_wire", "redstone_wire", "redstone_block"};
        World w(blocks, support);
        w.redstone->wireSteps = steps;
        const auto differs = [&] {
            World fresh(blocks, support);
            const Block dust = blocks.find("redstone_wire").value();
            for (const bool wires : {false, true}) {
                for (int i = 0; i < 6 * 6 * 3; ++i) {
                    const int x = 2 + i % 6, y = 61 + i / 36, z = 2 + i / 6 % 6;
                    const Block b = w.level.block(x, y, z);
                    if ((blocks.type(b).name == "redstone_wire") == wires) fresh.set(x, y, z, wires ? dust : b);
                }
            }
            for (int i = 0; i < 6 * 6 * 3; ++i) {
                const int x = 2 + i % 6, y = 61 + i / 36, z = 2 + i / 6 % 6;
                if (w.get(x, y, z, "power") != fresh.get(x, y, z, "power")) return true;
            }
            return false;
        };
        int wrong = 0;
        for (int i = 0; i < 1500; ++i) {
            const int x = 2 + static_cast<int>(rng() % 6), y = 61 + static_cast<int>(rng() % 3), z = 2 + static_cast<int>(rng() % 6);
            const char* kind = kinds[rng() % 8];
            if (std::string_view(kind) == "redstone_wire" && (!support->sturdy(w.level.block(x, y - 1, z), 2) || blocks.type(w.level.block(x, y, z)).name == kind)) continue;
            w.put(x, y, z, kind);
            if (i % 10 == 0) wrong += differs() ? 1 : 0;
        }
        CHECK(wrong == 0);
    }
    {   // A torch that feeds itself burns out; a bulb turns over at each rising edge; a weighted plate counts, a stone one feels only the living.
        World w(blocks, support);
        w.put(4, 61, 4, "stone");
        w.put(5, 62, 4, "stone");
        w.put(4, 62, 4, "redstone_wire");
        w.put(5, 61, 4, "redstone_wall_torch[facing=east,lit=true]");
        w.ticks(60);
        CHECK(w.burnouts == 1 && w.get(5, 61, 4, "lit") == "false");
        w.put(10, 61, 4, "copper_bulb[lit=false,powered=false]");
        w.put(11, 61, 4, "redstone_block");
        CHECK(w.get(10, 61, 4, "lit") == "true");
        w.put(11, 61, 4, "air");
        CHECK(w.get(10, 61, 4, "lit") == "true" && w.get(10, 61, 4, "powered") == "false");
        w.put(11, 61, 4, "redstone_block");
        CHECK(w.get(10, 61, 4, "lit") == "false");
        w.put(2, 61, 10, "light_weighted_pressure_plate[power=0]");
        w.put(4, 61, 10, "stone_pressure_plate[powered=false]");
        for (int i = 0; i < 3; ++i) w.on.push_back({Aabb{2.3, 61.0, 10.3, 2.6, 61.3, 10.6}, false});
        w.on.push_back({Aabb{4.3, 61.0, 10.3, 4.6, 61.3, 10.6}, false});
        w.ticks(2);
        CHECK(w.get(2, 61, 10, "power") == "3" && w.get(4, 61, 10, "powered") == "false");
        w.on.back().second = true;
        w.ticks(1);
        CHECK(w.get(4, 61, 10, "powered") == "true");
        w.on.clear();
        w.ticks(22);
        CHECK(w.get(2, 61, 10, "power") == "0" && w.get(4, 61, 10, "powered") == "false");
    }
    {   // Rails: a bend, a slope, and a junction of three that power turns; powered rails carry on for eight more.
        World w(blocks, support);
        w.put(4, 61, 4, "rail[shape=north_south]");
        w.put(5, 61, 4, "rail[shape=north_south]");
        CHECK(w.get(4, 61, 4, "shape") == "east_west" && w.get(5, 61, 4, "shape") == "east_west");
        w.put(4, 61, 5, "rail[shape=north_south]");
        CHECK(w.get(4, 61, 4, "shape") == "south_east" && w.get(4, 61, 5, "shape") == "north_south");
        w.put(6, 61, 4, "stone");
        w.put(6, 62, 4, "rail[shape=north_south]");
        CHECK(w.get(5, 61, 4, "shape") == "ascending_east" && w.get(6, 62, 4, "shape") == "east_west");
        w.put(10, 61, 9, "rail[shape=north_south]");
        w.put(9, 61, 10, "rail[shape=east_west]");
        w.put(11, 61, 10, "rail[shape=east_west]");
        w.put(10, 61, 10, "rail[shape=north_south]");
        const std::string off = w.get(10, 61, 10, "shape");
        w.put(10, 61, 11, "redstone_block");
        const std::string on = w.get(10, 61, 10, "shape");
        CHECK(off != on && (off == "north_east" || off == "north_west") && (on == "north_east" || on == "north_west"));
        for (int x = 2; x <= 13; ++x) w.put(x, 61, 14, "powered_rail[shape=east_west,powered=false]");
        w.put(1, 61, 14, "redstone_block");
        CHECK(w.get(2, 61, 14, "powered") == "true" && w.get(10, 61, 14, "powered") == "true" && w.get(11, 61, 14, "powered") == "false");
        w.put(1, 61, 14, "air");
        CHECK(w.get(2, 61, 14, "powered") == "false" && w.get(10, 61, 14, "powered") == "false");
    }
    {   // What stands and what falls (every one of these stayed in the air).
        World w(blocks, support);
        const BlockSupport::Reader at = [&](int x, int y, int z) { return w.level.block(x, y, z); };
        const auto breaks = [&](const char* text, int bx, int by, int bz) {
            const Block b = blocks.parse(text).value_or(Block::Air);
            w.level.setBlock(4, 65, 4, b);
            const Block held = w.level.block(4 + bx, 65 + by, 4 + bz), stone = blocks.find("stone").value();
            w.level.setBlock(4 + bx, 65 + by, 4 + bz, stone);
            const bool stays = support->afterNeighborChange(b, 4, 65, 4, at) == b;
            w.level.setBlock(4 + bx, 65 + by, 4 + bz, held);
            const bool goes = blocks.isAir(support->afterNeighborChange(b, 4, 65, 4, at));
            w.level.setBlock(4, 65, 4, Block::Air);
            if (!stays || !goes) std::printf("  %s: stays %d goes %d\n", text, stays, goes);
            return stays && goes;
        };
        for (const char* t : {"repeater", "comparator", "redstone_wire", "rail[shape=north_south]", "powered_rail[shape=east_west]", "stone_pressure_plate", "torch", "redstone_torch", "white_carpet", "lantern[hanging=false]",
                              "lever[face=floor]", "oak_button[face=floor]", "oak_sign", "white_banner", "cake", "candle", "snow"}) {
            CHECK(breaks(t, 0, -1, 0));
        }
        for (const char* t : {"lantern[hanging=true]", "stone_button[face=ceiling]"}) CHECK(breaks(t, 0, 1, 0));
        for (const char* t : {"wall_torch[facing=east]", "ladder[facing=east]", "lever[face=wall,facing=east]", "tripwire_hook[facing=east]", "oak_wall_sign[facing=east]", "redstone_wall_torch[facing=east]"}) CHECK(breaks(t, -1, 0, 0));
        w.level.setBlock(4, 64, 4, blocks.find("stone").value());
        const Block slope = blocks.parse("rail[shape=ascending_east]").value();
        CHECK(blocks.isAir(support->afterNeighborChange(slope, 4, 65, 4, at)));  // (nothing under its high end)
        w.level.setBlock(5, 65, 4, blocks.find("stone").value());
        CHECK(support->afterNeighborChange(slope, 4, 65, 4, at) == slope);
    }
}

// Wolf armour takes the blow and wears; an axolotl kills a fish and rests, and plays dead; a skeleton horse trap springs; a cat's present, a hero's.
void test_mob_gaps(const BlockRegistry& blocks) {
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value(), water = blocks.find("water").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) {
            level.setBlock(x, 60, z, stone);
            for (int y = 80; y <= 86; ++y) level.setBlock(x, y, z, water);
        }
    }
    std::vector<std::string> gifts;
    int bolts = 0, helped = 0;
    MobsHost host;
    host.dropLoot = [&](const std::string& table, double, double, double) { gifts.push_back(table); };
    host.trapBolt = [&](double, double, double) { ++bolts; };
    host.axolotlHelped = [&] { ++helped; };
    MobTick in;
    in.level = &level;
    in.player = {8.5, 61.0, 8.5};
    in.playerEyeY = 62.62;
    in.difficulty = 2;
    in.spawnMobs = in.spawnMonsters = false;

    Mobs pets(host, 21);
    const Mob* made = pets.spawn("wolf", 4.5, 61.0, 4.5, true);
    CHECK(made != nullptr);
    if (made == nullptr) return;
    const int iw = made->id;
    Mob* wolf = pets.find(iw);
    wolf->tamed = wolf->sitting = true;
    wolf->health = 40.0f;
    CHECK(pets.interact(iw, "wolf_armor", false) == 1 && !pets.find(iw)->body.isEmpty());
    const int whole = pets.find(iw)->body.maxDamage();
    CHECK(pets.hurt(iw, 9.5f, 5.5, 4.5, 0.0f, false, false, 0));
    CHECK(pets.find(iw)->health == 40.0f && pets.find(iw)->body.damage == 10);
    CHECK(pets.interact(iw, "armadillo_scute", false) == 1 && pets.find(iw)->body.damage == std::max(0, 10 - whole / 8));
    CHECK(pets.interact(iw, "blue_dye", false) == 1 && pets.find(iw)->collar == 11);
    pets.find(iw)->invulnerable = 0;
    (void)pets.hurt(iw, 500.0f, 5.5, 4.5, 0.0f, false, false, 0);
    CHECK(pets.find(iw)->health == 40.0f && pets.find(iw)->body.isEmpty());  // (it breaks, and has still taken that blow)

    for (int i = 0; i < 40; ++i) {
        if (Mob* cat = pets.spawn("cat", 8.5, 61.0, 6.5, true)) cat->tamed = true;
    }
    pets.morningGifts(*in.level);
    CHECK(gifts.empty());  // (none of them lay on the bed)
    for (Mob& m : pets.mobs()) m.bedTicks = std::string_view(m.species->id) == "cat" ? 100 : 0;
    pets.morningGifts(*in.level);
    std::printf("  presents: %d of 40 cats\n", static_cast<int>(gifts.size()));
    CHECK(gifts.size() >= 18 && gifts.size() <= 38 && gifts[0] == "gameplay/cat_morning_gift");

    Mobs village(host, 22);
    gifts.clear();
    CHECK(village.spawn("villager", 8.5, 61.0, 5.5, true) != nullptr);
    in.playerHero = true;
    in.dayTime = 3000;
    for (int t = 0; t < 900; ++t) village.tick(in);
    CHECK(gifts.size() == 1 && gifts[0] == "gameplay/hero_of_the_village/unemployed_gift");
    in.playerHero = false;

    Mobs trap(host, 23);
    if (Mob* horse = trap.spawn("skeleton_horse", 8.5, 61.0, 14.5, true)) horse->trap = true;
    in.playerPushable = true;
    trap.tick(in);
    int horses = 0, riders = 0;
    for (const Mob& m : trap.mobs()) {
        horses += std::string_view(m.species->id) == "skeleton_horse" && m.horseTamed && !m.trap && m.passenger != 0 ? 1 : 0;
        riders += std::string_view(m.species->id) == "skeleton" && m.vehicle != 0 && !m.armor[0].empty() ? 1 : 0;
    }
    CHECK(bolts == 1 && horses == 4 && riders == 4);
    in.playerPushable = false;

    Mobs sea(host, 24);
    const Mob* axolotl = sea.spawn("axolotl", 8.5, 83.0, 8.5, true);
    CHECK(axolotl != nullptr && sea.spawn("cod", 10.5, 83.0, 8.5, true) != nullptr);
    if (axolotl == nullptr) return;
    const int ia = axolotl->id;
    in.player = {8.5, 83.0, 12.5};
    int fish = 1;
    for (int t = 0; t < 1200 && fish > 0; ++t) {
        sea.tick(in);
        fish = 0;
        for (const Mob& m : sea.mobs()) fish += std::string_view(m.species->id) == "cod" && !m.dead() ? 1 : 0;
    }
    for (int t = 0; t < 3; ++t) sea.tick(in);
    std::printf("  axolotl: %d fish left, hunts again in %d\n", fish, sea.find(ia)->huntWait);
    CHECK(fish == 0 && sea.find(ia)->huntWait > 2300 && helped == 0);
    int dead = 0;
    for (int t = 0; t < 200 && !sea.find(ia)->inWater; ++t) sea.tick(in);  // (it plays dead in water only, and may have leapt out after the fish)
    for (int i = 0; i < 60 && dead == 0; ++i) {
        sea.find(ia)->health = 14.0f;
        sea.find(ia)->invulnerable = 0;
        (void)sea.hurt(ia, 3.0f, 8.5, 7.5, 0.0f, true);
        dead = sea.find(ia)->playDead;
    }
    CHECK(dead == 200 && sea.find(ia)->effects.level("regeneration") >= 0);

    // Shears take a bogged's mushrooms once; a squid that is hit squirts ink; a hurt witch drinks for 32 ticks and is the better for it; a
    // ravager stopped by a shield is stunned for 40 ticks, then roars, which hurts and throws the player.
    int ink = 0, flung = 0;
    float roared = 0.0f;
    host.mobParticles = [&](const char* type, const Mob&, int count) { ink += std::string_view(type) == "squid_ink" ? count : 0; };
    host.flingPlayer = [&](double, double dy, double) { flung += dy > 0.0 ? 1 : 0; };
    host.hurtPlayer = [&](float amount, double, double, float) { roared += amount; };
    in.player = {8.5, 61.0, 8.5};
    Mobs last(host, 25);
    const auto idOf = [&](const char* id, double x, double y, double z) {
        const Mob* m = last.spawn(id, x, y, z, true);
        CHECK(m != nullptr);
        return m == nullptr ? -1 : m->id;
    };
    gifts.clear();
    const int bogged = idOf("bogged", 2.5, 61.0, 2.5);
    CHECK(last.interact(bogged, "shears", false) == 3 && last.interact(bogged, "shears", false) != 3 && gifts.size() == 1 && gifts[0] == "shearing/bogged");
    CHECK(last.hurt(idOf("squid", 8.5, 83.0, 8.5), 1.0f, 5.5, 8.5, 0.0f, true) && ink == 30);
    last.clear();
    const int iWitch = idOf("witch", 3.5, 61.0, 3.5);
    last.find(iWitch)->health = 10.0f;
    int drinks = 0;
    for (int t = 0; t < 600 && last.find(iWitch)->health <= 10.0f; ++t) {
        last.tick(in);
        drinks += last.find(iWitch)->mainHand == "potion" ? 1 : 0;
    }
    std::printf("  witch: health %g after %d ticks of drinking\n", static_cast<double>(last.find(iWitch)->health), drinks);
    CHECK(last.find(iWitch)->health > 10.0f && drinks >= 31 && last.find(iWitch)->mainHand.empty());
    last.clear();
    const int iRavager = idOf("ravager", 6.0, 61.0, 8.5);
    in.playerTargetable = true;
    for (int i = 0; i < 100 && last.find(iRavager)->stunned == 0; ++i) last.blockedByShield(iRavager);
    CHECK(last.find(iRavager)->stunned == 40);
    flung = 0;
    roared = 0.0f;
    const double stoodAt = last.find(iRavager)->x;
    for (int t = 0; t < 40; ++t) last.tick(in);
    CHECK(last.find(iRavager)->roaring == 20 && std::abs(last.find(iRavager)->x - stoodAt) < 0.5 && roared == 0.0f);
    for (int t = 0; t < 10; ++t) last.tick(in);
    CHECK(flung == 1 && roared == 6.0f);
    in.playerTargetable = false;

    ItemStack helmet(itemRegistry().find("iron_helmet").value(), 1);
    CHECK(armorTrim(helmet).empty());
    helmet.components = "{trim:{material:\"minecraft:gold\",pattern:\"minecraft:coast\"}}";
    const std::string snbt = armorTrim(helmet);
    helmet.components = "[trim={material:\"minecraft:gold\",pattern:\"minecraft:coast\"}]";
    std::printf("  trim: '%s' '%s'\n", snbt.c_str(), armorTrim(helmet).c_str());
    CHECK(snbt == "coast/gold" || armorTrim(helmet) == "coast/gold");
}

int runRedstoneScript(const char* script, const char* output, const std::filesystem::path& dataDir, const BlockRegistry& blocks);  // (redstone_script.cpp)

// The short ways of collision against the long ones, bit for bit: a whole block's collide against any shape's, and collideAabb (which passes most blocks
// over by their place) against every block round about asked in turn.
void test_collision_shortcuts(const BlockRegistry& blocks) {
    // (the table of whole cubes these tests use has no fence that sticks out of its block, nor stairs)
    installCollisionShapes(CollisionShapes::makeFromBoxes(blocks, {{*blocks.find("oak_fence"), {{0.375, 0.0, 0.375, 0.625, 1.5, 0.625}}},
                                                                   {*blocks.find("oak_stairs"), {{0.0, 0.0, 0.0, 1.0, 0.5, 1.0}, {0.0, 0.5, 0.0, 1.0, 1.0, 0.5}}},
                                                                   {*blocks.find("stone_slab"), {{0.0, 0.0, 0.0, 1.0, 0.5, 1.0}}}}));
    const CollisionShapes& shapes = collisionShapes();
    const VoxelShape cube = shapes.unitCube();
    std::mt19937 random(7);
    const auto pick = [&](int n) { return static_cast<int>(random() % static_cast<unsigned>(n)); };
    const auto near = [&] { return pick(33) / 16.0 - 0.5 + (pick(3) - 1) * (pick(2) ? 1.0e-7 : pick(2) ? 5.0e-8 : 0.0); };  // (often right at an edge)
    int wrong = 0;
    for (int i = 0; i < 200000; ++i) {
        const int bx = pick(3) - 1, by = pick(3) - 1, bz = pick(3) - 1;
        const double x = near(), y = near(), z = near();
        const Aabb box{x, y, z, x + 0.6, y + pick(4) * 0.5 + 0.3, z + 0.6};
        const double d = pick(9) == 0 ? 0.0 : (pick(65) - 32) / 16.0 + (pick(3) - 1) * 1.0e-7;
        for (int axis = 0; axis < 3; ++axis) {
            if (cube.collide(axis, box, d, bx, by, bz) != cube.collideCells(axis, box, d, bx, by, bz)) ++wrong;
        }
    }
    CHECK(wrong == 0);

    Level level;
    const auto chunk = std::make_shared<Chunk>();
    SectionBuilder section;
    const Block kinds[] = {*blocks.find("stone"), *blocks.find("oak_fence"), *blocks.find("oak_stairs"), *blocks.find("stone_slab"), *blocks.find("short_grass")};
    for (int i = 0; i < 900; ++i) section.set(pick(16), pick(16), pick(16), kinds[pick(5)]);
    chunk->sections[static_cast<std::size_t>(sectionOf(64))] = section.build();
    SectionBuilder without;  // the section above has no fence: nothing in it sticks out of its block (CollisionShapes::anyLarge)
    for (int i = 0; i < 900; ++i) without.set(pick(16), pick(16), pick(16), kinds[pick(4) == 0 ? 0 : 2 + pick(3)]);
    chunk->sections[static_cast<std::size_t>(sectionOf(80))] = without.build();
    level.putChunk({0, 0}, chunk);  // (its neighbours are not loaded: solid)
    wrong = 0;
    for (int i = 0; i < 8000; ++i) {
        const double x = 0.4 + pick(250) / 16.0 * 0.97, y = 63.0 + pick(540) / 16.0, z = 0.4 + pick(250) / 16.0 * 0.97;
        const Aabb box{x - 0.3, y, z - 0.3, x + 0.3, y + 1.8, z + 0.3};
        const double want[3] = {(pick(33) - 16) / 16.0, (pick(33) - 16) / 16.0, (pick(33) - 16) / 16.0};
        const Aabb way = box.expandedTowards(want[0], want[1], want[2]);
        struct Hit {
            VoxelShape shape;
            int x, y, z;
        };
        std::vector<Hit> hits;
        for (int bz = static_cast<int>(std::floor(way.minZ)) - 2; bz <= way.maxZ + 2; ++bz) {
            for (int by = static_cast<int>(std::floor(way.minY)) - 2; by <= way.maxY + 2; ++by) {
                for (int bx = static_cast<int>(std::floor(way.minX)) - 2; bx <= way.maxX + 2; ++bx) {
                    const VoxelShape s = level.isLoaded(bx, bz) ? shapes.shape(level.block(bx, by, bz)) : cube;
                    if (!s.empty() && s.intersects(way, bx, by, bz)) hits.push_back({s, bx, by, bz});
                }
            }
        }
        std::array<double, 3> allowed{};
        const bool zFirst = std::abs(want[0]) < std::abs(want[2]);
        for (const int axis : {1, zFirst ? 2 : 0, zFirst ? 0 : 2}) {
            double d = want[axis];
            const Aabb moved = box.moved(allowed[0], allowed[1], allowed[2]);
            for (const Hit& h : hits) {
                if (std::abs(d) < 1.0e-7) d = 0.0;
                else d = h.shape.collideCells(axis, moved, d, h.x, h.y, h.z);
            }
            allowed[static_cast<std::size_t>(axis)] = d;
        }
        if (collideAabb(level, box, want[0], want[1], want[2]) != allowed) ++wrong;
    }
    CHECK(wrong == 0);
    CHECK(shapes.anyLarge(*chunk->sections[static_cast<std::size_t>(sectionOf(64))]) && !shapes.anyLarge(*chunk->sections[static_cast<std::size_t>(sectionOf(80))]));
    installCollisionShapes(nullptr);
}

int main() {
    const auto assets = locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("world rule tests skipped: no game data found\n");
        return 0;
    }
    const std::filesystem::path dataDir = assets.location->root.parent_path();
    std::string error;
    const std::filesystem::path cache = std::filesystem::temp_directory_path() / "falcon_world_tests_cache";
    const auto blocks = BlockRegistry::loadFromGameData(dataDir, cache, error);
    if (!blocks) {
        std::printf("world rule tests skipped: %s\n", error.c_str());
        return 0;
    }
    const auto items = ItemRegistry::loadFromGameData(dataDir, cache, blocks.get(), error);
    if (!items) {
        std::printf("world rule tests skipped: %s\n", error.c_str());
        return 0;
    }
    installBlockRegistry(blocks);
    installItemRegistry(items);
    if (const char* script = std::getenv("FALCON_REDSTONE_SCRIPT")) return runRedstoneScript(script, std::getenv("FALCON_REDSTONE_OUT"), dataDir, *blocks);
    test_mining_real(dataDir, *blocks, *items);
    test_collision_shortcuts(*blocks);
    test_entity_loot_sequences(dataDir, *blocks);
    test_block_physics_real(dataDir, *blocks);
    test_commands_real(dataDir, *blocks);
    test_redstone_real(*blocks);
    test_redstone_parity(dataDir, *blocks);
    test_rails_real(*blocks);
    test_farmer_real(*blocks);
    test_trader_llama_real(*blocks);
    test_bee_path_and_hive(*blocks);
    test_mob_push_real(*blocks);
    test_mob_hunting(*blocks);
    test_mob_gaps(*blocks);
    test_silverfish_hurt_wakes_friends(*blocks);
    test_silverfish_merges_into_stone(*blocks);
    test_silverfish_with_target_does_not_merge(*blocks);
    test_silverfish_poison_wakes_friends(*blocks);
    test_silverfish_wither_does_not_wake_friends(*blocks);
    test_frosted_ice_melt_rule();
    test_run_merge(*blocks);
    g_failures += testFrameComparator(*blocks);
    g_failures += testPortals(*blocks);
    g_failures += testGameWorlds(*blocks);
    g_failures += testClientPiston(*blocks);
    g_failures += testStructureLoot(dataDir, cache, *blocks);
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All world rule tests passed\n";
    return 0;
}
