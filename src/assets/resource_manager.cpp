#include "falcon/assets/resource_manager.hpp"
#include "falcon/assets/file_bundle.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

namespace falcon {
namespace fs = std::filesystem;

ResourceManager::ResourceManager(fs::path assetsRoot, PackList packs)
    : root_(std::move(assetsRoot)), dataRoot_(root_.parent_path()), packs_(std::make_shared<const PackList>(std::move(packs))) {}

ResourceManager::ResourceManager(const ResourceManager& other)
    : root_(other.root_), dataRoot_(other.dataRoot_), packs_(other.snapshot()) {}

ResourceManager::Snapshot ResourceManager::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return packs_;
}

ResourceManager::PackList ResourceManager::packs() const { return *snapshot(); }

void ResourceManager::setPacks(PackList packs) {
    auto fresh = std::make_shared<const PackList>(std::move(packs));
    std::lock_guard<std::mutex> lock(mutex_);
    packs_ = std::move(fresh);
}

fs::path ResourceManager::resolve(const ResourceLocation& loc) const {
    return root_ / loc.ns / fs::path(loc.path);
}

namespace {

std::optional<std::vector<unsigned char>> readFile(const fs::path& file) { return readWholeFile(file); }

}  // namespace

bool ResourceManager::exists(const ResourceLocation& loc) const {
    for (const auto& pack : *snapshot()) {
        if (pack->contains(loc)) return true;
    }
    return bundle::isFile(resolve(loc));
}

std::optional<std::vector<unsigned char>> ResourceManager::readBytes(const ResourceLocation& loc) const {
    const Snapshot packs = snapshot();
    for (auto it = packs->rbegin(); it != packs->rend(); ++it) {  // highest priority first
        if (auto bytes = (*it)->read(loc)) return bytes;
    }
    return readFile(resolve(loc));
}

std::optional<std::string> ResourceManager::readText(const ResourceLocation& loc) const {
    const auto bytes = readBytes(loc);
    if (!bytes) return std::nullopt;
    return std::string(bytes->begin(), bytes->end());
}

void ResourceManager::forEachCopy(const ResourceLocation& loc, const std::function<void(const std::vector<unsigned char>&)>& use) const {
    if (const auto base = readFile(resolve(loc))) use(*base);
    for (const auto& pack : *snapshot()) {
        if (const auto bytes = pack->read(loc)) use(*bytes);
    }
}

std::vector<const void*> ResourceManager::providers(const ResourceLocation& loc) const {
    std::vector<const void*> who;
    for (const auto& pack : *snapshot()) {
        if (pack->contains(loc)) who.push_back(pack.get());
    }
    return who;
}

}  // namespace falcon
