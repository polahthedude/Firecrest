#pragma once

#include "falcon/ui/rect.hpp"

// What the second screen (platform/second_screen.hpp) shows while playing, and where, on 320 x 240: as Minecraft: New Nintendo 3DS Edition
// has it, the hotbar along the top, where the player is, a map, and the buttons for the inventory, crafting and the pause menu.
namespace falcon::touch_panel {

inline constexpr int kSlot = 35;                     // from one slot to the next
inline constexpr Rect kCoordinates{0, 46, 320, 20};
inline constexpr Rect kMap{32, 84, 142, 142};        // the parchment; the map's 128 x 128 lie 7 in
inline constexpr Rect kOffhand{6, 84, 20, 20};       // (only with something in that hand)
[[nodiscard]] constexpr Rect slot(int i) { return {3 + i * kSlot, 1, kSlot - 1, kSlot - 1}; }
[[nodiscard]] constexpr Rect button(int i) { return {208, 80 + i * 52, 97, 47}; }  // 0 the inventory, 1 crafting, 2 pause

// What a touch at (x, y) is on.
enum Part { kNothing = -1, kInventory = 9, kCrafting = 10, kPause = 11 };  // (0 .. 8: that slot)
[[nodiscard]] constexpr int at(int x, int y) {
    if (y < 1 + kSlot && x >= 3 && x < 3 + 9 * kSlot) return (x - 3) / kSlot;
    for (int i = 0; i < 3; ++i) {
        const Rect b = button(i);
        if (x >= b.x && x < b.x + b.width && y >= b.y && y < b.y + b.height) return kInventory + i;
    }
    return kNothing;
}

}  // namespace falcon::touch_panel
