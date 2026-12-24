#pragma once

#include "falcon/game/game_options_screen.hpp"

#include <functional>
#include <memory>
#include <vector>

namespace falcon {

// "Skin Customization": the seven model-part toggles and Main Hand.
class SkinCustomizationScreen : public GameOptionsScreen {
public:
    SkinCustomizationScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "options.skinCustomisation.title") {}

protected:
    void addOptions() override;
};

// "Chat Settings": eighteen options in nine rows.
class ChatOptionsScreen : public GameOptionsScreen {
public:
    ChatOptionsScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "options.chat.title") {}

protected:
    void addOptions() override;
};

// "Accessibility Settings": the narrator and Controls first, then the other accessibility options.
class AccessibilityOptionsScreen : public GameOptionsScreen {
public:
    AccessibilityOptionsScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "options.accessibility.title") {}

protected:
    void addOptions() override;
    void addFooter(const ListScreenLayout& layout) override;  // "Accessibility Guide" next to Done
};

struct VideoSettingsModel;  // (options_video_screens.cpp, where this page is as well)

// The console look's Graphics page: every setting of Video Settings, one a row, and the two that screen does not have (FOV and LCE's Gamma).
class ConsoleGraphicsScreen : public GameOptionsScreen {
public:
    ConsoleGraphicsScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "options.graphics") {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void addOptions() override;

private:
    std::shared_ptr<VideoSettingsModel> model_;
    std::vector<std::function<void()>> sync_;  // each row, brought in line with its option
};

// The console look's Game Options page (LCE's): how the game plays, then the pages that have no place of their own in its menus.
class ConsoleGameOptionsScreen : public GameOptionsScreen {
public:
    ConsoleGameOptionsScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "options.title") {}

protected:
    void addOptions() override;
};

// "Online Options": friends list, servers and hosted-world settings.
class OnlineOptionsScreen : public GameOptionsScreen {
public:
    OnlineOptionsScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "options.online.title") {}

protected:
    void addOptions() override;
};

}  // namespace falcon
