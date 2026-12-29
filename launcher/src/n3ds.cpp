#include "n3ds.hpp"

#include "romfs.hpp"
#include "sha1.hpp"
#include "util.hpp"

namespace launcher {

namespace fs = std::filesystem;

namespace {
std::vector<unsigned char> bytesOf(const std::string& s) { return {s.begin(), s.end()}; }
}  // namespace

Result<N3dsData> n3dsData(const MenuLook& look, bool music, const GameContent& content, const fs::path& work, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<N3dsData>;
    auto files = gameDataFiles(look, content, work, progress, cancel);
    if (!files) return R::fail(files.error);
    std::vector<PackageFile> packed;
    std::string tables;
    for (PackageFile& f : *files) {
        // (in the file: data/, icons.bin and falcon_cache/, from which the game copies the tables to where it can write)
        if (f.gone || f.name.starts_with("falcon/cache/") || (!music && f.name.starts_with("falcon/data/assets/minecraft/sounds/music/game/"))) continue;
        constexpr std::string_view kTables = "falcon/game/falcon_cache/";
        if (f.name.starts_with(kTables)) f.name.erase(0, 12), tables += sha256FileHex(f.from);
        else f.name.erase(0, 7);
        packed.push_back(std::move(f));
    }
    packed.push_back({"falcon_cache/id", bytesOf(sha256Hex(tables)), {}, false});
    packed.push_back({"falcon_options.txt", bytesOf("renderDistance:6\n"), {}, false});
    N3dsData data;
    data.file = work / "3ds" / "data.romfs";
    if (const auto written = writeRomfs(packed, data.file, progress, cancel); !written) return R::fail(written.error);
    data.id = sha256FileHex(data.file);
    return data.id.empty() ? R::fail("disk", "Could not read " + narrow(data.file.wstring()) + ".") : R::success(std::move(data));
}

std::vector<PackageFile> n3dsPackage(const Blob& game, const N3dsData& data) {
    std::vector<PackageFile> files;
    files.push_back({std::string("3ds/") + kN3dsProgram, std::vector<unsigned char>(game.data, game.data + game.size), {}, false});
    files.push_back({"3ds/falcon/data.romfs", {}, data.file, false});
    files.push_back({"3ds/falcon/data.romfs.id", bytesOf(data.id), {}, false});
    return files;
}

}  // namespace launcher
