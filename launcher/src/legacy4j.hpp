#pragma once

#include "package.hpp"
#include "result.hpp"

#include "falcon/assets/image.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace launcher {

// What is taken from the player's own copy of the Legacy4J mod: the console edition's tab pictures and its menu sounds. Falcon has none of
// these files itself, and the builder must never carry or download them: whose they are is not clear (launcher/README.md).
struct Legacy4J {
    std::map<std::string, falcon::Image> pictures;             // by the key the game asks for: "lce:icon_food" (ItemIcons::pictureSlot), 32 x 32
    std::map<std::string, std::vector<unsigned char>> sounds;  // the menus' own event ("falcon:ui.focus") -> the .ogg; what is missing is left out
};
[[nodiscard]] Result<Legacy4J> readLegacy4J(const std::filesystem::path& jar);

// The card's files for `sounds`. Always with the list of them, an empty one too: a card built without the jar after one with it is silent again.
[[nodiscard]] std::vector<PackageFile> menuSoundFiles(const std::map<std::string, std::vector<unsigned char>>& sounds);

}  // namespace launcher
