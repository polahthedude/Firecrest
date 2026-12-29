#include "falcon/ui/menu_colors.hpp"

#include <algorithm>
#include <cstdlib>
#include <new>
#include <optional>

namespace falcon {
namespace {

// The mean colour of a part of a picture, in units of which the picture is `size` across; nothing where it is mostly clear.
std::optional<std::uint32_t> mean(const Image& image, double size, double x0, double y0, double x1, double y1) {
    const double unit = image.width / size;
    const int left = static_cast<int>(x0 * unit), top = static_cast<int>(y0 * unit);
    const int right = std::min(image.width, std::max(left + 1, static_cast<int>(x1 * unit))), foot = std::min(image.height, std::max(top + 1, static_cast<int>(y1 * unit)));
    std::uint64_t sum[4] = {}, count = 0;
    for (int y = top; y < foot; ++y) {
        for (int x = left; x < right; ++x, ++count) {
            const unsigned char* p = &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4];
            for (int i = 0; i < 3; ++i) sum[i] += static_cast<std::uint64_t>(p[i]) * p[3];
            sum[3] += p[3];
        }
    }
    if (count == 0 || sum[3] < count * 128) return std::nullopt;
    std::uint32_t out = 0xFFu;
    for (int i = 0; i < 3; ++i) out = out << 8 | static_cast<std::uint32_t>((sum[i] + sum[3] / 2) / sum[3]);
    return out;
}

std::uint32_t mix(std::uint32_t a, std::uint32_t b, double part) {
    std::uint32_t out = 0xFFu;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const double from = a >> shift & 0xFF, to = b >> shift & 0xFF;
        out = out << 8 | static_cast<std::uint32_t>(from + (to - from) * part + 0.5);
    }
    return out;
}

std::uint32_t dimmed(std::uint32_t c, double part) { return mix(0xFF000000u, c, part); }

int brightness(std::uint32_t c) { return static_cast<int>((c >> 16 & 0xFF) * 30 + (c >> 8 & 0xFF) * 59 + (c & 0xFF) * 11) / 100; }

}  // namespace

MenuColors menuColorsOf(const Image& image, int slotY) {
    MenuColors c;
    // ponytail: a see-through panel (a pack of glass menus) keeps the game's greys; ours are drawn in layers that would show through each other.
    const auto panel = mean(image, 256, 3, 20, 6, 120);
    if (!panel) return c;
    c.pack = true;
    c.panel = *panel;
    c.edge = mean(image, 256, 0, 20, 1, 120).value_or(c.panel);
    c.light = mean(image, 256, 1, 20, 3, 120).value_or(c.panel);
    c.dark = mean(image, 256, 173, 60, 175, 120).value_or(c.panel);
    c.slotDark = mean(image, 256, 7, slotY + 2, 8, slotY + 14).value_or(c.dark);
    c.slot = mean(image, 256, 9, slotY + 2, 23, slotY + 14).value_or(c.panel);
    c.slotLight = mean(image, 256, 24, slotY + 4, 25, slotY + 16).value_or(c.light);
    c.box = mix(c.panel, c.slot, 0.5);
    if (brightness(c.panel) < 110) c.ink = 0xFFAAAAAAu;
    c.faint = mix(c.panel, c.ink, 0.65);
    c.mark = mix(c.panel, c.ink, 0.5);
    c.shut = dimmed(c.panel, 0.79), c.shutLight = dimmed(c.light, 0.82), c.shutDark = dimmed(c.dark, 0.82);
    c.cell = dimmed(c.panel, 0.72), c.cellLight = dimmed(c.light, 0.75), c.cellDark = dimmed(c.dark, 0.82);
    c.key = mix(c.panel, c.light, 0.3), c.keyLight = mix(c.light, 0xFFFFFFFFu, 0.15), c.keyDark = c.dark;
    c.tickBox = c.slot;
    return c;
}

void tickColorsOf(MenuColors& colors, const Image& empty, const Image& ticked) {
    const auto box = mean(empty, 20, 5, 5, 15, 15);
    if (!box || empty.width != ticked.width || empty.height != ticked.height) return;
    colors.tickBox = *box;
    Image tick = ticked;  // (what is only on the ticked one)
    std::size_t left = 0;
    for (std::size_t i = 0; i + 3 < tick.rgba.size(); i += 4) {
        int off = 0;
        for (std::size_t k = 0; k < 3; ++k) off = std::max(off, std::abs(int{ticked.rgba[i + k]} - int{empty.rgba[i + k]}));
        if (off < 64 || ticked.rgba[i + 3] < 128) continue;
        std::copy_n(ticked.rgba.begin() + static_cast<std::ptrdiff_t>(i), 4, tick.rgba.begin() + static_cast<std::ptrdiff_t>(4 * left++));
    }
    if (left == 0) return;
    tick.rgba.resize(4 * left);
    tick.width = static_cast<int>(left), tick.height = 1;
    if (const auto c = mean(tick, 1, 0, 0, 1, 1)) colors.tick = *c, colors.tickEdge = dimmed(*c, 0.23);
}

MenuColors menuColorsFrom(const ResourceManager& resources) {
    const auto at = [](const char* path) { return ResourceLocation("minecraft", std::string("textures/gui/") + path + ".png"); };
    const auto changed = [&](const char* path) { return !resources.providers(at(path)).empty(); };
    const auto picture = [&](const char* path) -> std::optional<Image> {
        const auto bytes = resources.readBytes(at(path));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    MenuColors c;
    try {
        const bool chest = changed("container/generic_54");
        if (chest || changed("container/inventory")) {
            if (const auto image = picture(chest ? "container/generic_54" : "container/inventory")) c = menuColorsOf(*image, chest ? 17 : 83);
        }
        if (changed("sprites/widget/checkbox") || changed("sprites/widget/checkbox_selected")) {
            const auto empty = picture("sprites/widget/checkbox"), ticked = picture("sprites/widget/checkbox_selected");
            if (empty && ticked) tickColorsOf(c, *empty, *ticked);
        }
    } catch (const std::bad_alloc&) {  // (a pack with huge pictures on a console: the menus stay as they are)
        c = {};
    }
    c.button = changed("sprites/widget/button_highlighted");
    c.slider = changed("sprites/widget/slider_highlighted");
    c.field = changed("sprites/widget/text_field");
    c.tooltip = changed("sprites/tooltip/background");
    return c;
}

}  // namespace falcon
