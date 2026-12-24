// What the chunk engine's code did in a run, for the compiler (built only with -DFALCON_WII_PROFILE=RECORD; see CMakeLists.txt): written to
// sd:/falcon/engine.gcov when the game ends, as the stream `powerpc-eabi-gcov-tool merge-stream` splits into .gcda files.
extern "C" {  // (the header leaves it out for these)
#include <gcov.h>
}

#include <cstdio>
#include <cstdlib>

extern "C" const struct gcov_info* const __start_gcov_info[];
extern "C" const struct gcov_info* const __stop_gcov_info[];

void writeEngineProfile() {
    std::FILE* out = std::fopen("sd:/falcon/engine.gcov", "wb");
    if (out == nullptr) return;
    const auto write = [](const void* data, unsigned length, void* file) { std::fwrite(data, 1, length, static_cast<std::FILE*>(file)); };
    for (const struct gcov_info* const* info = __start_gcov_info; info != __stop_gcov_info; ++info) {
        const auto name = [](const char* file, void* to) {
            __gcov_filename_to_gcfn(file, [](const void* data, unsigned length, void* f) { std::fwrite(data, 1, length, static_cast<std::FILE*>(f)); }, to);
        };
        __gcov_info_to_gcda(*info, name, write, [](unsigned n, void*) -> void* { return std::malloc(n); }, out);
    }
    std::fclose(out);
}
