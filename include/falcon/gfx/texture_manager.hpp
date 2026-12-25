#pragma once

#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/texture.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

// Loads and caches PNG textures from <ns>/textures/<path>. Textures use nearest filtering,
// like the reference game's default GUI textures.
class TextureManager {
public:
    explicit TextureManager(const ResourceManager& resources) : resources_(resources) {}

    // `path` is relative to textures/, e.g. "gui/title/logo.png". Throws if missing. One that cannot be decoded (no memory for it, or a broken
    // file) is a clear picture for now and is tried again a second later.
    [[nodiscard]] const Texture2D& get(const std::string& path);

    // Registers a texture built in code under `path`, replacing any cached one. Call before the
    // texture is first drawn (references from get() are invalidated for that path).
    void add(const std::string& path, const Image& image);

    // ---- reloading resources (see ResourceReloader) ----
    // The paths loaded so far.
    [[nodiscard]] std::vector<std::string> keys() const;
    // Where a path's PNG comes from, so a reload can tell whether a resource pack changes it.
    [[nodiscard]] static ResourceLocation locationOf(const std::string& path);
    // Decodes a texture without touching GL or the cache (safe on any thread).
    [[nodiscard]] static std::optional<Image> decode(const ResourceManager& resources, const std::string& path);
    // Swaps `fresh` into the cached texture for `path`; the Texture2D object keeps its address, so
    // references from get() stay valid. False if `path` is not cached.
    bool replace(const std::string& path, Texture2D& fresh);

private:
    const ResourceManager& resources_;
    std::unordered_map<std::string, std::unique_ptr<Texture2D>> cache_;
    std::unique_ptr<Texture2D> blank_;  // (what get() gives for one that did not decode)
    std::chrono::steady_clock::time_point retryAt_{};
};

}  // namespace falcon
