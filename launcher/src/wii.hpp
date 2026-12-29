#pragma once

#include "game_data.hpp"
#include "wad.hpp"

#include <string>
#include <vector>

namespace launcher {

// What the Wii needs on its card, laid out from its root: the game for the Homebrew Channel, the game's files, what a PC works out for the
// Wii ahead of time (block shapes, recipes, icons), its settings, and the Wii Menu channel's WAD.
struct WiiInput {
    Blob game;     // falcon_wii_game.dol
    Blob channel;  // the channel's contents (wad.hpp)
    MenuLook look;
};
[[nodiscard]] Result<std::vector<PackageFile>> wiiPackage(const WiiInput& input, const GameContent& content, const std::filesystem::path& work, HttpClient& http, const ProgressFn& progress,
                                                          const std::atomic<bool>& cancel);

}  // namespace launcher
