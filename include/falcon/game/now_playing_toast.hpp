#pragma once

#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/item_stack.hpp"

#include <string>
#include <vector>

namespace falcon {

class ItemIcons;

// This file holds both toasts. The "Now Playing" toast (NowPlayingToast): a 30px-tall strip anchored at the top-left that
// slides in over 600 ms, stays for 5 s, and slides out. It shows the track's translated title next
// to an animated, colour-cycling music-note icon. Off by default (Music Toast = Never).
class NowPlayingToast {
public:
    static constexpr double kSlideMillis = 600.0;
    static constexpr double kVisibleMillis = 5000.0;
    static constexpr int kHeight = 30;

    // Starts (or restarts) the toast for `title`, e.g. "fingerspit - Ebb".
    void show(std::string title, double nowMillis);
    void hide() { active_ = false; }
    [[nodiscard]] bool active() const { return active_; }

    // How far the toast has slid in (0 = hidden off-screen, 1 = fully shown) at `nowMillis`;
    // 0 once it has finished.
    [[nodiscard]] double visiblePortion(double nowMillis) const;

    void render(GuiGraphics& graphics, double nowMillis);

    // The music-note tint: a smooth cycle through the dye colours, 30 steps of 25 ms per colour.
    [[nodiscard]] static std::uint32_t noteColor(double nowMillis);

private:
    std::string title_;
    double startMillis_ = 0.0;
    bool active_ = false;
};

// The recipe toast (RecipeToast): a 160 x 32 strip at the top right, for the recipes the player has just unlocked. It slides in
// over 600 ms, shows each unlocked recipe's result in turn (5 s for all of them, times the notification multiplier), and slides out.
// Adds made while it is up are queued into it and push its hiding back.
class RecipeToast {
public:
    static constexpr double kSlideMillis = 600.0;
    static constexpr double kDisplayMillis = 5000.0;
    static constexpr int kWidth = 160;
    static constexpr int kHeight = 32, kSmallHeight = 26;  // (with smallText)

    // The results of the recipes that were just unlocked. The time is taken at the next update.
    void add(const std::vector<Item>& results);
    // Once a frame, with the time and the Notification Display Time multiplier. Returns +1 on the update that starts it sliding in,
    // -1 on the one that starts it sliding out, else 0.
    int update(double nowMillis, double multiplier);
    // How far it has slid in (0 = off-screen, 1 = fully shown) at the last update's time.
    [[nodiscard]] double portion() const;
    // The result shown now (Air when there is none).
    [[nodiscard]] Item shown() const;
    [[nodiscard]] bool active() const { return active_; }

    // Draws it at the top right of a `guiWidth`-wide screen. Nothing when it is not showing.
    void render(GuiGraphics& graphics, ItemIcons& icons, const std::string& title, const std::string& description, int guiWidth, bool advancement = false, std::uint32_t titleColor = 0xFF500050u, float y = 0.0f) const;

private:
    [[nodiscard]] double hideAtMillis() const;

    std::vector<Item> items_;
    bool changed_ = false;      // an add not yet seen by update()
    bool active_ = false;
    bool hiding_ = false;       // the slide-out has started (an add before it is over brings it back)
    double startMillis_ = 0.0;  // when it started sliding in
    double lastAddMillis_ = 0.0;
    double nowMillis_ = 0.0;    // the last update's time
    double multiplier_ = 1.0;   // the last update's notification multiplier
};

}  // namespace falcon
