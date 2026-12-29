#pragma once

#include "game_files.hpp"
#include "package.hpp"

#include "falcon/assets/image.hpp"

#include <map>

namespace launcher {

// The menus' pictures and sounds that came from the player's Legacy4J .jar (legacy4j.hpp).
struct MenuLook {
    std::map<std::string, falcon::Image> pictures;
    std::map<std::string, std::vector<unsigned char>> sounds;
};
// What every console's card has, laid out as the Wii's ("falcon/data/..."): the game's own files, the menus', and what a PC works out ahead of time
// because a console takes minutes over it (item icons; block shapes, recipes and the like in falcon/game/falcon_cache).
[[nodiscard]] Result<std::vector<PackageFile>> gameDataFiles(const MenuLook& look, const GameContent& content, const std::filesystem::path& work, const ProgressFn& progress, const std::atomic<bool>& cancel);

}  // namespace launcher
