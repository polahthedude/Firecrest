// The Wii's item icons (icon_baker.hpp), from the game's files on this PC. Falcon's builder (launcher/) makes the same file for a player.
//   falcon_bake_icons <out file> [resource pack folder or .zip ...]  ->  build\cap\wii_icons.bin, copied to sd:/falcon/icons.bin by ports/wii/make_sd.ps1
#include "icon_baker.hpp"

#include "falcon/assets/asset_locator.hpp"

#include "falcon/assets/zip_archive.hpp"
#include "falcon/render/icon_cache.hpp"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <string>

namespace {
//   falcon_bake_icons --each <folder> <resource pack .zip ...>  ->  for each pack the file a console reads its pictures from
int bakeEach(const std::filesystem::path& root, const std::filesystem::path& folder, int count, char** packs) {
    falcon::PackIconBaker baker(root, std::filesystem::temp_directory_path() / "falcon_bake_icons");
    std::filesystem::create_directories(folder);
    for (int i = 0; i < count; ++i) {
        auto zip = falcon::ZipArchive::open(packs[i]);
        if (!zip) {
            std::fprintf(stderr, "no pack at %s\n", packs[i]);
            return 1;
        }
        const std::string name = falcon::packIconFile(zip->stamp());
        const auto png = zip->read("pack.png");
        std::atomic<int> done{0}, total{0};
        const falcon::BakedIcons baked = baker.bake(falcon::makeZipPack(std::move(*zip)), png ? falcon::decodePng(*png) : std::nullopt, done, total, false);
        std::ofstream out(folder / name, std::ios::binary);
        out.write(reinterpret_cast<const char*>(baked.file.data()), static_cast<std::streamsize>(baked.file.size()));
        if (baked.file.empty() || !out) {
            std::fprintf(stderr, "%s: %s\n", packs[i], baked.error.empty() ? "cannot write its file" : baked.error.c_str());
            return 1;
        }
        std::printf("%s: %zu pictures, %.2f MB, in %s\n", packs[i], baked.count, static_cast<double>(baked.file.size()) / 1048576.0, name.c_str());
    }
    return 0;
}
}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fputs("usage: falcon_bake_icons <out file> [resource pack ...]\n", stderr);
        return 2;
    }
    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::fputs("the game's assets were not found\n", stderr);
        return 1;
    }
    if (argc > 3 && std::string(argv[1]) == "--each") return bakeEach(assets.location->root.parent_path(), argv[2], argc - 3, argv + 3);
    falcon::ResourceManager::PackList packs;
    for (int i = 2; i < argc; ++i) {
        const std::filesystem::path pack = argv[i];
        if (std::filesystem::is_directory(pack)) {
            packs.push_back(falcon::makeDirectoryPack(pack));
        } else if (auto zip = falcon::ZipArchive::open(pack)) {
            packs.push_back(falcon::makeZipPack(std::move(*zip)));
        } else {
            std::fprintf(stderr, "no pack at %s\n", argv[i]);
            return 1;
        }
    }
    const falcon::BakedIcons baked = falcon::bakeIcons(assets.location->root.parent_path(), std::filesystem::temp_directory_path() / "falcon_bake_icons", {}, packs);
    if (baked.file.empty()) {
        std::fprintf(stderr, "%s\n", baked.error.c_str());
        return 1;
    }
    std::FILE* f = std::fopen(argv[1], "wb");
    if (f == nullptr || std::fwrite(baked.file.data(), 1, baked.file.size(), f) != baked.file.size()) {
        std::fprintf(stderr, "cannot write %s\n", argv[1]);
        return 1;
    }
    std::fclose(f);
    std::printf("%zu icons, %.1f MB, in %s\n", baked.count, static_cast<double>(baked.file.size()) / 1048576.0, argv[1]);
    return 0;
}
