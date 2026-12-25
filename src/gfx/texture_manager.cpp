#include "falcon/gfx/texture_manager.hpp"

#include "falcon/util/log.hpp"

#include <new>
#include <stdexcept>

namespace falcon {

ResourceLocation TextureManager::locationOf(const std::string& path) {
    return ResourceLocation("minecraft", "textures/" + path);
}

std::optional<Image> TextureManager::decode(const ResourceManager& resources, const std::string& path) {
    const auto bytes = resources.readBytes(locationOf(path));
    if (!bytes) return std::nullopt;
    return decodePng(*bytes);
}

const Texture2D& TextureManager::get(const std::string& path) {
    if (const auto it = cache_.find(path); it != cache_.end()) return *it->second;

    // ponytail: after one failure every picture not loaded yet waits out the second, not only that one.
    const auto now = std::chrono::steady_clock::now();
    if (blank_ == nullptr || now >= retryAt_) {
        const ResourceLocation loc = locationOf(path);
        try {
            const auto bytes = resources_.readBytes(loc);
            if (!bytes) throw std::runtime_error("missing texture " + loc.toString());
            if (const auto image = decodePng(*bytes)) {
                auto texture = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
                return *cache_.emplace(path, std::move(texture)).first->second;
            }
        } catch (const std::bad_alloc&) {
        }
        log::line("texture %s could not be decoded (no memory, or a broken file): left out, tried again in a second\n", loc.toString().c_str());
        retryAt_ = now + std::chrono::seconds(1);
    }
    if (blank_ == nullptr) blank_ = std::make_unique<Texture2D>(Image{1, 1, {0, 0, 0, 0}}, FilterMode::Nearest);
    return *blank_;
}

void TextureManager::add(const std::string& path, const Image& image) {
    cache_[path] = std::make_unique<Texture2D>(image, FilterMode::Nearest);
}

std::vector<std::string> TextureManager::keys() const {
    std::vector<std::string> keys;
    keys.reserve(cache_.size());
    for (const auto& entry : cache_) keys.push_back(entry.first);
    return keys;
}

bool TextureManager::replace(const std::string& path, Texture2D& fresh) {
    const auto it = cache_.find(path);
    if (it == cache_.end()) return false;
    it->second->swap(fresh);
    return true;
}

}  // namespace falcon
