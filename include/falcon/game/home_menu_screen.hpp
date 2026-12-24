#pragma once

#include "falcon/platform/control_schemes.hpp"
#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>
#include <utility>

namespace falcon {

// The HOME Menu every Wii game has (each brings its own; the console has none to call): over the stopped game, "Wii Menu" and "Reset" in the
// middle, the close bar at the top and the Wii Remote's settings at the bottom. The drawing is Falcon's own, from fills: it loads nothing.
// ponytail: English only, as the console look's other words.
class HomeMenuScreen : public Screen {
public:
    struct Actions {
        bool inWorld = false;                 // a world or a server is open: Reset goes to the title screen, and the questions say what is left
        bool onServer = false;
        std::function<bool()> save;           // the world saved now; false when it could not be
        std::function<void()> toSystemMenu;   // the Wii Menu
        std::function<void()> toTitle;        // the world left for the title screen
    };
    // `below` is the screen it opened over, which stays under it in the client's stack and is drawn behind it.
    HomeMenuScreen(ScreenNavigator& navigator, Screen& below, ControlSettings& controls, Actions actions)
        : Screen(navigator), below_(below), controls_(controls), actions_(std::move(actions)) {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    void onClose() override;  // (B: out of a question or the settings first)
    bool focusFirst() override;
    [[nodiscard]] const char* prompts() const override { return ""; }  // (the whole screen)
    void close() { Screen::onClose(); }  // HOME again

protected:
    void init() override;

private:
    enum class Page { Main, AskMenu, AskReset, NotSaved, Remote };
    void show(Page page);
    void leave(bool menu, bool saved);

    Screen& below_;
    ControlSettings& controls_;
    Actions actions_;
    Page page_ = Page::Main;
    bool toMenu_ = false;      // NotSaved: where "quit anyway" goes
    bool pageChanged_ = false;
    float open_ = 0.0f;        // 0..1, the bars sliding in
};

}  // namespace falcon
