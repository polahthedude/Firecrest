#pragma once

// What older versions called things, turned into this version's names (vanilla's DataFixerUpper does it): data packs ship structure files saved by
// 1.16 and on, and old worlds hold the same. ponytail: only what differs since 1.16 in blocks, signs, banners and plain items; an item's old "tag"
// (its enchantments and name) is dropped.

#include <string>

namespace falcon {

struct NbtTag;

// "grass_path[...]" -> "dirt_path[...]"; a name of today comes back as it is. Without "minecraft:".
[[nodiscard]] std::string currentBlockText(std::string text);
// A sign's Text1..4, Color and GlowingText; a banner's Patterns; a container's Items with "Count".
void upgradeBlockEntity(NbtTag& nbt);
// CompoundTag.merge: `over` put over `under`, compounds inside them the same way.
[[nodiscard]] NbtTag mergedNbt(NbtTag under, const NbtTag& over);

}  // namespace falcon
