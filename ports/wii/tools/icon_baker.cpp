#include "icon_baker.hpp"

#include "falcon/assets/resource_manager.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/icon_cache.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"

#include <cstdlib>

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);  // (stb_image_write)

namespace falcon {

namespace {
void put32(std::vector<unsigned char>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<unsigned char>(v >> (8 * i)));
}
}  // namespace

BakedIcons bakeIcons(const std::filesystem::path& root, const std::filesystem::path& cache, const std::map<std::string, Image>& extra,
                     const ResourceManager::PackList& packs) {
    constexpr int kSize = 32;  // (ItemIcons::kMaxSize on the Wii: 16 * its GUI scale of 2)
    BakedIcons result;
    std::string error;
    const auto blocks = BlockRegistry::loadFromGameData(root, cache, error);
    if (!blocks) {
        result.error = "block registry: " + error;
        return result;
    }
    installBlockRegistry(blocks);
    const auto items = ItemRegistry::loadFromGameData(root, cache, blocks.get(), error);
    if (!items) {
        result.error = "item registry: " + error;
        return result;
    }
    installItemRegistry(items);
    const auto tabs = CreativeTabs::loadFromGameData(root, *items, error);
    if (!tabs) {
        result.error = "creative tabs: " + error;
        return result;
    }
    ResourceManager resources(root / "assets", packs);
    resources.setDataRoot(root);  // (entity-models.json: chests, beds, signs are drawn from the game's entity models)
    BlockModels models(resources, *blocks);
    ItemIcons icons(models);

    const std::vector<ItemStack> stacks = iconStacks(*tabs, *items);  // (the game's own list, for a set of packs)
    struct Packed {
        std::uint32_t offset;
        std::uint16_t length;
    };
    std::map<std::string, Packed> baked;  // (sorted: the same file every time)
    std::vector<unsigned char> pictures;
    const auto put = [&](const std::string& key, const Image& image) {
        std::vector<unsigned char> rgba = image.rgba;
        int length = 0;
        unsigned char* const packed = stbi_zlib_compress(rgba.data(), static_cast<int>(rgba.size()), &length, 8);
        baked.emplace(key, Packed{static_cast<std::uint32_t>(pictures.size()), static_cast<std::uint16_t>(length)});
        pictures.insert(pictures.end(), packed, packed + length);
        std::free(packed);
    };
    for (const auto& [key, image] : extra) {
        if (image.width == kSize && image.height == kSize) put(key, image);
    }
    for (const ItemStack& s : stacks) {
        if (s.isEmpty()) continue;
        const std::string key = ItemIcons::iconKey(s);
        if (baked.contains(key)) continue;
        const Image image = icons.render(s, kSize);
        if (image.width != kSize || image.height != kSize) continue;
        put(key, image);
    }

    std::vector<unsigned char>& out = result.file;
    out = {'F', 'I', 'C', '2'};
    put32(out, kSize);
    put32(out, static_cast<std::uint32_t>(baked.size()));
    for (const auto& [key, at] : baked) {
        out.push_back(static_cast<unsigned char>(key.size()));
        out.push_back(static_cast<unsigned char>(key.size() >> 8));
        out.insert(out.end(), key.begin(), key.end());
        put32(out, at.offset);
        out.push_back(static_cast<unsigned char>(at.length));
        out.push_back(static_cast<unsigned char>(at.length >> 8));
    }
    out.insert(out.end(), pictures.begin(), pictures.end());
    result.count = baked.size();
    return result;
}

}  // namespace falcon
