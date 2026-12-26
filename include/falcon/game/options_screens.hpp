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

// The console look's Graphics page: the settings of Video Settings a console can do something with, one a row, and FOV and LCE's Gamma.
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
        : GameOptionsScreen(navigator, services, "Game Options") {}

protected:
    void addOptions() override;
};

// The console look's User Interface page: the screen, the HUD's text and marks, and how strong the effects over the picture are.
class ConsoleInterfaceScreen : public GameOptionsScreen {
public:
    ConsoleInterfaceScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "User Interface") {}

protected:
    void addOptions() override;
};

// The 3DS's Options: everything there is to set, as a list for the finger.
class HandheldOptionsScreen : public GameOptionsScreen {
public:
    HandheldOptionsScreen(ScreenNavigator& navigator, ScreenServices& services) : GameOptionsScreen(navigator, services, "Options") {}

protected:
    void addOptions() override;
};

// The 3DS's Controls page: the sticks and what a button does while it is held (which button does what is ControlSchemeScreen's Mapping page).
class HandheldControlsScreen : public GameOptionsScreen {
public:
    HandheldControlsScreen(ScreenNavigator& navigator, ScreenServices& services)
        : GameOptionsScreen(navigator, services, "controls.title") {}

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
