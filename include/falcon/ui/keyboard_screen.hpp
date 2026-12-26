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
    std::function<std::size_t()> caret;           // where the caret is, in characters (none: at the end)
    std::function<std::string()> title;           // what the panel is called (none: "Keyboard")
    std::function<std::vector<std::string>()> words;  // what could be typed next, offered over the keys (none: no room is kept for it)
    std::function<void(std::size_t)> pick;        // one of those words was chosen
    std::function<std::string()> note;            // a line under the words: what the command still wants, or its mistake
    std::string doneLabel = "Done";
    std::function<void(GuiGraphics&, int, int)> behind;  // the chat: this (width, height) in the place of the dimmed world, over a bar across the screen and the keys at its foot
};

// The console look's on-screen keyboard (LCE's): opened by A on a text box (or by a sign or the chat), it types into its target.
// The rows are staggered like a real keyboard, with Delete, Enter, Shift, a symbols page (#+=), Space, the caret arrows and Done.
// ponytail: the target is the screen under it, which must not rebuild its widgets while the keyboard is up.
class KeyboardScreen : public Screen {
public:
    KeyboardScreen(ScreenNavigator& navigator, KeyboardTarget target) : Screen(navigator), target_(std::move(target)) {}
    KeyboardScreen(ScreenNavigator& navigator, EditBox& box);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override { typed([&] { target_.type(codePoint); }); }  // (a real keyboard types too)
    bool mouseScrolled(double x, double y, double dy) override;
    [[nodiscard]] const char* prompts() const override { return "A Type|B Close"; }

protected:
    void init() override;

private:
    void finish(bool back);
    // Does what a key does, then works the words out again.
    void typed(const std::function<void()>& change);
    void turnWords(int by);
    KeyboardTarget target_;
    bool shift_ = false;
    bool symbols_ = false;
    Rect panel_;
    [[nodiscard]] bool open() const;  // laid out for `behind`
    int head_ = 42;    // from there to the keys
    int keysTop_ = 0;  // where the text bar and the keys start: they stay there while the words come and go
    std::vector<std::string> words_;
    std::string note_;
    std::size_t firstWord_ = 0;
    std::vector<std::pair<Widget*, std::string>> wordButtons_;  // each word's button and the whole word
};

}  // namespace falcon
