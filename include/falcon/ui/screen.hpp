#pragma once

#include "falcon/ui/context.hpp"
#include "falcon/ui/layout.hpp"
#include "falcon/ui/metrics.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/ui/widgets.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <optional>
#include <utility>

namespace falcon {

// Per-frame timing handed to screens.
struct FrameTime {
    double millis = 0.0;     // monotonic clock, milliseconds
    float deltaTicks = 0.0f;  // real time since the previous frame, in 50 ms game ticks
};

class Screen;

// How tall the console look's prompt row is: a screen is that much shorter, so nothing it lays out goes under the row.
constexpr int kConsolePromptRow = 18;

// How screens talk to the application: change screens, quit, play the UI click, and reach the
// UiContext (translations, font, backdrop). Screen changes are applied between frames, so push/pop
// are safe to call from a button handler (the screen is not destroyed mid-click).
class ScreenNavigator {
public:
    virtual ~ScreenNavigator() = default;
    virtual void push(std::unique_ptr<Screen> screen) = 0;  // open on top of the current screen
    virtual void pop() = 0;                                  // back to the previous screen (asked twice in a frame it is still one)
    virtual void popBeneath() {}                             // after a pop: the next pop() is the screen under it closing too
    virtual void quit() = 0;
    [[nodiscard]] virtual Screen* beneath(const Screen& /*screen*/) const { return nullptr; }  // the screen `screen` was opened over, if it is one
    virtual void playButtonClick() = 0;                      // the UI click ("ui.button.click")
    virtual void playMenuSound(const char* /*event*/) {}     // the console menus' own (SoundSystem::playMenuSound)
    [[nodiscard]] virtual bool isShiftDown() const = 0;      // shift+click cycles backwards
    [[nodiscard]] virtual bool isControlDown() const { return false; }
    [[nodiscard]] virtual UiContext& ui() = 0;
    // The console look's d-pad (Screen::moveFocus): where the pointer is, and putting it somewhere, in GUI units.
    virtual void pointerPosition(double& x, double& y) const { x = y = -1.0; }
    virtual void pointAt(double /*x*/, double /*y*/) {}
    [[nodiscard]] virtual bool pointerStepped() const { return false; }  // it is where pointAt() put it: nobody has pointed since
};

// Base class of every screen. A subclass implements init(), which is called whenever the screen is
// (re)built for a window size, and adds its widgets there with the add*() helpers:
//
//     void MyScreen::init() {
//         addLabel(text("my.title"), width_ / 2 - 30, 20);
//         auto row = layout::centeredRow(width_, 100, {150, 150}, 8);
//         addButton(text("gui.yes"), row[0], [this] { accept(); });
//         addButton(text("gui.no"),  row[1], [this] { onClose(); });
//     }
//
// Widgets are owned by the screen. Positions are in GUI units; width_ and height_ are the size.
class Screen {
public:
    explicit Screen(ScreenNavigator& navigator) : navigator_(navigator) {}
    virtual ~Screen() { *alive_ = false; }

    // (Re)builds the widgets for a GUI-scaled window size.
    void resize(int width, int height);
    // The widgets built again at the same size. Asked for by a widget's own action (the keyboard's Shift), it waits until that click is
    // over: building them now would free the widget whose click is still being handled.
    void relayout() {
        if (clicking_) relayoutLater_ = true;
        else resize(width_, fullHeight_);
    }

    virtual void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time);
    // Plays the click sound for a pressed button (sliders click on release instead).
    virtual bool mouseClicked(double x, double y, int button);
    virtual void mouseReleased(double x, double y, int button);
    // Called every frame while the left button is held (so sliders can follow the cursor).
    virtual void mouseDragged(double x, double y);
    virtual bool mouseScrolled(double x, double y, double dy);
    // Escape is handled by the client; everything else goes to the focused widget.
    virtual bool keyPressed(int key, int mods);
    // A key that was held has been let go (only the screens that care, like the game mode switcher, listen).
    virtual void keyReleased(int /*key*/, int /*mods*/) {}
    virtual void charTyped(unsigned int codePoint);
    // Whether Escape closes this screen (the main menu is the root and ignores it).
    [[nodiscard]] virtual bool shouldCloseOnEsc() const { return true; }
    // True while the screen wants every key for itself (the chat box: the hide-GUI key is typing there), so the client keeps that key out of it.
    [[nodiscard]] virtual bool wantsAllKeys() const { return false; }
    // True while the screen is waiting for a key to bind (the Key Binds screen): then even F11 and F2 are the key being bound. Everywhere else, chat included, they work
    // (the reference game.handleGlobalKeyPress runs before any screen hears a key).
    [[nodiscard]] virtual bool bindingKey() const { return false; }
    // True for a screen drawn over a world that keeps running behind it (the inventory): the game goes on ticking while it is open,
    // only the player cannot steer. Menus that pause the game (every other screen) leave it false.
    [[nodiscard]] virtual bool keepsWorldTicking() const { return false; }
    // Done and Escape: leave the screen (screens that save something override this).
    virtual void onClose() { navigator_.pop(); }
    // The console look's prompt row (drawConsolePrompts): "glyph what|glyph what". ponytail: English, the Wii Remote's letters.
    virtual bool focusFirst();  // the console look: the pointer onto the first thing that can be pressed (a screen just opened)
    // The console look: which target (in Screen::moveFocus's order) the pointer is on, -1 for none, and the pointer onto that one again after the
    // screen was built anew at another size.
    [[nodiscard]] int pointedTarget();
    void pointAtTarget(int index);
    // Where a pointer a stick left at (x, y) settles: the middle of the slot or small button it is on or just beside, if there is one.
    [[nodiscard]] std::optional<std::pair<double, double>> settlesOn(double x, double y);
    // A test aid (FALCON_TEST_NAV): walks this screen with the four arrows from where it opens and says what they cannot reach.
    [[nodiscard]] std::string navReport();
    // Whether the console look's pointer shows even while the d-pad moves it (containers: there it is LCE's cursor, and a stick moves it freely);
    // elsewhere the highlight is enough, and a Classic Controller's stick steps as the d-pad does.
    [[nodiscard]] virtual bool alwaysShowsPointer() const { return false; }
    // With a second screen (platform/second_screen.hpp): whether this one stays on the first, over the world. Every menu goes to the second.
    [[nodiscard]] virtual bool staysOnFirst() const { return false; }
    // How many of the second screen's pixels a unit of this menu is there (2: 160 x 120 units, so slots a finger can hit).
    [[nodiscard]] virtual int scaleBelow() const { return 1; }
    // What such a menu adds to the first screen, `width` x `height`, over the world or the title's picture and logo.
    virtual void renderAbove(GuiGraphics& /*graphics*/, int /*width*/, int /*height*/, const FrameTime& /*time*/) {}
    [[nodiscard]] virtual const char* prompts() const { return shouldCloseOnEsc() ? "A Select|B Back" : "A Select"; }

protected:
    virtual void init() = 0;

    // ---- the application's services ----
    [[nodiscard]] UiContext& ui() const { return navigator_.ui(); }
    [[nodiscard]] std::string text(const std::string& key) const { return ui().text(key); }
    [[nodiscard]] const Font& font() const { return ui().font(); }

    // The console look's dialogs and keyboard stand over the screen they were opened from: that one is drawn, darkened by `shade`, or the
    // backdrop where there is none (or it is on the other screen, or as large as another scale has it).
    void renderBeneath(GuiGraphics& graphics, const FrameTime& time, std::uint32_t shade);

    // ---- adding widgets ----
    template <class T, class... Args>
    T& addWidget(Args&&... args) {
        auto widget = std::make_unique<T>(std::forward<Args>(args)...);
        T& ref = *widget;
        widgets_.push_back(std::move(widget));
        return ref;
    }
    // A standard button with an already translated label.
    Button& addButton(const std::string& label, const Rect& rect, std::function<void()> onPress = nullptr);
    // A square button showing a sprite (the Friends / Language / Accessibility icons).
    IconButton& addIconButton(const std::string& sprite, int iconSize, const Rect& rect,
                              std::function<void()> onPress = nullptr);
    // A button that is shown but cannot be pressed, with the padlock (Telemetry Data).
    LockedButton& addLockedButton(const std::string& label, const Rect& rect);
    // White text with a shadow at (x, y), sized to fit the text; `rgb` is 0xRRGGBB.
    LabelWidget& addLabel(const std::string& label, int x, int y, std::uint32_t rgb = 0xFFFFFFu);
    // The same, centred horizontally on `centerX`.
    LabelWidget& addCenteredLabel(const std::string& label, int centerX, int y, std::uint32_t rgb = 0xFFFFFFu);
    // A one-line text box with a grey hint shown while it is empty and unfocused.
    EditBox& addEditBox(const Rect& rect, const std::string& hint, std::size_t maxLength = 32);
    // A tick box; its label is to the right of the 17x17 box, `x` and `y` are the box's top-left corner.
    CheckboxWidget& addCheckbox(const std::string& label, int x, int y, bool checked, std::function<void(bool)> onChange = nullptr);
    // A 0..1 slider whose label is computed from its value; `onChange` gets every new value.
    SliderWidget& addSlider(const Rect& rect, double initial, std::function<std::string(double)> label,
                            std::function<void(double)> onChange);

    // The console look's tabs along the top of `frame` (a panel); pressing one calls open(its index).
    void addConsoleTabs(const Rect& frame, const std::vector<std::string>& labels, int current, std::function<void(int)> open);
    void setFocus(Widget* widget);
    // consoleStyle: an arrow key moves the pointer to the nearest button, row or slot that way (a slider under it steps instead).
    bool moveFocus(int key, int mods);
    // Targets that are not widgets (a container's slots).
    virtual void addNavTargets(std::vector<NavTarget>& /*out*/) {}

    ScreenNavigator& navigator_;
    int width_ = 0;
    int height_ = 0;
    int fullHeight_ = 0;  // the height resize() was given (height_ leaves out the console look's prompt row)
    std::vector<std::unique_ptr<Widget>> widgets_;
    // False once this screen is gone: a widget's action may close it (the keyboard's Done), and the caller must not touch it after.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    bool clicking_ = false;
    bool relayoutLater_ = false;
};

}  // namespace falcon
