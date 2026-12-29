#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <vector>

namespace falcon {

// Decoded 8-bit RGBA image, rows stored top to bottom.
struct Image {
    int width = 0;
    int height = 0;
    std::vector<unsigned char> rgba;

    [[nodiscard]] bool empty() const { return width <= 0 || height <= 0; }
    [[nodiscard]] unsigned char alphaAt(int x, int y) const {
        return rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                     static_cast<std::size_t>(x)) * 4 + 3];
    }
    void flipVertical();
};

// Decodes PNG data (palette / grey / RGB / RGBA are all expanded to RGBA).
// Whether a picture this thread decoded since the last question came back empty for want of memory, not because it is broken.
[[nodiscard]] bool decodeFoundNoRoom();
[[nodiscard]] std::optional<Image> decodePng(const std::vector<unsigned char>& bytes);

// A world's 64x64 picture (icon.png) from the middle square of a drawn frame. `read` gives (x, y, width, height) of it as RGBA with the lowest row first, as
// OpenGL does: as many rows at a time as a quarter of a megabyte holds.
[[nodiscard]] std::vector<unsigned char> worldIcon(int width, int height, const std::function<void(int, int, int, int, unsigned char*)>& read);

bool writePng(const std::filesystem::path& file, int width, int height, const unsigned char* rgba);

}  // namespace falcon
