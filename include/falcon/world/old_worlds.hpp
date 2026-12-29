#pragma once

// Worlds of older versions of the game (1.2 to 26.3), brought up to 26.4.1. The folder and the files there is one of are upgraded once, when the world is first
// opened (upgradeGameFolder); a chunk, its entities and the player keep the form they were saved in until they are read, and are written anew when they change.
// The rules here are checked against what the game's own server makes of the same data. ponytail: what nobody sees in Firecrest and the game does without
// (a structure's bookkeeping, a villager's memories, recipes' names, custom biomes by number) is dropped.

#include "falcon/assets/nbt.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace falcon {

// The versions (DataVersion) from which something is as it is now.
inline constexpr int kFlattened = 1451;        // 1.13: blocks and items by name alone
inline constexpr int kUuidInts = 2514;         // 1.16: a UUID is four ints
inline constexpr int kStatesInLong = 2527;     // 1.16: a block's number never goes over from one long to the next
inline constexpr int kEntitiesApart = 2681;    // 1.17: entities have files of their own
inline constexpr int kDeepWorld = 2834;        // 1.18: -64 to 319, and no "Level" round a chunk
inline constexpr int kItemComponents = 3820;   // 1.20.5
inline constexpr int kTextInNbt = 4290;        // 1.21.5: a text is no JSON any more; equipment by name

// A block as numbers (before 1.13): "oak_log[axis=x]". Without what its neighbours or its block entity decide (joinOldBlock).
[[nodiscard]] std::string flatBlock(int id, int data);
// An item's name and Damage before 1.13 as today's name; `damage` is 0 afterwards when it was part of the name.
[[nodiscard]] std::string flatItem(const std::string& name, int& damage);
// A biome by number (before 1.18); by a name of an older version.
[[nodiscard]] const char* biomeByNumber(int id);
[[nodiscard]] std::string currentBiome(const std::string& name);
// What a block entity before 1.13 says of its block ("red_bed[...]" for a bed with a colour); `block` itself when it says nothing.
[[nodiscard]] std::string blockByEntity(const std::string& block, const NbtTag& entity);

void upgradeItem(NbtTag& item, int version);
void upgradeBlockEntity(NbtTag& entity, int version);
void upgradeEntity(NbtTag& entity, int version);
void upgradePlayer(NbtTag& player, int version);
void upgradeEntityChunk(NbtTag& root);  // a record of an entities/ file, by its own DataVersion
void upgradeMap(NbtTag& data);
// A text component written as JSON ("{\"text\":\"Hi\"}") as the NBT it is now; plain words stay.
[[nodiscard]] NbtTag textFromJson(const std::string& json);

// Whether level.dat is an older version's that can be upgraded; its version's name ("1.12.2") for the question on the screen.
struct OldWorld {
    int version = 0;
    std::string name;
};
[[nodiscard]] bool canUpgrade(int version);
// Moves the folder's files to where 26.4.1 has them and level.dat's parts into their own; level.dat last, so one that was cut off starts again. Empty: done;
// else what went wrong. `progress`: 0..1.
[[nodiscard]] std::string upgradeGameFolder(const std::filesystem::path& worldDir, const std::function<void(float)>& progress = {});

}  // namespace falcon
