#pragma once

#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>
#include <vector>

namespace falcon {

// What the on-screen keyboard types into: a text box, a sign's line, the chat line.
struct KeyboardTarget {
    std::function<void(unsigned int)> type;       // a character
    std::function<bool(int, int)> key;            // Backspace, Enter, the arrows
    std::function<std::string()> text;            // what the bar shows (UTF-8)
    std::function<void()> done;                   // Done, once the keyboard is gone; none: back to the screen under it
    std::function<void()> back;                   // B, once the keyboard is gone; none: as Done
    std::function<void()> closed;                 // before either, while all is still there
    std::function<std::size_t()> caret;           // where the caret is, in characters (none: at the end)
    std::function<std::string()> title;           // what the panel is called (none: "Keyboard")
    std::function<std::vector<std::string>()> words;  // what could be typed next, offered over the keys (none: no room is kept for it)
    std::function<void(std::size_t)> pick;        // one of those words was chosen
    std::function<std::string()> note;            // a line under the words: what the command still wants, or its mistake
    std::function<void(GuiGraphics&, int, int)> behind;  // the chat: this (width, height) in the place of the dimmed world, over a bar across the screen and the keys at its foot
    std::function<Rect()> field;                  // where the screen under it shows the text itself, which then needs no bar here
    bool enter = false;                           // more than one line: a key for Enter
};

// The console look's on-screen keyboard, LCE's: at the foot of the screen it was opened over, which stays in sight with the text in it. Five rows
// of keys and a wide Space in a well, and tan columns beside it: the caret, up and down, Shift; Delete and the tick that ends it. The controller's
// buttons do the same: 2 or Y Space, 1 or X Delete, - Shift, + the tick, the bumpers the caret (padTyping, platform/control_schemes.hpp).
// ponytail: the target is the screen under it, which must not rebuild its widgets while the keyboard is up.
class KeyboardScreen : public Screen {
public:
    KeyboardScreen(ScreenNavigator& navigator, KeyboardTarget target);
    KeyboardScreen(ScreenNavigator& navigator, EditBox& box);
    ~KeyboardScreen() override;

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override { typed([&] { target_.type(codePoint); }); }  // (a real keyboard types too)
    bool mouseClicked(double x, double y, int button) override;
    bool mouseScrolled(double x, double y, double dy) override;
    [[nodiscard]] const char* prompts() const override { return "A Select|B Back"; }

protected:
    void init() override;

private:
    void finish(bool back);
    // Does what a key does, then works the words out again.
    void typed(const std::function<void()>& change);
    void turnWords(int by);
    // The arrows on the keys, a grid: straight along the row or the column the pointer came in by, and round at an end. (A wide key does not
    // lose the column: down onto Space and up again is the same key.)
    void step(int dx, int dy);
    double lineX_ = 0.0, lineY_ = 0.0;       // that column and row
    double steppedX_ = -1.0, steppedY_ = -1.0;  // where the last step put the pointer: pointed elsewhere since, the line starts there
    KeyboardTarget target_;
    bool shift_ = false;
    Rect panel_, well_;
    [[nodiscard]] bool open() const;  // laid out for `behind`
    [[nodiscard]] bool hasBar() const;  // the text on a bar of the keyboard's own
    void shift();
    bool covered_ = false;  // (the field is under the keyboard)
    int wordsTop_ = 0;
    std::vector<std::string> words_;
    std::string note_;
    std::size_t firstWord_ = 0;
    std::vector<std::pair<Widget*, std::string>> wordButtons_;  // each word's button and the whole word
};

}  // namespace falcon
