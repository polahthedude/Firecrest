#pragma once

#include "falcon/platform/second_screen.hpp"
#include "falcon/ui/rect.hpp"

#include <algorithm>
#include <cmath>

// Where the console look's menus go, in GUI units: the logo, the column of wide buttons under it and the option pages' panel, all from the
// room a screen has (its width and height, the prompt row left out). Every console menu takes its place from here, so they line up.
namespace falcon {

struct ConsoleLogo {
    float scale;       // of the game's 256 x 44 logo
    int x, y, w, h;    // the logo without its badge
    int bottom;        // under the edition badge
};

// Full size on a large screen; on a small one, as tall as leaves room for six buttons.
[[nodiscard]] inline ConsoleLogo consoleLogo(int width, int height) {
    if (secondScreen.holds(width)) return {0.5f, width / 2, 4, 0, 0, 4};  // (it is on the first screen)
    ConsoleLogo l{};
    l.scale = std::clamp(std::min(static_cast<float>(width) / 290.0f, static_cast<float>(height) / 270.0f), 0.5f, 1.0f);
    l.w = static_cast<int>(256.0f * l.scale), l.h = static_cast<int>(44.0f * l.scale);
    l.x = (width - l.w) / 2, l.y = std::clamp((height - 160) / 6, 3, 30);
    l.bottom = l.y + static_cast<int>(51.0f * l.scale);
    return l;
}

constexpr int kConsoleButtonHeight = 20;

// The `index`-th of `count` wide buttons under the logo. The step is the same however many there are, up to six.
[[nodiscard]] inline Rect consoleMenuButton(int width, int height, int count, int index) {
    if (secondScreen.holds(width)) {  // (for fingers: as tall as leaves room for all of them)
        const int step = std::min(36, (height - 6) / std::max(count, 6)), w = std::min(236, width - 16);
        return {(width - w) / 2, (height - count * step) / 2 + index * step + 1, w, std::min(28, step - 2)};
    }
    const int top = consoleLogo(width, height).bottom + 6, bottom = height - 4;
    const int step = std::clamp((bottom - top) / std::max(count, 6), 18, 25);
    const int y = std::max(top, std::min(height * 38 / 100, bottom - count * step));
    const int w = std::min(226, width * 72 / 100);
    return {(width - w) / 2, y + index * step, w, std::min(kConsoleButtonHeight, step - 1)};
}

// The panel of an option page: under the logo, over its badge (as LCE's longer pages).
[[nodiscard]] inline Rect consolePage(int width, int height) {
    if (secondScreen.roomy()) return {0, 30, width, height - 36};  // (under the title, which is a tab of it: consoleTitle)
    const ConsoleLogo l = consoleLogo(width, height);
    const int w = std::min(260, width - 8), y = l.y + l.h - 1;
    return {(width - w) / 2, y, w, height - 2 - y};
}

// The splash text over the logo's lower right corner, turned 20 degrees: its middle and its largest scale, moved left and made smaller
// as far as it takes to stay `width` wide or less.
struct SplashPlace {
    float x, y, scale;
};
[[nodiscard]] inline SplashPlace consoleSplash(int width, int height, int textWidth) {
    constexpr float kSin = 0.34202f, kCos = 0.93969f;
    const ConsoleLogo l = consoleLogo(width, height);
    SplashPlace p{static_cast<float>(l.x + l.w) - 5.0f * l.scale, static_cast<float>(l.y) + 39.0f * l.scale,
                  1.8f * 100.0f / static_cast<float>(textWidth + 32) * l.scale};
    const float half = static_cast<float>(textWidth) * 0.5f * kCos + 9.0f * kSin;  // (half the turned text's width, unscaled)
    p.scale = std::min(p.scale, (static_cast<float>(width) - 4.0f) * 0.5f / half);
    p.x = std::min(p.x, static_cast<float>(width) - 2.0f - half * p.scale);
    return p;
}

}  // namespace falcon
