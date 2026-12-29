#include "falcon/assets/resource_source.hpp"
#include "falcon/assets/file_bundle.hpp"
#include "falcon/util/log.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <fstream>
#include <system_error>
#include <thread>

namespace falcon {
namespace fs = std::filesystem;

namespace {
std::atomic<int> slowBy{0};
std::thread::id slowThread;  // (written before slowBy leaves 0)
}  // namespace

void slowReadsOfThisThread(int ms) {
    if (ms == slowBy.load()) return;
    slowThread = std::this_thread::get_id();
    slowBy = ms;
}

std::optional<std::vector<unsigned char>> readWholeFile(const fs::path& file) {
    if (auto bundled = bundle::read(file)) return bundled;
    if (bundle::missing(file)) return std::nullopt;
    bundle::countLoose();
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (const int ms = slowBy.load(std::memory_order_acquire); ms > 0 && std::this_thread::get_id() == slowThread) {
        log::line("slow read: %s%s\n", file.string().c_str(), in ? "" : " (not there)");
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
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
    explicit DirectoryPack(fs::path root) : root_(std::move(root)) {
        std::error_code ec;
        for (const char* folder : kItemFolders) changesItems_ = changesItems_ || fs::is_directory(root_ / folder, ec);
    }

    bool contains(const ResourceLocation& loc) const override {
        std::error_code ec;
        return fs::is_regular_file(path(loc), ec);
    }

    std::optional<std::vector<unsigned char>> read(const ResourceLocation& loc) const override {
        return readWholeFile(path(loc));
    }

    bool changesItems() const override { return changesItems_; }  // (asked for every frame)

    std::vector<std::string> namespaces() const override {
        std::vector<std::string> out;
        std::error_code ec;
        for (fs::directory_iterator it(root_ / "assets", ec), end; !ec && it != end; it.increment(ec)) out.push_back(it->path().filename().string());
        return out;
    }

    std::string stamp() const override {
        std::error_code ec;
        std::uintmax_t files = 0, bytes = 0;
        long long newest = 0;
        for (fs::recursive_directory_iterator it(root_ / "assets", ec), end; !ec && it != end; it.increment(ec)) {
            std::error_code ignored;
            if (!it->is_regular_file(ignored)) continue;
            ++files;
            bytes += it->file_size(ignored);
            newest = std::max(newest, writtenSecond(it->path()));
        }
        return root_.filename().string() + "|" + std::to_string(files) + "|" + std::to_string(bytes) + "|" + std::to_string(newest);
    }

private:
    [[nodiscard]] fs::path path(const ResourceLocation& loc) const {
        return root_ / "assets" / loc.ns / fs::path(loc.path);
    }

    fs::path root_;
    bool changesItems_ = false;
};

class ZipPack final : public ResourceSource {
public:
    explicit ZipPack(ZipArchive zip) : zip_(std::move(zip)) {
        // Both once: the names are read off the card, and the game asked for them every frame.
        (void)zip_.anyEntry([&](const std::string& name) {
            const std::size_t end = name.starts_with("assets/") ? name.find('/', 7) : std::string::npos;
            if (end == std::string::npos) return false;
            if (std::find(namespaces_.begin(), namespaces_.end(), name.substr(7, end - 7)) == namespaces_.end()) namespaces_.push_back(name.substr(7, end - 7));
            for (const char* folder : kItemFolders) changesItems_ = changesItems_ || (name.starts_with(folder) && !name.ends_with('/'));
            return false;
        });
    }

    bool contains(const ResourceLocation& loc) const override { return zip_.contains(name(loc)); }

    std::string stamp() const override { return zip_.stamp(); }

    std::vector<std::string> namespaces() const override { return namespaces_; }

    std::optional<std::vector<unsigned char>> read(const ResourceLocation& loc) const override {
        return zip_.read(name(loc));
    }

    bool changesItems() const override { return changesItems_; }

private:
    [[nodiscard]] static std::string name(const ResourceLocation& loc) {
        return "assets/" + loc.ns + "/" + loc.path;
    }

    ZipArchive zip_;
    std::vector<std::string> namespaces_;
    bool changesItems_ = false;
};

}  // namespace

std::shared_ptr<const ResourceSource> makeDirectoryPack(fs::path packRoot) {
    return std::make_shared<DirectoryPack>(std::move(packRoot));
}

std::shared_ptr<const ResourceSource> makeZipPack(ZipArchive zip) {
    return std::make_shared<ZipPack>(std::move(zip));
}

}  // namespace falcon
