#include "icon_baker.hpp"

#include "falcon/assets/resource_manager.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/icon_cache.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <cstdlib>
#include <set>

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);  // (stb_image_write)

namespace falcon {

namespace {
void put32(std::vector<unsigned char>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<unsigned char>(v >> (8 * i)));
}

constexpr int kSize = 32;  // (ItemIcons::kMaxSize on the Wii: 16 * its GUI scale of 2)

class Pictures {  // the file as it is put together
public:
    [[nodiscard]] bool has(const std::string& key) const { return baked_.contains(key); }
    void put(const std::string& key, const Image& image) {
        std::vector<unsigned char> rgba = image.rgba;
        int length = 0;
        unsigned char* const packed = stbi_zlib_compress(rgba.data(), static_cast<int>(rgba.size()), &length, 8);
        baked_.emplace(key, Packed{static_cast<std::uint32_t>(pictures_.size()), static_cast<std::uint16_t>(length)});
        pictures_.insert(pictures_.end(), packed, packed + length);
        std::free(packed);
    }
    [[nodiscard]] BakedIcons file() const {
        BakedIcons result;
        std::vector<unsigned char>& out = result.file;
        out = {'F', 'I', 'C', '2'};
        put32(out, kSize);
        put32(out, static_cast<std::uint32_t>(baked_.size()));
        for (const auto& [key, at] : baked_) {
            out.push_back(static_cast<unsigned char>(key.size()));
            out.push_back(static_cast<unsigned char>(key.size() >> 8));
            out.insert(out.end(), key.begin(), key.end());
            put32(out, at.offset);
            out.push_back(static_cast<unsigned char>(at.length));
            out.push_back(static_cast<unsigned char>(at.length >> 8));
        }
        out.insert(out.end(), pictures_.begin(), pictures_.end());
        result.count = baked_.size();
        return result;
    }

private:
    struct Packed {
        std::uint32_t offset;
        std::uint16_t length;
    };
    std::map<std::string, Packed> baked_;  // (sorted: the same file every time)
    std::vector<unsigned char> pictures_;
};

// The registries installed and the creative tabs read. Empty, or what went wrong.
std::string readGame(const std::filesystem::path& root, const std::filesystem::path& cache, std::vector<ItemStack>& stacks) {
    std::string error;
    const auto blocks = BlockRegistry::loadFromGameData(root, cache, error);
    if (!blocks) return "block registry: " + error;
    installBlockRegistry(blocks);
    const auto items = ItemRegistry::loadFromGameData(root, cache, blocks.get(), error);
    if (!items) return "item registry: " + error;
    installItemRegistry(items);
    const auto tabs = CreativeTabs::loadFromGameData(root, *items, error);
    if (!tabs) return "creative tabs: " + error;
    stacks = iconStacks(*tabs, *items);  // (the game's own list, for a set of packs)
    std::set<std::string> seen;
    std::erase_if(stacks, [&](const ItemStack& s) { return s.isEmpty() || !seen.insert(ItemIcons::iconKey(s)).second; });
    return {};
}
}  // namespace

struct PackIconBaker::Drawer {
    Drawer(const std::filesystem::path& root, const ResourceManager::PackList& packs) : resources(root / "assets", packs), models(resources, *currentBlockRegistry()), icons(models) {
        resources.setDataRoot(root);  // (entity-models.json: chests, beds, signs are drawn from the game's entity models)
    }
    ResourceManager resources;
    BlockModels models;
    ItemIcons icons;
};

PackIconBaker::PackIconBaker(std::filesystem::path root, std::filesystem::path cache) : root_(std::move(root)), cache_(std::move(cache)) {}
PackIconBaker::~PackIconBaker() = default;

BakedIcons PackIconBaker::bake(const std::shared_ptr<const ResourceSource>& pack, const std::optional<Image>& picture, std::atomic<int>& done, std::atomic<int>& total, const std::atomic<bool>& cancel) {
    BakedIcons result;
    if (stacks_.empty() && !(result.error = readGame(root_, cache_, stacks_)).empty()) return result;
    if (!game_) game_ = std::make_unique<Drawer>(root_, ResourceManager::PackList{});
    Pictures out;
    if (picture && picture->width > 0 && picture->height > 0) {  // (each dot the average of what it stands for)
        Image small{kSize, kSize, std::vector<unsigned char>(static_cast<std::size_t>(kSize) * kSize * 4)};
        for (int i = 0; i < kSize * kSize * 4; ++i) {
            const int x0 = i / 4 % kSize * picture->width / kSize, y0 = i / 4 / kSize * picture->height / kSize;
            const int x1 = std::max(x0 + 1, (i / 4 % kSize + 1) * picture->width / kSize), y1 = std::max(y0 + 1, (i / 4 / kSize + 1) * picture->height / kSize);
            unsigned long sum = 0;
            for (int y = y0; y < y1; ++y) for (int x = x0; x < x1; ++x) sum += picture->rgba[static_cast<std::size_t>((y * picture->width + x) * 4 + i % 4)];
            small.rgba[static_cast<std::size_t>(i)] = static_cast<unsigned char>(sum / static_cast<unsigned long>((x1 - x0) * (y1 - y0)));
        }
        out.put(kPackPictureKey, small);
    }
    done = 0, total = pack->changesItems() ? static_cast<int>(stacks_.size()) : 0;
    if (pack->changesItems()) {
        Drawer with(root_, {pack});
        for (const ItemStack& s : stacks_) {
            if (cancel.load()) return {};
            const std::string key = ItemIcons::iconKey(s);
            auto plain = plain_.find(key);
            if (plain == plain_.end()) plain = plain_.emplace(key, game_->icons.render(s, kSize)).first;
            const Image image = with.icons.render(s, kSize);
            if (image.width == kSize && image.height == kSize && image.rgba != plain->second.rgba) out.put(key, image);
            ++done;
        }
    }
    return out.file();
}

BakedIcons bakeIcons(const std::filesystem::path& root, const std::filesystem::path& cache, const std::map<std::string, Image>& extra,
                     const ResourceManager::PackList& packs) {
    BakedIcons result;
    std::vector<ItemStack> stacks;
    if (!(result.error = readGame(root, cache, stacks)).empty()) return result;
    ResourceManager resources(root / "assets", packs);
    resources.setDataRoot(root);
    BlockModels models(resources, *currentBlockRegistry());
    ItemIcons icons(models);
    Pictures out;
    for (const auto& [key, image] : extra) {
        if (image.width == kSize && image.height == kSize) out.put(key, image);
    }
    for (const ItemStack& s : stacks) {
        const std::string key = ItemIcons::iconKey(s);
        if (out.has(key)) continue;
        const Image image = icons.render(s, kSize);
        if (image.width == kSize && image.height == kSize) out.put(key, image);
    }
    return out.file();
}

}  // namespace falcon
