#pragma once

#include "game_files.hpp"
#include "package.hpp"
#include "result.hpp"

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace falcon {
class PackIconBaker;
}

namespace launcher {

// The item icons of resource packs, drawn here: a Wii took 7 minutes over a pack, with a game going on in front of it.
class PackPictures {
public:
    // `root`: the unpacked game (GameContent::root). What was drawn is kept in `work`.
    PackPictures(std::filesystem::path root, std::filesystem::path work);
    ~PackPictures();
    // The file for a pack's .zip as it is on the card (it goes by the .zip's name too), in the card's `folder`.
    [[nodiscard]] Result<PackageFile> of(const std::filesystem::path& zip, const std::string& folder, const ProgressFn& progress, const std::atomic<bool>& cancel);
    // The files of all resource packs on a card, also of those the player copied there, that are not there yet.
    // ponytail: a pack that is a folder has none (its stamp goes by dates, which a console reads otherwise): its icons are drawn as they are seen.
    [[nodiscard]] std::vector<PackageFile> ofCard(const std::filesystem::path& card, const ProgressFn& progress, const std::atomic<bool>& cancel);

private:
    std::filesystem::path root_, work_;
    std::unique_ptr<falcon::PackIconBaker> baker_;
};

// Where a card's pack has its icons, and their file's name; empty: not a .zip that can be read.
[[nodiscard]] std::string packPictureFile(const std::filesystem::path& card, const std::filesystem::path& zip);

}  // namespace launcher
