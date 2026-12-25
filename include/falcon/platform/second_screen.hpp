#pragma once

namespace falcon {

// A second screen under the first one, which can be touched (the 3DS's). While playing it holds the hotbar, a map and three buttons
// (ui/touch_panel.hpp); any menu is drawn on it, with the world or the title's picture left on the first screen.
struct SecondScreen {
    int width = 320, height = 240;
    void (*drawOn)(bool second) = nullptr;  // what is drawn next goes there, or to the first screen again; none: there is no such screen
    bool menu = false;                      // the front screen is a menu shown there: so is the pointer (the client says so)
    int scale = 1;                          // how many of its pixels one of that menu's units is (Screen::scaleBelow)
    // A menu for fingers: rows 28 high with their words at twice the size, and a scroll bar as wide as one (Minecraft: New Nintendo 3DS Edition's).
    [[nodiscard]] bool roomy() const { return menu && scale == 1; }
    [[nodiscard]] bool there() const { return drawOn != nullptr; }
    // Whether a menu laid out `w` wide is one that stands there (the first screen is wider): the logo is on the first screen then.
    [[nodiscard]] bool holds(int w) const { return menu && w <= width; }
};
inline SecondScreen secondScreen;

}  // namespace falcon
