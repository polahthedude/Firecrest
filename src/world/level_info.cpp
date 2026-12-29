#include "falcon/world/level_info.hpp"

#include "falcon/assets/nbt.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/game_world.hpp"

#include <fstream>
#include <iterator>

namespace falcon {

static std::optional<NbtTag> readNbtFile(const std::filesystem::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parseNbt(bytes);
}

std::optional<LevelInfo> readLevelInfo(const std::filesystem::path& worldDir) {
    const auto root = readNbtFile(worldDir / "level.dat");
    if (!root) return std::nullopt;
    const NbtTag* data = root->get("Data");
    if (data == nullptr || data->type != NbtTag::Type::Compound) return std::nullopt;

    LevelInfo info;
    info.folder = utf8FromPath(worldDir.filename());
    info.name = data->getString("LevelName");
    if (info.name.empty()) info.name = info.folder;
    info.gameType = static_cast<int>(data->getInt("GameType", 0));
    if (const NbtTag* difficulty = data->get("difficulty_settings")) info.hardcore = difficulty->getBool("hardcore");
    info.allowCommands = data->get("allowCommands") != nullptr ? data->getBool("allowCommands") : info.gameType == 1;  // (as the world list reads it)

    const NbtTag* generation = data->get("WorldGenSettings");
    std::optional<NbtTag> apart;  // the game's own worlds keep it in a file of their own
    if (generation == nullptr && (apart = readNbtFile(worldDir / "data" / "minecraft" / "world_gen_settings.dat"))) generation = apart->get("data");
    if (generation != nullptr) {
        info.seed = generation->getInt("seed", 0);
        info.bonusChest = generation->getBool("bonus_chest");
    }
    if (info.seed == 0) info.seed = data->getInt("RandomSeed", 0);

    // Falcon's own note: the world type the player picked.
    const NbtTag* own = data->get("Falcon");
    if (own == nullptr) own = data->get("ApexClient");  // (worlds made while the game was still called Apex Client are Falcon's too)
    if (own != nullptr) {
        info.madeByFalcon = true;
        info.neighbours = own->getBool("neighbours");
        const std::string type = own->getString("world_type");
        if (type == "minecraft:flat") {
            info.style = TerrainStyle::Flat;
        } else if (type == "minecraft:amplified") {
            info.style = TerrainStyle::Amplified;
        } else if (own->getBool("types")) {  // (worlds made before 2026-12-23 have the name without it: they were made as Default ones, and stay so)
            if (type == "minecraft:large_biomes") info.preset = type;
            if (type == "minecraft:single_biome_surface") info.preset = type, info.singleBiome = own->getString("biome", "minecraft:plains");
        }
        // A world type a data pack added: its preset's name.
        if (type.rfind("minecraft:", 0) != 0 && type.find(':') != std::string::npos) info.preset = type;
        info.flat = own->getString("flat");
        info.tradeRebalance = own->getBool("trade_rebalance");
        if (const NbtTag* rules = own->get("game_rules")) {
            for (const auto& [rule, value] : rules->fields) info.gameRules[rule] = value.text;
        }
    } else {
        describeGameWorld(worldDir, *data, generation, info);
    }
    return info;
}

}  // namespace falcon
