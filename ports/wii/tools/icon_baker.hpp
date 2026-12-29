#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/world/item_stack.hpp"

#include <atomic>
#include <cstddef>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// The item icons the Wii shows, in one file: the game's own ItemIcons render, on the PC, of every item's plain stack and every stack the
// creative tabs list (potions, enchanted books, ...), at the Wii's 32 pixels. The Wii reads an icon's pixels from it instead of reading the
// item's model files and drawing it on its slow CPU (ItemIcons::slot); a stack not in it (dyed, named, ...) is still drawn.
// File (little-endian): "FIC2", u32 size (pixels a side), u32 count; count x {u16 key length, key, u32 offset from the pictures' start, u16 length};
// then the pictures, size * size RGBA8 packed with zlib each, in the creative menu's order: a page of it is one or two reads of the card.
// ("FIC1", until 0.2.1: no length, and the pixels as they are, in the keys' order.)
struct BakedIcons {
    std::vector<unsigned char> file;  // empty: see `error`
    std::size_t count = 0;
    std::string error;
};
// `root`: the game's assets/ and data/ with Falcon's tables. `cache`: a folder for the registries' caches. `extra`: pictures that are no
// item's (ItemIcons::pictureSlot), 32 x 32, by key. `packs`: resource packs to draw with (to compare with the game's own file for them).
[[nodiscard]] BakedIcons bakeIcons(const std::filesystem::path& root, const std::filesystem::path& cache, const std::map<std::string, Image>& extra = {},
                                   const ResourceManager::PackList& packs = {});

// For each resource pack a file of its own, with the pictures that are others with it on, and its pack.png made small (render/icon_cache.hpp:
// packIconFile): a console only reads them, whatever packs are on. The game's own are drawn once, for the first pack.
class PackIconBaker {
public:
    PackIconBaker(std::filesystem::path root, std::filesystem::path cache);
    ~PackIconBaker();
    // `done` counts up to `total`; empty bytes and no error: cancelled.
    [[nodiscard]] BakedIcons bake(const std::shared_ptr<const ResourceSource>& pack, const std::optional<Image>& picture, std::atomic<int>& done, std::atomic<int>& total, const std::atomic<bool>& cancel);

private:
    struct Drawer;
    std::filesystem::path root_, cache_;
    std::unique_ptr<Drawer> game_;
    std::vector<ItemStack> stacks_;
    std::map<std::string, Image> plain_;
};

}  // namespace falcon
