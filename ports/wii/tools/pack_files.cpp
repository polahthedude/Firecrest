// The game's small files in one (falcon/assets/file_bundle.hpp), from a data folder on this PC. Firecrest Builder makes the same for a player.
//   falcon_pack_files <the folder with data/ and assets/> <out file>  ->  <card>/falcon/data/files.fcb
#include "falcon/assets/file_bundle.hpp"

#include <cstdio>

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fputs("usage: falcon_pack_files <data folder> <out file>\n", stderr);
        return 2;
    }
    const falcon::bundle::Made made = falcon::bundle::makeOf(argv[1]);
    if (made.bytes.empty()) {
        std::fprintf(stderr, "%s\n", made.error.c_str());
        return 1;
    }
    std::FILE* f = std::fopen(argv[2], "wb");
    if (f == nullptr || std::fwrite(made.bytes.data(), 1, made.bytes.size(), f) != made.bytes.size()) {
        std::fprintf(stderr, "cannot write %s\n", argv[2]);
        return 1;
    }
    std::fclose(f);
    std::printf("%zu files, %.1f MB, in %s\n", made.names.size(), static_cast<double>(made.bytes.size()) / 1048576.0, argv[2]);
    return 0;
}
