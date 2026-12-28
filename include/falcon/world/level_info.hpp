#pragma once

#include "falcon/world/terrain.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>

namespace falcon {

// What Play needs to know about a world folder, read from its level.dat.
struct LevelInfo {
    std::string folder;       // the folder's name inside saves/
    std::string name;         // the name the player gave it
    std::int64_t seed = 0;
    TerrainStyle style = TerrainStyle::Hills;
    std::string preset;       // the noise world's preset ("minecraft:large_biomes") when it is not the style's own
    std::string singleBiome;  // the one biome of a Single Biome world
    std::string flat;         // Superflat's preset text; empty: the classic one
    std::map<std::string, std::string> gameRules;  // set on Create World: the world begins with them
    bool tradeRebalance = false;                   // the experiment: villagers' changed trades
    int gameType = 0;         // 0 survival, 1 creative, 2 adventure, 3 spectator
    bool hardcore = false;
    bool allowCommands = false;  // cheats: the game mode switcher and the commands need them (Create New World: "Allow Cheats")
    // Whether Falcon made this world (Create New World leaves its own note in level.dat). A world made by
    // the reference game has real terrain in region files that Falcon cannot read: it can only show a generated stand-in.
    bool madeByFalcon = false;
    bool neighbours = false;  // made since 0.26.0: a chunk's features see what the ones beside it put there (WorldPipeline::create)
    bool bonusChest = false;  // WorldGenSettings.bonus_chest: a chest of starting things by the spawn when the world is first played
    bool remote = false;  // not a world of this computer: the session plays on a server (nothing is generated or saved)
};

// Reads <worldDir>/level.dat; nullopt if it is missing or damaged.
[[nodiscard]] std::optional<LevelInfo> readLevelInfo(const std::filesystem::path& worldDir);

}  // namespace falcon
