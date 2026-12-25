#pragma once

#include "falcon/ui/console_layout.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/game/screen_services.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

// Where every title screen widget sits for a given GUI-scaled window size.
struct TitleScreenLayout {
    Rect singleplayer, multiplayer, realms;
    Rect friends, language, accessibility;  // the three 20x20 icon buttons
    Rect options, quit;
    int copyrightX = 0;
    int copyrightY = 0;
};

[[nodiscard]] TitleScreenLayout computeTitleScreenLayout(int width, int height, int copyrightWidth);

struct TitleScreenOptions {
    std::optional<std::string> splash;
    bool fadeIn = false;         // true on the first screen shown after launch
    bool easterEggLogo = false;  // 1-in-10000 "Minceraft" logo
    std::string versionText = "Firecrest 26.4.1";
};

// Legacy Console Edition's plain menus (Help & Options, Settings): the logo, then a column of wide buttons.
class ConsoleMenuScreen : public Screen {
public:
    struct Item {
        std::string label;
        std::function<void()> press;
    };
    ConsoleMenuScreen(ScreenNavigator& navigator, ScreenServices& services, std::vector<Item> items)
        : Screen(navigator), services_(services), items_(std::move(items)) {}
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    ScreenServices& services_;
    std::vector<Item> items_;
};

// The game's logo at the top of a screen this size, as the console menus show it (consoleLogo).
void drawConsoleLogo(GuiGraphics& graphics, int width, int height, bool badge = true);  // (an option page's panel stands where the badge would)

// LCE's loading screen: the logo, a large title, the step and a green bar, and a box with a tip.
void drawConsoleLoading(GuiGraphics& graphics, int width, int height, const std::string& title, const std::string& step, float progress);

// Help & Options, as the console main menu opens it.
[[nodiscard]] std::function<void()> openHelpAndOptions(ScreenNavigator& navigator, ScreenServices& services);

// The standard edition main menu.
class TitleScreen : public Screen {
public:
    TitleScreen(ScreenNavigator& navigator, ScreenServices& services, TitleScreenOptions options);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    [[nodiscard]] bool shouldCloseOnEsc() const override { return false; }
    [[nodiscard]] const char* prompts() const override { return "A Select"; }
    void renderAbove(GuiGraphics& graphics, int width, int height, const FrameTime& time) override;

protected:
    void init() override;

private:
    void renderLogo(GuiGraphics& graphics, float alpha);
    void renderSplash(GuiGraphics& graphics, int width, int height, float alpha, double millis);

    ScreenServices& services_;
    const Language& language_;
    const Font& font_;
    Panorama& panorama_;
    TitleScreenOptions options_;
    bool fading_;
    std::optional<double> fadeInStart_;
    // The bottom-right line. It is this client's own wording (not a translated game string) and is
    // plain text: nothing happens when it is clicked.
    std::string footerText_;
    int footerY_ = 0;
    int versionY_ = 0;
};

}  // namespace falcon
