#include "falcon/assets/image.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>
#include <cstring>
#include <atomic>
#include <new>

// The decoder's memory comes from operator new, not malloc: on the Wii that is what lets the main thread's reserve go (ports/wii/game.cpp). A villager's
// screen could not decode its 256 KB picture in a heap full of holes, and that ended the game (real Wii, 2026-12-24).
namespace {
#ifdef FALCON_CONSOLE
std::atomic<bool> noRoom{false};  // (no thread_local on the Wii; another thread's failure at most has a picture asked for twice)
#else
thread_local bool noRoom = false;
#endif
// (a picture that could not be decoded for want of memory is not a broken one)
void* got(std::size_t n) {
    void* const p = ::operator new(n, std::nothrow);
    if (p == nullptr) noRoom = true;
    return p;
}
void* grown(void* p, std::size_t had, std::size_t n) {
    void* const q = got(n);
    if (q == nullptr) return nullptr;  // (p stays, as with realloc)
    if (p != nullptr) std::memcpy(q, p, std::min(had, n));
    ::operator delete(p);
    return q;
}
}  // namespace
#define STBI_MALLOC(n) got(n)
#define STBI_REALLOC_SIZED(p, had, n) grown(p, had, n)
#define STBI_FREE(p) ::operator delete(p)

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include <stb_image.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include "falcon/util/log.hpp"

#include <fstream>

namespace falcon {

void Image::flipVertical() {
    const std::size_t stride = static_cast<std::size_t>(width) * 4;
    for (int y = 0; y < height / 2; ++y) {
        auto* top = rgba.data() + static_cast<std::size_t>(y) * stride;
        auto* bottom = rgba.data() + static_cast<std::size_t>(height - 1 - y) * stride;
        std::swap_ranges(top, top + stride, bottom);
    }
}

bool decodeFoundNoRoom() {
    const bool was = noRoom;
    noRoom = false;
    return was;
}

std::optional<Image> decodePng(const std::vector<unsigned char>& bytes) {
    int w = 0;
    int h = 0;
    int channels = 0;
    unsigned char* data = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &w,
                                                &h, &channels, 4);
    if (data == nullptr) return std::nullopt;
    Image img;
    img.width = w;
    img.height = h;
    img.rgba.assign(data, data + static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    stbi_image_free(data);
    return img;
}

std::vector<unsigned char> worldIcon(int width, int height, const std::function<void(int, int, int, int, unsigned char*)>& read) {
    constexpr int kSize = 64;
    const int side = std::min(width, height), left = (width - side) / 2, bottom = (height - side) / 2;
    std::vector<unsigned char> icon(static_cast<std::size_t>(kSize * kSize * 4), 255);
    if (side < kSize) return icon;
    const int most = std::max(1, 256 * 1024 / (side * 4) * kSize / side);  // (rows of the icon at a time)
    std::vector<unsigned char> part;
    for (int first = 0; first < kSize; first += most) {
        const int from = first * side / kSize, to = std::min(kSize, first + most) * side / kSize;
        part.resize(static_cast<std::size_t>(side) * static_cast<std::size_t>(to - from) * 4);
        read(left, bottom + from, side, to - from, part.data());
        for (int row = first; row < std::min(kSize, first + most); ++row) {
            for (int column = 0; column < kSize; ++column) {
                const int x0 = column * side / kSize, x1 = (column + 1) * side / kSize, y0 = row * side / kSize, y1 = (row + 1) * side / kSize;
                for (int c = 0; c < 3; ++c) {
                    int sum = 0;
                    for (int y = y0; y < y1; ++y)
                        for (int x = x0; x < x1; ++x) sum += part[static_cast<std::size_t>(((y - from) * side + x) * 4 + c)];
                    icon[static_cast<std::size_t>(((kSize - 1 - row) * kSize + column) * 4 + c)] = static_cast<unsigned char>(sum / ((x1 - x0) * (y1 - y0)));
                }
            }
        }
    }
    return icon;
}

bool writePng(const std::filesystem::path& file, int width, int height,
              const unsigned char* rgba) {
    std::ofstream out(file, std::ios::binary);
    if (!out) return false;
    const auto sink = [](void* context, void* data, int size) {
        static_cast<std::ofstream*>(context)->write(static_cast<const char*>(data), size);
    };
    const bool encoded = stbi_write_png_to_func(sink, &out, width, height, 4, rgba, width * 4) != 0;
    if (!encoded || !out.good()) falcon::log::line("png %s: %s\n", file.string().c_str(), !encoded ? "could not be encoded (out of memory?)" : "could not be written");
    return encoded && out.good();
}

}  // namespace falcon
