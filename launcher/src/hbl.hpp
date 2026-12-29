#pragma once

#include "game_files.hpp"
#include "resources.hpp"
#include "result.hpp"

#include <cstdint>

namespace launcher {

// A 3DS on this network, as devkitPro's 3dslink reaches it: its Homebrew Launcher, after Y was pressed, takes a program, keeps it as sdmc:/3ds/<name> and starts it.
struct N3dsLink {
    std::string address;  // empty: looked for on this PC's own network
    std::uint16_t launcherPort = 17491, dataPort = 17493;  // (other ones: the tests)
};
[[nodiscard]] bool isAddress(const std::string& text);  // "192.168.1.20"

// Waits until a launcher takes it, or for `cancel`. The console's address.
[[nodiscard]] Result<std::string> sendToLauncher(const Blob& program, const std::string& name, const std::vector<std::string>& arguments, const N3dsLink& link, const ProgressFn& progress,
                                                 const std::atomic<bool>& cancel);
// The game's data, to the game that was started with "take-data" (ports/3ds/receive_data.cpp). It says how much of `id` it has: a sending that broke off goes
// on, and nothing is sent when it has all of it. Gives up when nothing got through for `patience` seconds.
[[nodiscard]] Result<bool> sendGameData(const std::filesystem::path& file, const std::string& id, const N3dsLink& link, const ProgressFn& progress, const std::atomic<bool>& cancel, int patience = 180);

}  // namespace launcher
