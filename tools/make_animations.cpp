// Writes keyframe-animations.txt, the mobs' keyframed animations out of the game's client .jar (animation_reader.hpp), into the game data
// folder the PC game reads. Firecrest Builder and falcon_fetch_game make the same file themselves.
//   falcon_make_animations <client .jar> <data folder>\keyframe-animations.txt
#include "animation_reader.hpp"

#include "falcon/assets/zip_archive.hpp"

#include <cstdio>
#include <fstream>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fputs("usage: falcon_make_animations <client .jar> <out file>\n", stderr);
        return 2;
    }
    std::string error = "it could not be opened";
    const auto jar = falcon::ZipArchive::open(argv[1]);
    const auto text = jar ? falcon::readAnimations(*jar, error) : std::nullopt;
    if (!text || text->empty()) {
        std::fprintf(stderr, "no animations in %s: %s\n", argv[1], error.c_str());
        return 1;
    }
    std::ofstream out(argv[2], std::ios::binary);
    out << *text;
    if (!out.flush()) return std::fprintf(stderr, "cannot write %s\n", argv[2]), 1;
    std::printf("%zu bytes in %s\n", text->size(), argv[2]);
    return 0;
}
