#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/world/item_stack.hpp"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// Item pictures in a file: icons.bin, baked on the PC (ports/wii/tools/icon_baker.cpp), and the game's own for a set of resource packs.
namespace falcon {

class CreativeTabs;
class ItemIcons;
class ItemRegistry;

// A file of pictures (FIC1 or FIC2), read. Thread-safe.
class IconFile {
public:
    // Null when there is none or it is not whole (cut off, half written, another kind of file).
    [[nodiscard]] static std::shared_ptr<IconFile> open(const std::filesystem::path& file);
    ~IconFile();
    [[nodiscard]] int size() const { return size_; }  // of each picture, in pixels
    [[nodiscard]] std::size_t count() const { return index_.size(); }
    [[nodiscard]] bool has(const std::string& key) const { return index_.count(key) != 0; }
    [[nodiscard]] bool read(const std::string& key, Image& out);  // size() x size()

private:
    IconFile() = default;
    struct At {
        std::uint32_t offset = 0;
        std::uint16_t length = 0;  // (0: not packed, a file of before 0.2.2)
    };
    std::unordered_map<std::string, At> index_;
    int size_ = 0;
    long pixels_ = 0;  // where the pixels start in the file
    std::mutex mutex_;  // the file is one reader's at a time
    std::FILE* file_ = nullptr;
    std::vector<unsigned char> window_;  // the 32 KB of the file read last: ~40 pictures that lie side by side in the creative menu too
    long windowAt_ = 0;
};

// The pictures for the resource packs that are on (null: there are none yet). Any thread.
void setPackIcons(std::shared_ptr<IconFile> file);
[[nodiscard]] std::shared_ptr<IconFile> packIcons();

// Every item picture a menu can show: the tabs' own, their entries', then each item's plain stack. Shared with the PC's baker, so
// that both files hold the same pictures.
[[nodiscard]] std::vector<ItemStack> iconStacks(const CreativeTabs& tabs, const ItemRegistry& items);

// What a set of packs' file is called: the packs in their order (each as its ResourceSource::stamp: name, size, date), the size of
// the pictures and the game's version.
[[nodiscard]] std::string iconCacheName(const std::vector<std::string>& stamps, int size, const std::string& version);

// Draws the pictures of `stacks` into `file`: written beside it and renamed when whole, so a game that ends half way leaves no file
// that looks right. `done` counts up to `total`. Empty, or what went wrong ("cancelled" when `cancel` was set). `icons` is asked
// for what draws the next picture, with how many are done: a console makes it anew now and then, to give its memory back.
[[nodiscard]] std::string writeIconFile(const std::filesystem::path& file, int size, const std::vector<ItemStack>& stacks, const std::function<ItemIcons&(int)>& icons,
                                        std::atomic<int>& done, std::atomic<int>& total, const std::atomic<bool>& cancel);

// Keeps the `most` files used last, and takes away what a game that was stopped half way left.
void trimIconCache(const std::filesystem::path& folder, std::size_t most);

}  // namespace falcon
