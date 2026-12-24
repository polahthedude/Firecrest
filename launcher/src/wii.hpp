#pragma once

#include "game_files.hpp"
#include "package.hpp"
#include "wad.hpp"

#include "falcon/assets/image.hpp"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace launcher {

// What the Wii needs on its card, laid out from its root: the game for the Homebrew Channel, the game's files, what a PC works out for the
// Wii ahead of time (block shapes, recipes, icons), its settings, and wad/Falcon.wad when there is a key for it.
struct WiiInput {
    Blob game;     // falcon_wii_game.dol
    Blob channel;  // the channel's contents (wad.hpp)
    std::map<std::string, falcon::Image> pictures;  // the menus' (legacy4j.hpp)
    std::map<std::string, std::vector<unsigned char>> sounds;  // the menus' (legacy4j.hpp)
    std::optional<WiiKey> key;
};
[[nodiscard]] Result<std::vector<PackageFile>> wiiPackage(const WiiInput& input, const GameContent& content, const std::filesystem::path& work, HttpClient& http, const ProgressFn& progress,
                                                          const std::atomic<bool>& cancel);

}  // namespace launcher
