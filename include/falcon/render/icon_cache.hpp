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
    [[nodiscard]] bool has(const std::string& key) const { return find(key) != nullptr; }
    [[nodiscard]] bool read(const std::string& key, Image& out);  // size() x size()

private:
    IconFile() = default;
    struct At {
        std::uint64_t key = 0;  // its hash (a pack's files are open together: with the names each was ~150 KB of a Wii's memory)
        std::uint32_t offset = 0;
        std::uint16_t length = 0;  // (0: not packed, a file of before 0.2.2)
    };
    [[nodiscard]] const At* find(const std::string& key) const;
    std::vector<At> index_;  // by the hash
    int size_ = 0;
    long pixels_ = 0;  // where the pixels start in the file
    std::mutex mutex_;  // the file is one reader's at a time
    std::FILE* file_ = nullptr;
    std::vector<unsigned char> window_;  // the 32 KB of the file read last: ~40 pictures that lie side by side in the creative menu too
    long windowAt_ = 0;
};

// The pictures for the resource packs that are on (null: there are none yet). Any thread.
struct PackPictures {
    std::vector<std::shared_ptr<IconFile>> files;  // the uppermost pack's first: the first file that has a picture has the right one
    bool restAsGame = false;  // what is in none of them looks as without packs (else it is not known, and drawn)
    std::shared_ptr<IconFile> file(const std::string& key) const;
};
void setPackIcons(std::shared_ptr<const PackPictures> pictures);
[[nodiscard]] std::shared_ptr<const PackPictures> packIcons();

// A pack's own file, which Firecrest Builder makes for each pack on a console's card (1,774 pictures took a Wii 7 minutes): the pictures that are
// others with that pack alone on the game's. Also in it: the pack's own picture, as kPackPictureKey.
// ponytail: a picture that two packs make together (one's model, the other's texture) is the upper one's alone.
inline constexpr const char* kPackPictureKey = "pack.png";
inline constexpr int kPackIconSize = 32;
[[nodiscard]] std::string packIconFile(const std::string& stamp);  // its name; in the game folder's falcon_cache/icons, or the data's pack_icons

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
