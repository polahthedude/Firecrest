#pragma once

#include "game_data.hpp"
#include "resources.hpp"

namespace launcher {

constexpr const char* kN3dsProgram = "Firecrest.3dsx";

// What a New 3DS needs: the game for the Homebrew Launcher, and all its data in one file, which it can also be sent over Wi-Fi (ports/3ds/receive_data.cpp).
struct N3dsData {
    std::filesystem::path file;  // in the builder's own folder
    std::string id;              // the console keeps it, to see that it has the same already
};
// `music`: with what plays in worlds, about half of it all.
[[nodiscard]] Result<N3dsData> n3dsData(const MenuLook& look, bool music, const GameContent& content, const std::filesystem::path& work, const ProgressFn& progress, const std::atomic<bool>& cancel);
[[nodiscard]] std::vector<PackageFile> n3dsPackage(const Blob& game, const N3dsData& data);

}  // namespace launcher
