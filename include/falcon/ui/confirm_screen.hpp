#pragma once

#include "falcon/ui/screen.hpp"

#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

// Legacy Console Edition's dialog: a panel over the darkened screen it was opened from, with a title, a message, perhaps a text box, and wide
// buttons one under the other. A button closes the dialog before it does its work, so that may open another screen. Escape presses the first.
class ConsoleDialog : public Screen {
public:
    struct Item {
        std::string label;
        std::function<void()> press;
        bool needsText = false;  // grey while the text box is empty
    };
    ConsoleDialog(ScreenNavigator& navigator, std::string title, std::string message, std::vector<Item> items)
        : Screen(navigator), title_(std::move(title)), message_(std::move(message)), items_(std::move(items)) {}
    // With a box to type into, which starts as `text`; the buttons' work reads it from there.
    void setBox(std::shared_ptr<std::string> text, std::size_t most = 32) { boxText_ = std::move(text), boxMost_ = most; }

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    void onClose() override { press(0); }

protected:
    void init() override;
    void press(std::size_t item);

    std::string title_, message_;
    std::vector<Item> items_;

private:
    std::shared_ptr<std::string> boxText_;
    std::size_t boxMost_ = 32;
    std::vector<std::string> titleLines_, messageLines_;
    Rect panel_{};
};

// The same without buttons, for as long as `work` takes; then it closes and says how that went.
class WaitDialog : public ConsoleDialog {
public:
    WaitDialog(ScreenNavigator& navigator, std::string title, std::string message, std::future<bool> work, std::function<void(bool good)> then)
        : ConsoleDialog(navigator, std::move(title), std::move(message), {}), work_(std::move(work)), then_(std::move(then)) {}
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    void onClose() override {}
    [[nodiscard]] const char* prompts() const override { return ""; }

private:
    std::future<bool> work_;
    std::function<void(bool)> then_;
};

// A modal question: a title, a wrapped message and a Yes / No pair of 150x20 buttons, all centred
// on the application's backdrop. Escape counts as No. The screen closes itself (pop) before
// `callback` runs, so the callback may open another screen.
//
//     navigator_.push(std::make_unique<ConfirmScreen>(
//         navigator_, text("question.title"), text("question.message"), text("gui.yes"), text("gui.no"),
//         [this](bool yes) { if (yes) doIt(); }));
class ConfirmScreen : public ConsoleDialog {
public:
    ConfirmScreen(ScreenNavigator& navigator, std::string title, std::string message, std::string yesLabel,
                  std::string noLabel, std::function<void(bool yes)> callback);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    void onClose() override { answer(false); }

protected:
    void init() override;

private:
    void answer(bool yes);

    std::string yesLabel_;
    std::string noLabel_;
    std::function<void(bool)> callback_;
    std::vector<std::string> lines_;
    int messageX_ = 0;
    int messageY_ = 0;
    int titleX_ = 0;
    int titleY_ = 0;
};

}  // namespace falcon
