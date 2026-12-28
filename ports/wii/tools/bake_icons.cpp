// The Wii's item icons (icon_baker.hpp), from the game's files on this PC. Falcon's builder (launcher/) makes the same file for a player.
//   falcon_bake_icons <out file> [resource pack folder or .zip ...]  ->  build\cap\wii_icons.bin, copied to sd:/falcon/icons.bin by ports/wii/make_sd.ps1
#include "icon_baker.hpp"

#include "falcon/assets/asset_locator.hpp"

#include <cstdio>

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
