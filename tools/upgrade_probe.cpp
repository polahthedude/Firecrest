// What world/old_worlds.hpp makes of an older version's things, to lay beside what the game's own upgrade makes of them.
//   falcon_upgrade_probe blocks           every number of before 1.13: "id:data name[state]"
//   falcon_upgrade_probe biomes           every biome's number
//   falcon_upgrade_probe <file>           lines "ITEM_STACK|BLOCK_ENTITY|ENTITY_TREE|PLAYER <DataVersion> <SNBT>"
//   falcon_upgrade_probe folder <world>   upgrades a world's folder
//   falcon_upgrade_probe chunks <a> <b> <game data> <x> <z>   the chunks 0 0 to x z of two dimensions' folders: what is not the same

#include "falcon/assets/snbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/game_world.hpp"
#include "falcon/world/old_worlds.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>

int main(int argc, char** argv) {
    using namespace falcon;
    const std::string what = argc > 1 ? argv[1] : "";
    if (what == "blocks") {
        for (int i = 0; i < 4096; ++i) std::printf("%d:%d %s\n", i >> 4, i & 15, flatBlock(i >> 4, i & 15).c_str());
        return 0;
    }
    if (what == "biomes") {
        for (int i = 0; i < 256; ++i) std::printf("%d %s\n", i, std::string(biomeByNumber(i)).c_str());
        return 0;
    }
    if (what == "folder" && argc > 2) {
        const std::string error = upgradeGameFolder(argv[2], {});
        std::printf("%s\n", error.empty() ? "upgraded" : error.c_str());
        return error.empty() ? 0 : 1;
    }
    if (what == "chunks" && argc > 6) {
        std::string error;
        const auto blocks = BlockRegistry::loadFromGameData(argv[4], std::filesystem::temp_directory_path(), error);
        if (!blocks) return std::printf("no blocks: %s\n", error.c_str()), 1;
        installBlockRegistry(blocks);
        const auto support = BlockSupport::loadFromGameData(argv[4], *blocks, error);
        std::vector<std::string> biomes;
        for (int i = 0; i < 256; ++i)
            if (const std::string b = biomeByNumber(i); std::find(biomes.begin(), biomes.end(), b) == biomes.end()) biomes.push_back(b);
        GameChunks a(argv[2], *blocks, biomes), b(argv[3], *blocks, biomes);
        a.setSupport(support), b.setSupport(support);
        std::map<std::string, std::pair<int, std::string>> found;
        long same = 0;
        for (int cx = 0; cx <= std::atoi(argv[5]); ++cx)
            for (int cz = 0; cz <= std::atoi(argv[6]); ++cz) {
                std::vector<NbtTag> ea, eb;
                const auto ca = a.read(cx, cz, ea), cb = b.read(cx, cz, eb);
                if (!ca || !cb) {
                    std::printf("chunk %d %d: %s %s\n", cx, cz, ca ? "ours" : "-", cb ? "game" : "-");
                    continue;
                }
                const auto say = [&](const std::string& line, int x, int y, int z) {
                    auto& [n, at] = found[line];
                    if (n++ == 0) at = std::to_string(cx * 16 + x) + " " + std::to_string(y) + " " + std::to_string(cz * 16 + z);
                };
                for (int y = kMinY; y < kMinY + kSectionCount * 16; ++y)
                    for (int z = 0; z < 16; ++z)
                        for (int x = 0; x < 16; ++x) {
                            const Block p = ca->at(x, y, z), q = cb->at(x, y, z);
                            if (p == q) ++same;
                            else say(blocks->describe(p) + "  game " + blocks->describe(q), x, y, z);
                        }
                for (std::size_t i = 0; ca->biomes && cb->biomes && i < ca->biomes->ids.size(); ++i)
                    if (ca->biomes->ids[i] != cb->biomes->ids[i]) say("biome " + biomes[ca->biomes->ids[i]] + "  game " + biomes[cb->biomes->ids[i]], 0, 0, 0);
                const auto held = [](const std::vector<NbtTag>& all) {
                    std::map<std::array<std::int64_t, 3>, std::string> out;
                    for (const NbtTag& e : all) out[{e.getInt("x"), e.getInt("y"), e.getInt("z")}] = toSnbt(e);
                    return out;
                };
                const auto ha = held(ea), hb = held(eb);
                for (const auto& [at, text] : ha)
                    if (const auto it = hb.find(at); it == hb.end() || it->second != text) say("entity " + text + "\n   game " + (it == hb.end() ? "none" : it->second), static_cast<int>(at[0] & 15), static_cast<int>(at[1]), static_cast<int>(at[2] & 15));
                const NbtTag ma = a.entities(cx, cz), mb = b.entities(cx, cz);
                for (const NbtTag& e : ma.items) std::printf("mob ours %s\n", toSnbt(e).c_str());
                for (const NbtTag& e : mb.items) std::printf("mob game %s\n", toSnbt(e).c_str());
            }
        std::printf("%ld blocks the same, %zu differences\n", same, found.size());
        for (const auto& [line, f] : found) std::printf("%d %s  (%s)\n", f.first, line.c_str(), f.second.c_str());
        return 0;
    }
    std::ifstream in(what);
    for (std::string line; std::getline(in, line);) {
        const std::size_t a = line.find(' '), b = line.find(' ', a + 1);
        if (b == std::string::npos) continue;
        const std::string type = line.substr(0, a);
        const int version = std::atoi(line.c_str() + a + 1);
        std::string error;
        auto tag = parseSnbt(std::string_view(line).substr(b + 1), &error);
        if (!tag) {
            std::printf("! %s\n", error.c_str());
            continue;
        }
        if (type == "ITEM_STACK") upgradeItem(*tag, version);
        else if (type == "BLOCK_ENTITY") upgradeBlockEntity(*tag, version);
        else if (type == "ENTITY_TREE") upgradeEntity(*tag, version);
        else if (type == "PLAYER") upgradePlayer(*tag, version);
        else {
            std::printf("-\n");
            continue;
        }
        std::printf("%s\n", toSnbt(*tag).c_str());
    }
    return 0;
}
