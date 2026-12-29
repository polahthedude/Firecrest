// Structures as the game session makes them (the game's own data): every container a structure sets down has its loot, and the strongholds
// are found from where the player starts.
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/old_names.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <tuple>

using namespace falcon;

int testStructureLoot(const std::filesystem::path& dataDir, const std::filesystem::path& cacheDir, const BlockRegistry& blocks) {
    int failures = 0;
    const auto check = [&](bool ok, const char* what, const char* name) {
        if (ok) return;
        std::fprintf(stderr, "%s: %s: %s\n", __FILE__, name, what);
        ++failures;
    };
    std::string error;
    auto generator = worldgen::OverworldGenerator::create(dataDir, blocks, 12345, error);
    auto pipeline = generator ? WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error) : nullptr;
    if (!pipeline) {
        std::printf("  structures skipped: %s\n", error.c_str());
        return 0;
    }
    {   // a chunk drawn before it is finished: only from terrain that is there already
        worldgen::ChunkExtras extras;
        (void)pipeline->generate(40, 40, extras);
        const auto draft = pipeline->draft(42, 38);  // (the corner of the terrain that chunk needed)
        const auto terrain = pipeline->terrain(42, 38);
        bool same = draft != nullptr;
        for (int y = kMinY; same && y < kMaxY; ++y) {
            for (int i = 0; same && i < 256; ++i) same = draft->at(i & 15, y, i >> 4) == terrain->at(i & 15, y, i >> 4);
        }
        check(same && draft->biomes && draft->light, "is not the terrain", "draft");
        check(pipeline->draft(46, 40) == nullptr, "made a terrain nobody has", "draft");
    }
    {   // what the caches put away in a file and get back wrong is made anew (it ended the thread that makes chunks, 2026-12-29)
        const auto env = [](const char* name, const char* value) {
#ifdef _WIN32
            _putenv_s(name, value);
#else
            if (*value) setenv(name, value, 1);
            else unsetenv(name);
#endif
        };
        const auto whole = WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error);
        const std::filesystem::path dir = cacheDir / "spill";
        env("FALCON_LOW_MEM", "1"), env("FALCON_TERRAIN_CAP", "12"), env("FALCON_RUN_CAP", "10");
        const auto small = WorldPipeline::create(*generator, blocks, dataDir, dir, 12345, error);
        env("FALCON_LOW_MEM", ""), env("FALCON_TERRAIN_CAP", ""), env("FALCON_RUN_CAP", "");
        worldgen::ChunkExtras extras;
        int differ = 0, bytes = 0;
        for (int round = 0; round < 2; ++round) {
            for (int i = 0; i < 16; ++i) {
                const auto a = whole->generate(i % 4, i / 4, extras), b = small->generate(i % 4, i / 4, extras);
                for (int y = kMinY; y < kMaxY; ++y)
                    for (int c = 0; c < 256; ++c) differ += a->at(c & 15, y, c >> 4) != b->at(c & 15, y, c >> 4);
            }
            if (round == 1) break;
            for (const auto& file : std::filesystem::directory_iterator(dir)) {
                if (file.path().extension() != ".bin") continue;
                const auto size = static_cast<long>(std::filesystem::file_size(file.path()));
                if (std::FILE* f = std::fopen(file.path().string().c_str(), "r+b")) {
                    const std::string junk(static_cast<std::size_t>(size), '\xff');  // (the count of a list: 4,294,967,295)
                    bytes += static_cast<int>(std::fwrite(junk.data(), 1, junk.size(), f));
                    std::fclose(f);
                }
            }
        }
        check(bytes > 100000, "nothing was put away", "spill");
        check(differ == 0, "a chunk came back different", "spill");
    }
    {   // the runs see what the ones before them put there, and a chunk is the same whichever way the world was walked; a world from before that has its own
        int differ = 0, older = 0, across = 0;
        const auto there = WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error);
        const auto back = WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error);
        const auto old = WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error, false);
        std::map<std::pair<int, int>, std::shared_ptr<Chunk>> made;
        worldgen::ChunkExtras extras;
        constexpr int kSide = 7;
        for (int i = 0; i < kSide * kSide; ++i) made[{i % kSide - 3, i / kSide - 3}] = there->generate(i % kSide - 3, i / kSide - 3, extras);
        for (int i = kSide * kSide - 1; i >= 0; --i) {
            const int cx = i / kSide - 3, cz = i % kSide - 3;
            const auto again = back->generate(cx, cz, extras), before = old->generate(cx, cz, extras);
            for (int y = kMinY; y < kMaxY; ++y) {
                for (int k = 0; k < 256; ++k) {
                    const Block b = made[{cx, cz}]->at(k & 15, y, k >> 4);
                    differ += again->at(k & 15, y, k >> 4) != b, older += before->at(k & 15, y, k >> 4) != b;
                }
            }
        }
        for (int cx = -4; cx < 4; ++cx) {
            for (int cz = -4; cz < 4; ++cz) {
                int seen = 0;
                for (int i = 0; i < 9; ++i) {
                    const int x = cx + i % 3 - 1, z = cz + i / 3 - 1;
                    if (i == 4) continue;
                    if (runSees(cx, cz, x, z) && runSees(x, z, cx, cz)) ++across;  // (two that wait for each other)
                    seen += runSees(cx, cz, x, z) || runSees(x, z, cx, cz) ? 1 : 0;
                }
                across += seen != (runTurn(cx, cz) == 1 || runTurn(cx, cz) == 2 ? 4 : 8);
            }
        }
        std::printf("  features seeing their neighbours: %d blocks differ by the way walked, %d from an older world's\n", differ, older);
        check(differ == 0, "a chunk depends on the way", "neighbours");
        check(older > 0, "the same as in an older world", "neighbours");
        check(across == 0, "the order of the runs", "neighbours");
    }
    // (the tag an eye of ender looks for first: from the middle of the world, where every ring is farther than a structure start is looked up)
    for (const char* name : {"#minecraft:eye_of_ender_located", "#minecraft:village", "minecraft:shipwreck", "minecraft:buried_treasure", "minecraft:trail_ruins"}) {
        const auto found = pipeline->locate(pipeline->structures().structuresNamed(name), 0, 64, 0);
        check(found.has_value(), "not found from 0, 0", name);
        if (!found) continue;
        std::map<std::string, int> tables;
        int buried = 0;  // suspicious blocks with a table: a processor picks them after the template's blocks are listed
        int chests = 0, bare = 0;
        for (int cz = (found->z >> 4) - 4; cz <= (found->z >> 4) + 4; ++cz) {
            for (int cx = (found->x >> 4) - 4; cx <= (found->x >> 4) + 4; ++cx) {
                worldgen::ChunkExtras extras;
                const auto chunk = pipeline->generate(cx, cz, extras);
                std::set<std::tuple<int, int, int>> with;
                for (const auto& l : extras.loot) {
                    if (l.entity) continue;
                    with.insert({l.x, l.y, l.z});
                    buried += l.table.rfind("archaeology:archaeology/trail_ruins", 0) == 0 && blocks.type(chunk->at(l.x & 15, l.y, l.z & 15)).name == "suspicious_gravel" ? 1 : 0;
                    if (blocks.type(chunk->at(l.x & 15, l.y, l.z & 15)).name == "chest") ++tables[l.table];
                }
                for (int y = kMinY; y < kMaxY; ++y) {
                    for (int i = 0; i < 256; ++i) {
                        if (blocks.type(chunk->at(i & 15, y, i >> 4)).name != "chest") continue;
                        ++chests;
                        bare += with.count({cx * 16 + (i & 15), y, cz * 16 + (i >> 4)}) == 0 ? 1 : 0;
                    }
                }
            }
        }
        if (std::string(name) == "minecraft:trail_ruins") {
            check(buried > 0, "no suspicious gravel with its loot", name);
            continue;
        }
        const std::string own = name[0] != '#' ? std::string("chests/") + (name + 10) : std::string(name) == "#minecraft:village" ? "chests/village/" : "chests/stronghold_";
        const auto first = tables.lower_bound(own);
        check(first != tables.end() && first->first.rfind(own, 0) == 0, "no chest with its loot", name);
        check(bare == 0, "a chest without loot", name);
        std::printf("  %s at %d, %d: %d chests, %d without loot\n", name, found->x, found->z, chests, bare);
    }
    // Only the rings' nearest draws have their biomes searched: the same stronghold as the nearest of all 128.
    GeneratorStructureContext context(*generator);
    // (the hashes below are of runs that do not see each other, a world's from before 0.26.0; falcon_worldgen_digest has both)
    const auto plain = WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error, false);
    {  // Finished chunks (terrain, features, structures), hashed: speedups must not change them. If a change is meant to change the world, check it
       // some other way, then put the new hash here.
        std::uint64_t h = 1469598103934665603ull;
        int cut = 0;  // leaves with a log right above and below: trunks cut through
        int amethyst = 0, budding = blocks.findBlock("budding_amethyst").value_or(-1);
        for (int cz = 40; cz < 50; ++cz) {
            for (int cx = -30; cx < -20; ++cx) {
                worldgen::ChunkExtras extras;
                const auto chunk = plain->generate(cx, cz, extras);
                const auto is = [&](int i, int y, const char* end) { return blocks.type(chunk->at(i & 15, y, i >> 4)).name.ends_with(end); };
                for (int y = kMinY; y < kMaxY; ++y)
                    for (int i = 0; i < 256; ++i) {
                        const Block b = chunk->at(i & 15, y, i >> 4);
                        if (y > 40 && y < kMaxY - 1 && is(i, y, "_leaves") && is(i, y - 1, "_log") && is(i, y + 1, "_log")) ++cut;
                        h = (h ^ static_cast<std::uint64_t>(b)) * 1099511628211ull;
                        amethyst += static_cast<int>(blocks.state(b).block) == budding;
                    }
            }
        }
        std::printf("  100 finished chunks hash to %016llx, %d budding amethyst, %d trunks cut by leaves\n", static_cast<unsigned long long>(h), amethyst, cut);
        check(amethyst > 0 && h == 0x9cee3243682a9a0bull, "the blocks are not as before", "100 finished chunks");
    }
    {  // structure files of older versions: their blocks, signs, banners and items by today's names
        check(currentBlockText("chain[axis=y]") == "iron_chain[axis=y]" && currentBlockText("grass") == "short_grass" && currentBlockText("grass_block[snowy=false]") == "grass_block[snowy=false]" &&
                  currentBlockText("cauldron[level=3]") == "water_cauldron[level=3]" && currentBlockText("cauldron[level=0]") == "cauldron[level=0]",
              "an old block has not today's name", "old block names");
        NbtTag old = *parseSnbt("{Text1:'{\"text\":\"Hi\"}',Text2:'',Color:\"red\",Patterns:[{Pattern:\"mr\",Color:9}],Items:[{Slot:0b,id:\"minecraft:stick\",Count:3b}]}");
        upgradeBlockEntity(old);
        const NbtTag* front = old.get("front_text");
        check(front != nullptr && front->get("messages")->items.size() == 4 && front->getString("color") == "red" && old.get("Text1") == nullptr &&
                  old.get("patterns")->items.at(0).getString("pattern") == "minecraft:rhombus" && old.get("patterns")->items.at(0).getString("color") == "cyan" &&
                  old.get("Items")->items.at(0).getInt("count") == 3,
              "an old sign, banner or chest is not read", "old block entities");
        const NbtTag merged = mergedNbt(*parseSnbt("{a:{b:1,c:2},d:3}"), *parseSnbt("{\"a\":{\"b\":4},\"e\":{\"id\":\"minecraft:husk\"}}"));
        check(merged.get("a")->getInt("b") == 4 && merged.get("a")->getInt("c") == 2 && merged.getInt("d") == 3 && merged.get("e")->getString("id") == "minecraft:husk",
              "a structure rule's data is not put over the file's", "block entity data over another");
    }
    // Two mineshafts over one chunk: the order the game saved them in (seed 12345, chunks 206,-138 and -3,12 and 66,48).
    check(startOrder({{201, -138}, {204, -139}}) == std::vector<std::size_t>{0, 1} && startOrder({{204, -139}, {201, -138}}) == std::vector<std::size_t>{1, 0} &&
              startOrder({{-3, 10}, {-1, 14}}) == std::vector<std::size_t>{1, 0} && startOrder({{65, 49}, {69, 47}}) == std::vector<std::size_t>{0, 1},
          "not in the game's order", "structure starts");
    {  // Chunks with their own features alone that are the same as the game's, block for block (26.4.1, tools/worldgen_truth/world.py): a bamboo jungle, mineshafts
       // that cross, clay pools and moss. A new hash needs that comparison again (Falcon --compare-reference).
        std::uint64_t h = 1469598103934665603ull;
        for (const auto& [cx, cz] : {std::pair{-97, 25}, std::pair{-88, 22}, std::pair{66, 48}, std::pair{206, -138}, std::pair{-9, 12}, std::pair{3, 6}}) {
            const auto chunk = plain->featuresAlone(cx, cz);
            for (int y = kMinY; y < kMaxY; ++y)
                for (int i = 0; i < 256; ++i) h = (h ^ static_cast<std::uint64_t>(chunk->at(i & 15, y, i >> 4))) * 1099511628211ull;
        }
        std::printf("  6 chunks with their features alone hash to %016llx\n", static_cast<unsigned long long>(h));
        check(h == 0xb05e750b0fccc927ull, "the blocks are not the game's", "6 chunks with their features alone");
        h = 1469598103934665603ull;  // the Ice Caves, the same way: crevasses, icicles, crystals, ores
        for (const auto& [cx, cz] : {std::pair{42, 42}, std::pair{45, 45}, std::pair{48, 48}}) {
            const auto chunk = plain->featuresAlone(cx, cz);
            for (int y = kMinY; y < kMaxY; ++y)
                for (int i = 0; i < 256; ++i) h = (h ^ static_cast<std::uint64_t>(chunk->at(i & 15, y, i >> 4))) * 1099511628211ull;
        }
        std::printf("  3 Ice Caves chunks hash to %016llx\n", static_cast<unsigned long long>(h));
        check(h == 0x3186502977e3d087ull, "the blocks are not the game's", "3 Ice Caves chunks");
        h = 1469598103934665603ull;  // the pale garden and a grove beside it, the same way: moss carpets up the trunks, emeralds
        for (const auto& [cx, cz] : {std::pair{6, -38}, std::pair{12, -38}, std::pair{12, -29}, std::pair{24, -26}}) {
            const auto chunk = plain->featuresAlone(cx, cz);
            for (int y = kMinY; y < kMaxY; ++y)
                for (int i = 0; i < 256; ++i) h = (h ^ static_cast<std::uint64_t>(chunk->at(i & 15, y, i >> 4))) * 1099511628211ull;
        }
        std::printf("  4 pale garden chunks hash to %016llx\n", static_cast<unsigned long long>(h));
        check(h == 0xbdf6f88d11838eb4ull, "the blocks are not the game's", "4 pale garden chunks");
    }
    if (const auto hut = pipeline->locate(pipeline->structures().structuresNamed("minecraft:swamp_hut"), 0, 64, 0)) {  // a swamp hut's witch and her cat
        std::set<std::string> who;
        for (int cz = (hut->z >> 4) - 1; cz <= (hut->z >> 4) + 1; ++cz) {
            for (int cx = (hut->x >> 4) - 1; cx <= (hut->x >> 4) + 1; ++cx) {
                worldgen::ChunkExtras extras;
                (void)plain->generate(cx, cz, extras);
                for (const auto& l : extras.loot) {
                    if (l.entity) who.insert(l.entity->getString("id"));
                }
            }
        }
        check(who.count("minecraft:witch") == 1 && who.count("minecraft:cat") == 1, "no witch or no cat", "swamp hut");
    }
    if (const auto city = pipeline->locate(pipeline->structures().structuresNamed("minecraft:ancient_city"), 0, 64, 0)) {  // the same for the deep dark: the sculk patches
        std::uint64_t h = 1469598103934665603ull;
        int sculk = 0;
        for (int cz = (city->z >> 4) - 3; cz <= (city->z >> 4) + 3; ++cz) {
            for (int cx = (city->x >> 4) - 3; cx <= (city->x >> 4) + 3; ++cx) {
                worldgen::ChunkExtras extras;
                const auto chunk = plain->generate(cx, cz, extras);
                for (int y = kMinY; y < 0; ++y) {
                    for (int i = 0; i < 256; ++i) {
                        const Block b = chunk->at(i & 15, y, i >> 4);
                        h = (h ^ static_cast<std::uint64_t>(b)) * 1099511628211ull;
                        sculk += blocks.type(b).name.starts_with("sculk");
                    }
                }
            }
        }
        std::printf("  49 chunks round the ancient city at %d, %d hash to %016llx, %d sculk blocks\n", city->x, city->z, static_cast<unsigned long long>(h), sculk);
        check(sculk > 1000 && h == 0x7ccd57c0fa734500ull, "the deep dark is not as before", "49 chunks");
    }
    if (const auto support = BlockSupport::loadFromGameData(dataDir, blocks, error)) {  // a mangrove starts only where its propagule would stand
        const auto block = [&](const char* name) { return blocks.find(name).value(); };
        {  // a young pitcher crop is one block, and stays when the one beside it changes; a grown one needs its upper half
            const Block crop = block("pitcher_crop"), soil = block("farmland");
            const auto at = [&](int, int y, int) { return y < 60 ? soil : Block::Air; };
            check(!support->isLowerHalf(crop) && support->afterNeighborChange(crop, 0, 60, 0, at) == crop, "a young one goes", "pitcher crop");
            const Block grown = blocks.with(crop, "age", "3");
            check(support->isLowerHalf(grown) && support->afterNeighborChange(grown, 0, 60, 0, at) != grown, "half a grown one stays", "pitcher crop");
        }
        const Block planted = block("mangrove_propagule"), hanging = blocks.with(planted, "hanging", "true");
        const auto on = [&](Block p, Block neighbour) { return support->canSurvive(p, 0, 70, 0, [&](int, int, int) { return neighbour; }); };
        check(on(planted, block("mud")) && on(planted, block("clay")) && !on(planted, block("water")) && !on(planted, block("mangrove_leaves")), "on the wrong soil",
              "mangrove_propagule");
        check(on(hanging, block("mangrove_leaves")) && !on(hanging, block("mud")), "not under its leaves", "hanging mangrove_propagule");
    }
    {  // A swamp's plants stand where they may: lily pads on water or ice, no mushrooms on grass under the open sky.
        const auto hut = pipeline->locate(pipeline->structures().structuresNamed("minecraft:swamp_hut"), 0, 64, 0);
        check(hut.has_value(), "not found from 0, 0", "swamp_hut");
        int pads = 0, floating = 0, onGrass = 0;
        for (int cz = hut ? (hut->z >> 4) - 4 : 1; hut && cz <= (hut->z >> 4) + 4; ++cz) {
            for (int cx = (hut->x >> 4) - 4; cx <= (hut->x >> 4) + 4; ++cx) {
                worldgen::ChunkExtras extras;
                const auto chunk = pipeline->generate(cx, cz, extras);
                const auto open = [&](int i, int y) {  // nothing but air over it
                    while (++y < kMaxY) {
                        if (!blocks.isAir(chunk->at(i & 15, y, i >> 4))) return false;
                    }
                    return true;
                };
                for (int y = kMinY + 1; y < kMaxY; ++y) {
                    for (int i = 0; i < 256; ++i) {
                        const std::string& name = blocks.type(chunk->at(i & 15, y, i >> 4)).name;
                        if (name != "lily_pad" && name != "brown_mushroom") continue;
                        const std::string& below = blocks.type(chunk->at(i & 15, y - 1, i >> 4)).name;
                        if (name == "lily_pad") ++pads, floating += !blocks.state(chunk->at(i & 15, y - 1, i >> 4)).has(kStateWater) && below != "ice";  // (seagrass holds water)
                        else onGrass += below == "grass_block" && open(i, y);
                    }
                }
            }
        }
        check(pads > 0 && floating == 0, "lily pads off the water", "swamp");
        check(onGrass == 0, "mushrooms on open grass", "swamp");
        std::printf("  swamp: %d lily pads, %d off the water, %d mushrooms on grass\n", pads, floating, onGrass);
    }
    const auto rings = pipeline->structures().ringChunks("minecraft:strongholds", context);
    check(rings.size() == 128, "not 128 of them", "strongholds");
    for (const auto& [x, z] : {std::pair{0, 0}, {3000, -2000}, {-9000, 700}, {12000, 12000}}) {
        double best = 1.0e18;
        std::pair<int, int> nearest;
        for (const auto& [cx, cz] : rings) {
            const double dx = cx * 16 + 8 - x, dz = cz * 16 + 8 - z;
            if (dx * dx + dz * dz < best) best = dx * dx + dz * dz, nearest = {cx, cz};
        }
        // (a pipeline of its own: this one has searched them all)
        const auto fresh = WorldPipeline::create(*generator, blocks, dataDir, cacheDir, 12345, error);
        const auto found = fresh->locate(fresh->structures().structuresNamed("minecraft:stronghold"), x, 32, z);
        check(found && found->x >> 4 == nearest.first && found->z >> 4 == nearest.second, "not the nearest one", "strongholds");
    }
    {   // the biomes made with a chunk, which the renderer puts in it, are the generator's own (GameSession::madeBiomeAt reads them there).
        // (after the pipelines above are gone: a chunk is still made, with the carvers one of them gave the generator)
        worldgen::ChunkExtras extras;
        const auto chunk = pipeline->generate(3, -2, extras);
        int wrong = chunk ? 0 : 1, asked = 0;
        for (int i = 0; wrong == 0 && i < 24 * 24; ++i) {
            for (int y = -70; y < 330; y += 13) {
                const int x = 3 * 16 - 4 + i % 24, z = -2 * 16 - 4 + i / 24;
                const auto cell = generator->biomeSource().zoom(x, y, z);
                if (cell.x >> 2 != 3 || cell.z >> 2 != -2) continue;
                ++asked, wrong += extras.biomes.at(cell.x & 3, cell.y, cell.z & 3) != generator->biomeAt(x, y, z);
            }
        }
        check(wrong == 0 && asked > 1000, "not the generator's", "a chunk's biomes");
    }
    {   // what a place is part of, asked chunk by chunk: the same whether the chunk was asked about before or not, and nothing outside a structure's box
        const auto village = pipeline->locate(pipeline->structures().structuresNamed("#minecraft:village"), 0, 64, 0);
        int inside = 0, outside = 0, pieces = 0;
        bool same = village.has_value();
        for (int i = 0; same && i < 40 * 40; ++i) {
            const int x = village->x - 160 + i % 40 * 8, z = village->z - 160 + i / 40 * 8;
            for (int y : {-40, 60, 64, 68, 72, 76, 80, 84, 88, 92, 96, 100, 300}) {
                const auto first = pipeline->structuresAt(x, y, z), again = pipeline->structuresAt(x, y, z);
                same = same && first == again;
                const bool here = std::any_of(first.begin(), first.end(), [](const auto& s) { return s.first.find("village") != std::string::npos; });
                pieces += std::any_of(first.begin(), first.end(), [](const auto& s) { return s.second; }) ? 1 : 0;
                (here ? inside : outside) += 1;
                if (y == 300 && here) std::printf("  a village at y 300: %d %d\n", x, z), same = false;
            }
        }
        std::printf("  structures at a place: %d in a village's box, %d outside, %d in a piece, same %d\n", inside, outside, pieces, same ? 1 : 0);
        check(same && inside > 0 && outside > 0 && pieces > 0 && pieces < inside + outside, "not told right", "structures at a place");
    }
    return failures;
}
