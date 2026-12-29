#pragma once

#include "game_files.hpp"
#include "result.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

// A file of what is built, by its place on the console's card.
struct PackageFile {
    std::string name;                  // "falcon/data/registries.json", with '/'
    std::vector<unsigned char> bytes;  // its content, or
    std::filesystem::path from;        // the file that has it (when not empty)
    bool keep = false;                 // the player's own from then on (options): one that is there already stays
    bool gone = false;                 // not a file: one of that name, from a build before, is taken off the card once the others are on it
};

// As one .zip. It has its name only once it is whole.
[[nodiscard]] Result<bool> writeZip(const std::vector<PackageFile>& files, const std::filesystem::path& zip, const ProgressFn& progress, const std::atomic<bool>& cancel);
// Onto a card, or into any folder. Files that are the same already are not written again, and nothing else that is there is touched.
[[nodiscard]] Result<bool> writeFolder(const std::vector<PackageFile>& files, const std::filesystem::path& folder, const ProgressFn& progress, const std::atomic<bool>& cancel);

}  // namespace launcher
