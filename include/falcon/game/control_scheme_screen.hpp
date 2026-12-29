#pragma once

#include "falcon/game/game_options_screen.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/util/console.hpp"

#include <optional>
#include <string>

namespace falcon {

// Help & Options, Controls in the console look. The first page is the three schemes to choose from, each with what it needs and whether that
// is plugged in; from it open the button layout (a tab a scheme, only to look at), the mapping and the settings of the scheme in use (ControlSettingsScreen).
// Mapping: the same tabs, each action a row that takes the next button pressed.
class ControlSchemeScreen : public Screen {
public:
    enum class Page { Schemes, Buttons, Mapping };
    ControlSchemeScreen(ScreenNavigator& navigator, ScreenServices& services, Page page = Page::Schemes)
        : Screen(navigator), services_(services), page_(page), viewed_(services.options.controls.scheme) {}

    ~ControlSchemeScreen() override { padCaptureScheme = -1; }

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    bool focusFirst() override;
    [[nodiscard]] const char* prompts() const override {
        if (capture_) return " ";  // (every button is an answer: the row stays, empty)
        return tabbed() && !handheld ? "A Select|B Back|- Next Scheme" : "A Select|B Back";
    }

protected:
    void init() override;

private:
    [[nodiscard]] Rect frame() const;
    void initSchemes();
    void initMapping();
    void takeButton(double millis);  // while a row waits for its button
    [[nodiscard]] bool tabbed() const { return page_ == Page::Buttons || page_ == Page::Mapping; }
    void drawButtons(GuiGraphics& graphics);

    ScreenServices& services_;
    Page page_;
    ControlScheme viewed_;  // (the buttons and mapping pages) the tab open
    ControlScheme shown_ = ControlScheme::Standard;  // what the widgets were made for: made again when the options say another
    std::optional<PadCapture> capture_;  // (the mapping page) a row waits for its button
    PadAction waiting_{};
    double lastMillis_ = 0.0;
    std::string said_;  // what the last button did
};

// The settings of the scheme in use, under its name and what is plugged in: looking, the Remote, the board, walking and held buttons.
class ControlSettingsScreen : public GameOptionsScreen {
public:
    ControlSettingsScreen(ScreenNavigator& navigator, ScreenServices& services) : GameOptionsScreen(navigator, services, "controls.title") {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void addOptions() override;

private:
    [[nodiscard]] std::string status() const;
    std::string shown_;  // the status the rows were made for, and the way to point: made again when they change
    bool shownGyro_ = false;
};

}  // namespace falcon
