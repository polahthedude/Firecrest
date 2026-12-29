#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

enum class Console { Wii, N3ds };

// An SD card (or USB stick) in this PC, and what is on it: so that the player need not know which drive it is, nor where things go.
struct Card {
    std::filesystem::path root;  // "D:\"
    std::string label, format;   // "WII", "FAT32"
    std::uint64_t size = 0;
    bool firecrest = false, homebrew = false;       // Firecrest for the Wii, the Wii's homebrew folders
    bool firecrestN3ds = false, n3ds = false;       // and for the 3DS: its own "Nintendo 3DS" folder, or 3ds
    std::string version;                            // the Wii's Firecrest that is on it

    [[nodiscard]] bool readable() const { return format == "FAT32" || format == "FAT"; }  // (by both consoles)
    // Which is likely this console's card: 3 has Firecrest for it, 2 is its card, 1 may be, 0 is not.
    [[nodiscard]] int likely(Console console) const;
    [[nodiscard]] std::string name() const;   // "D: WII, 116 GB"
    [[nodiscard]] std::string about(Console console) const;  // what the player should know of it
};

[[nodiscard]] std::vector<Card> findCards();                                // the removable drives with something in them
[[nodiscard]] Card lookAtFolders(const std::filesystem::path& root);        // only what its folders tell
[[nodiscard]] int bestCard(const std::vector<Card>& cards, Console console);                 // the one to build onto: -1 when there is none, or two are as likely
[[nodiscard]] std::filesystem::path cardRoot(const std::filesystem::path& chosen);  // a folder on a removable drive: the drive (the game only works from there)

}  // namespace launcher
