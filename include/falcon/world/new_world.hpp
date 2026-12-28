#pragma once

#include "falcon/assets/nbt.hpp"

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <random>
#include <string>

namespace falcon {

// The Game Mode button's values, in its order. Hardcore is a game mode of its own in the Create
// New World screen; it is saved as Survival + hardcore + Hard difficulty.
enum class NewWorldMode { Survival, Hardcore, Creative };
enum class NewWorldDifficulty { Peaceful, Easy, Normal, Hard };
// The World Type button's values (the game's world presets), in its order.
enum class NewWorldType { Default, Superflat, LargeBiomes, Amplified, SingleBiome };

// Everything the Create New World screen lets the player choose.
struct NewWorldSettings {
    std::string name;      // as typed (not trimmed)
    std::string seedText;  // as typed; blank = a random seed
    NewWorldMode mode = NewWorldMode::Survival;
    NewWorldDifficulty difficulty = NewWorldDifficulty::Normal;
    std::optional<bool> allowCommands;  // unset: on only in Creative, until the player touches the button
    bool generateStructures = true;
    bool bonusChest = false;
    NewWorldType type = NewWorldType::Default;
    std::string flat;           // Superflat's preset text (FlatSettings); empty: the classic one
    std::string singleBiome = "minecraft:plains";
    std::map<std::string, std::string> gameRules;     // the ones that are not at their defaults
    std::vector<std::filesystem::path> dataPacks;     // folders to copy into the world
    std::string preset;                               // a world type one of the data packs adds ("ns:flat_legacy"); empty: `type`
    bool tradeRebalance = false;                      // the experiment of that name

    // The values the game really uses (WorldCreationUiState): Hardcore forces Hard difficulty, no
    // cheats and no bonus chest.
    [[nodiscard]] bool hardcore() const { return mode == NewWorldMode::Hardcore; }
    [[nodiscard]] NewWorldDifficulty effectiveDifficulty() const {
        return hardcore() ? NewWorldDifficulty::Hard : difficulty;
    }
    [[nodiscard]] bool effectiveAllowCommands() const {
        return hardcore() ? false : allowCommands.value_or(mode == NewWorldMode::Creative);
    }
    [[nodiscard]] bool effectiveBonusChest() const { return hardcore() ? false : bonusChest; }
};

// The World Type button's values: the game's five, then what the chosen data packs add (their tags/worldgen/world_preset/normal).
[[nodiscard]] std::vector<std::string> worldTypeIds(const std::vector<std::filesystem::path>& packs);
// Which of them the settings ask for (a pack's type that is no longer there: Default), and the other way round.
[[nodiscard]] int worldTypeIndex(const NewWorldSettings& settings, const std::vector<std::string>& ids);
void chooseWorldType(NewWorldSettings& settings, const std::vector<std::string>& ids, int index);
// "generator.<ns>.<path>", the language key of a world type's name, and a name made of its id for a language that has none.
[[nodiscard]] std::string worldTypeKey(const std::string& id);
[[nodiscard]] std::string worldTypeFallback(const std::string& id);
// The settings with the packs' own say on flat worlds: a flat world type of theirs, or their Superflat, becomes its layers.
[[nodiscard]] NewWorldSettings withPackPreset(NewWorldSettings settings);

// The folder a new world called `worldName` would be saved in: the trimmed name (or `defaultName`
// when that is empty) made safe for the file system, with " (1)", " (2)", ... added until no folder in
// `savesDir` has that name (FileUtil.findAvailableName). Only looks; creates nothing.
[[nodiscard]] std::string findAvailableWorldFolder(const std::filesystem::path& savesDir, const std::string& worldName,
                                                   const std::string& defaultName);

// What the Seed box means: blank gives a random seed, a number is that number, anything else is the
// Java hash of the text (WorldOptions.parseSeed).
[[nodiscard]] std::int64_t parseWorldSeed(const std::string& text, std::mt19937_64& rng);

// The contents of level.dat for a world that was just created (a root compound holding `Data`).
[[nodiscard]] NbtTag buildLevelDat(const NewWorldSettings& settings, std::int64_t seed, std::int64_t nowMillis);

// Creates <savesDir>/<folder> with a level.dat and a session.lock, so the world shows up in the
// Singleplayer list. level.dat is written first and session.lock last: the list ignores a folder
// without a lock, so it never shows a half-written world.
//
// This is only the world's description (name, game mode, difficulty, cheats, seed, version). There is no
// world generation or save data in it yet, and it is not a complete save as the game itself writes
// one. Returns false and sets `error` if the folder cannot be created or written; a folder it created is
// removed again in that case.
[[nodiscard]] bool createWorldFolder(const std::filesystem::path& savesDir, const std::string& folder,
                                     const NewWorldSettings& settings, std::int64_t seed, std::int64_t nowMillis,
                                     std::string& error);

// ---- editing a world (Edit World, Re-Create) ----

// Gives the world another name (level.dat's LevelName; the folder keeps its own). Everything else in level.dat is kept, and the file as
// it was stays as level.dat_old. False, with the world untouched, if it cannot be read or written.
[[nodiscard]] bool renameWorld(const std::filesystem::path& worldDir, const std::string& name);

// Another world with everything this one has, named "<name> (Copy)", in a folder of its own. False if it could not be written whole; what was
// begun is then gone again. May take minutes: not for the thread that draws.
[[nodiscard]] bool copyWorld(const std::filesystem::path& savesDir, const std::string& folder);
// The world as it was left: level.dat's last played, game mode, difficulty, cheats and rules, which the worlds' list and Load Save show. (The mode it was
// made in is kept beside them.)
struct PlayedWorld {
    std::int64_t atMillis = 0;
    int gameType = 0, difficulty = 2;
    bool allowCommands = false;
    std::map<std::string, std::string> gameRules;
};
bool noteWorldPlayed(const std::filesystem::path& worldDir, const PlayedWorld& played);

// A world of an older version, before its first use in this one: its level.dat and Firecrest's own saves are copied into the world's folder
// "before <version>" (what an earlier copy holds is left as it is), then level.dat says this version. A world of this version or a newer one
// is left alone. False if something could not be written; level.dat is then as it was.
[[nodiscard]] bool updateWorldVersion(const std::filesystem::path& worldDir);

// Zips the world's folder as <backupsDir>/<stamp>_<folder>.zip, as the game does, and returns that file's name. Never writes into the
// world or over an earlier backup; a zip that fails part way is removed. Nullopt then.
[[nodiscard]] std::optional<std::string> backupWorld(const std::filesystem::path& worldDir, const std::filesystem::path& backupsDir,
                                                     const std::string& stamp);

// What Create New World would be set to, to make a world like this one (name, seed, game mode, difficulty, cheats, structures, bonus
// chest, world type). Nullopt if level.dat cannot be read.
// ponytail: game rules and a flat world's own layers are not carried over.
[[nodiscard]] std::optional<NewWorldSettings> readWorldSettings(const std::filesystem::path& worldDir);

}  // namespace falcon
