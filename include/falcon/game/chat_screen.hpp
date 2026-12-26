#pragma once

#include "falcon/game/command_tree.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>

namespace falcon {

// The chat: a box across the bottom that sends what is typed (CommandSuggestions: a text starting with "/" is a command, which is coloured as it is typed,
// completed with Tab, and offered suggestions above the box).
class ChatScreen : public Screen {
public:
    // `initial` is what the box starts with: empty for the Chat key, "/" for the Command key.
    // `inBed`: InBedChatScreen, the sleeper's chat, with the Leave Bed button; leaving it gets them up, and it goes when they are up.
    ChatScreen(ScreenNavigator& navigator, ScreenServices& services, std::string initial, bool inBed = false);
    ~ChatScreen() override;

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    bool mouseScrolled(double x, double y, double dy) override;
    bool mouseClicked(double x, double y, int button) override;

    [[nodiscard]] bool staysOnFirst() const override { return true; }
    // The world keeps running behind the chat, and the player cannot steer (the chat is not InGameScreen).
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }
    // Typing must reach the box, so the hide-GUI key is held back (F11 and F2 still work in chat, as in the game).
    [[nodiscard]] bool wantsAllKeys() const override { return true; }
    void onClose() override;
    std::function<void()> afterSend;  // once what was typed is sent and this is gone (the Commands screen under it closes too)
    bool focusFirst() override;  // the console look: the on-screen keyboard at once (Done sends)

protected:
    void init() override;

private:
    void send();
    void follow(const std::string& click);  // a click event of the chat (TextSpan::click)
    void setInput(const std::string& text);
    void setFromHistory(int delta);
    // Works out the suggestions, the usage and the error for the command being typed (after every change of the text or the caret).
    void refreshCommand();
    void applySuggestion();
    void pickSuggestion(std::size_t index);  // the on-screen keyboard's: the word, and the space after it when more can follow
    [[nodiscard]] std::string commandNote() const;
    void cycleSuggestion(int delta);
    [[nodiscard]] std::string coloredInput() const;

    ScreenServices& services_;
    std::u32string input_;
    std::size_t cursor_ = 0;
    std::size_t highlight_ = 0;  // the other end of what is selected (the caret again: nothing)
    int historyPos_ = -1;   // -1: the live edit; else an index from the end of the sent history
    std::string draft_;     // the live edit, kept while browsing history
    bool keyboardShown_ = false;

    // The command being typed.
    CommandSuggestions suggestions_;
    std::vector<std::string> usage_;
    std::string commandError_;
    int selected_ = 0;
    int firstShown_ = 0;
    bool hidden_ = false;  // put away until the text changes, or (Command Suggestions off) until Tab
    bool inBed_ = false;
};

}  // namespace falcon
