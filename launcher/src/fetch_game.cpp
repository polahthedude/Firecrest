// falcon_fetch_game <folder> <launcher/tables/GameTables.java>: Minecraft's files from Mojang, as the builder gets them, laid out in <folder>\<version> as the PC
// game takes them (--data, and assets/ in it): the checks of the world generator against the game's own data need them (CI).
#include "game_files.hpp"

#include "tables.hpp"
#include "util.hpp"

#include <cstdio>

int main(int argc, char** argv) {
    using namespace launcher;
    if (argc != 3) {
        std::fputs("usage: falcon_fetch_game <folder> <GameTables.java>\n", stderr);
        return 2;
    }
    std::string tables;
    if (!readFile(argv[2], tables)) {
        std::fprintf(stderr, "cannot read %s\n", argv[2]);
        return 1;
    }
    const auto http = makeSystemHttpClient("FirecrestBuilder/" FALCON_LAUNCHER_VERSION);
    GameFiles files(*http, argv[1], tableMaker(*http, std::filesystem::path(argv[1]) / "tables", {reinterpret_cast<const unsigned char*>(tables.data()), tables.size()}));
    const std::atomic<bool> cancel{false};
    const auto content = files.prepare(nullptr, nullptr, cancel);
    if (!content) {
        std::fprintf(stderr, "%s\n", content.error.message.c_str());
        return 1;
    }
    for (const auto& [name, from] : content->objects) {
        std::error_code ec;
        const auto to = content->root / "assets" / name;
        std::filesystem::create_directories(to.parent_path(), ec);
        std::filesystem::copy_file(from, to, std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) {
            std::fprintf(stderr, "cannot write %s\n", to.string().c_str());
            return 1;
        }
    }
    std::printf("%s: %zu sounds\n", content->root.string().c_str(), content->objects.size());
    return 0;
}
