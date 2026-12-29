#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"

#include <cstdint>

namespace falcon {

// The colours the console look draws its panels, slots, tabs and scroll bars in. As they stand they are the game's own (what its container
// pictures show). A resource pack that redraws those pictures changes them: they are read from the pack's (menuColorsFrom), so the menus made of
// fills go dark with a dark pack. Set at the start and whenever other packs come on (ResourceReloader).
struct MenuColors {
    bool pack = false;  // a pack redraws the containers
    std::uint32_t panel = 0xFFC6C6C6u, light = 0xFFFFFFFFu, dark = 0xFF555555u, edge = 0xFF000000u;
    std::uint32_t slot = 0xFF8B8B8Bu, slotLight = 0xFFFFFFFFu, slotDark = 0xFF373737u;
    std::uint32_t box = 0xFFA9A9A9u;  // a wide sunken box, between the panel and a slot
    // Words on a panel. The game writes them all in 0x404040, which GuiGraphics::text turns into this: what dark packs do with a text shader.
    std::uint32_t ink = 0xFF404040u;
    std::uint32_t faint = 0xFF707070u, mark = 0xFF9A9A9Au;                                  // less important words; an arrow in a box
    std::uint32_t shut = 0xFF9C9C9Cu, shutLight = 0xFFD0D0D0u, shutDark = 0xFF464646u;       // a tab that is not the open one
    std::uint32_t cell = 0xFF8E8E8Eu, cellLight = 0xFFC0C0C0u, cellDark = 0xFF464646u;       // the same on a second screen
    std::uint32_t key = 0xFF9F8F6Cu, keyLight = 0xFFC8B68Cu, keyDark = 0xFF6A5C40u;          // the keyboard's
    std::uint32_t tickBox = 0xFF8B8B8Bu, tick = 0xFFFFFF40u, tickEdge = 0xFF3A3A00u;
    // The pack has a picture of its own for these, drawn instead of our way of showing it.
    bool button = false, slider = false, field = false, tooltip = false;  // (button and slider: the one under the pointer)
};

inline MenuColors menuColors;

[[nodiscard]] MenuColors menuColorsFrom(const ResourceManager& resources);
// From a container's picture (256 x 256 units at any size), the first of its slots' squares at y `slotY`; as they stand where it shows no panel.
[[nodiscard]] MenuColors menuColorsOf(const Image& container, int slotY);
// The box and the tick, from the pictures of an empty and a ticked one.
void tickColorsOf(MenuColors& colors, const Image& empty, const Image& ticked);

[[nodiscard]] constexpr std::uint32_t withAlphaOf(std::uint32_t alpha, std::uint32_t rgb) { return (alpha & 0xFF000000u) | (rgb & 0xFFFFFFu); }

}  // namespace falcon
