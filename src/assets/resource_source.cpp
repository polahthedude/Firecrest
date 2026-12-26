#include "falcon/assets/resource_source.hpp"

#include <algorithm>
#include <fstream>
#include <system_error>

namespace falcon {
namespace fs = std::filesystem;

std::optional<std::vector<unsigned char>> readWholeFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) return std::nullopt;
    const auto size = static_cast<std::streamoff>(in.tellg());
    std::vector<unsigned char> bytes(size > 0 ? static_cast<std::size_t>(size) : 0);
    in.seekg(0);
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    bytes.resize(static_cast<std::size_t>(std::max<std::streamsize>(in.gcount(), 0)));
    return bytes;
}

namespace {

constexpr const char* kItemFolders[] = {"assets/minecraft/items/", "assets/minecraft/models/", "assets/minecraft/blockstates/", "assets/minecraft/textures/item/",
                                        "assets/minecraft/textures/block/", "assets/minecraft/textures/entity/"};

class DirectoryPack final : public ResourceSource {
public:
    explicit DirectoryPack(fs::path root) : root_(std::move(root)) {}

    bool contains(const ResourceLocation& loc) const override {
        std::error_code ec;
        return fs::is_regular_file(path(loc), ec);
    }

    std::optional<std::vector<unsigned char>> read(const ResourceLocation& loc) const override {
        return readWholeFile(path(loc));
    }

    bool changesItems() const override {
        std::error_code ec;
        for (const char* folder : kItemFolders)
            if (fs::is_directory(root_ / folder, ec)) return true;
        return false;
    }

private:
    [[nodiscard]] fs::path path(const ResourceLocation& loc) const {
        return root_ / "assets" / loc.ns / fs::path(loc.path);
    }

    fs::path root_;
};

class ZipPack final : public ResourceSource {
public:
    explicit ZipPack(ZipArchive zip) : zip_(std::move(zip)) {}

    bool contains(const ResourceLocation& loc) const override { return zip_.contains(name(loc)); }

    std::optional<std::vector<unsigned char>> read(const ResourceLocation& loc) const override {
        return zip_.read(name(loc));
    }

    bool changesItems() const override {
        return zip_.anyEntry([](const std::string& name) {
            for (const char* folder : kItemFolders)
                if (name.starts_with(folder) && !name.ends_with('/')) return true;
            return false;
        });
    }

private:
    [[nodiscard]] static std::string name(const ResourceLocation& loc) {
        return "assets/" + loc.ns + "/" + loc.path;
    }

    ZipArchive zip_;
};

}  // namespace

std::shared_ptr<const ResourceSource> makeDirectoryPack(fs::path packRoot) {
    return std::make_shared<DirectoryPack>(std::move(packRoot));
}

std::shared_ptr<const ResourceSource> makeZipPack(ZipArchive zip) {
    return std::make_shared<ZipPack>(std::move(zip));
}

}  // namespace falcon
