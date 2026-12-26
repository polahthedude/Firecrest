#include "falcon/ui/confirm_screen.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/text/text_layout.hpp"

#include <algorithm>
#include <chrono>

namespace falcon {
namespace {

constexpr int kMaxRows = 15;

}  // namespace

// (from one of the console look's buttons to the next: taller where a finger presses them)
static int dialogStep() { return secondScreen.roomy() ? 30 : 22; }

void ConsoleDialog::press(std::size_t item) {
    if (item >= items_.size()) return navigator_.pop();
    const std::function<void()> then = items_[item].press;
    navigator_.pop();
    if (then) then();
}

void ConsoleDialog::init() {
    const int w = std::min(secondScreen.roomy() ? 290 : 228, width_ - 12), inner = w - 24, step = dialogStep();
    titleLines_ = wrapText(font(), title_, inner);
    messageLines_ = wrapText(font(), message_, inner);
    if (messageLines_.size() > kMaxRows) messageLines_.resize(kMaxRows);
    const int words = 9 * static_cast<int>(titleLines_.size()) + (messageLines_.empty() ? 0 : 8 + 9 * static_cast<int>(messageLines_.size()));
    const int box = boxText_ ? step + 4 : 0, h = 12 + words + 10 + box + step * static_cast<int>(items_.size()) + 9;
    panel_ = {width_ / 2 - w / 2, std::max(2, height_ / 2 - h / 2), w, h};
    const int left = panel_.x + 12;
    int y = panel_.y + 12 + words + 10;
    std::vector<Button*> needing;
    EditBox* edit = nullptr;
    if (boxText_) {
        edit = &addEditBox({left, y, inner, step - 2}, "", boxMost_);
        edit->setText(*boxText_);
        y += box;
    }
    for (std::size_t i = 0; i < items_.size(); ++i, y += step) {
        Button& button = addButton(items_[i].label, {left, y, inner, step - 2}, [this, i] { press(i); });
        if (items_[i].needsText) needing.push_back(&button);
    }
    if (edit != nullptr) {
        const auto grey = [needing](const std::string& text) {
            for (Button* b : needing) b->active = text.find_first_not_of(' ') != std::string::npos;
        };
        grey(*boxText_);
        edit->onChange = [grey, to = boxText_](const std::string& text) { *to = text, grey(text); };
        setFocus(edit);
    }
}

void ConsoleDialog::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    renderBeneath(graphics, time, 0xA0101010u);
    consolePanel(graphics, panel_.x, panel_.y, panel_.width, panel_.height);
    int y = panel_.y + 12;
    for (const auto* lines : {&titleLines_, &messageLines_}) {
        for (const std::string& line : *lines) {
            graphics.text(line, static_cast<float>(panel_.x + 12), static_cast<float>(y), 0xFF404040u, false);
            y += 9;
        }
        y += 8;
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

void WaitDialog::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ConsoleDialog::render(graphics, mouseX, mouseY, time);
    if (!work_.valid() || work_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    const bool good = work_.get();
    navigator_.pop();
    if (then_) then_(good);
}

ConfirmScreen::ConfirmScreen(ScreenNavigator& navigator, std::string title, std::string message, std::string yesLabel,
                             std::string noLabel, std::function<void(bool)> callback)
    : ConsoleDialog(navigator, std::move(title), std::move(message), {}),
      yesLabel_(std::move(yesLabel)),
      noLabel_(std::move(noLabel)),
      callback_(std::move(callback)) {
    const auto say = [call = callback_](bool yes) {  // (this screen may be gone when it runs)
        return [call, yes] {
            if (call) call(yes);
        };
    };
    items_ = {{noLabel_, say(false)}, {yesLabel_, say(true)}};
}

void ConfirmScreen::answer(bool yes) {
    navigator_.pop();
    if (callback_) callback_(yes);
}

void ConfirmScreen::init() {
    using namespace metrics;
    if (consoleStyle) return ConsoleDialog::init();
    lines_ = wrapText(font(), message_, std::max(1, width_ - 50));
    if (lines_.size() > kMaxRows) lines_.resize(kMaxRows);

    int messageWidth = 0;
    for (const std::string& line : lines_) messageWidth = std::max(messageWidth, font().width(line));
    const int titleWidth = font().width(title_);
    const int rowWidth = 2 * kButtonWidth + kButtonGap;  // 304
    const int lines = static_cast<int>(lines_.size());

    // One centred column: title, message, then the buttons row with 16 px of padding on top.
    const int layoutWidth = std::max({rowWidth, titleWidth, messageWidth});
    const int layoutHeight = 9 + 8 + 9 * lines + 8 + (16 + kButtonHeight);
    const int lx = layout::centeredX(width_, layoutWidth);
    const int ly = layout::centeredY(height_, layoutHeight);
    titleX_ = lx + (layoutWidth - titleWidth) / 2;
    titleY_ = ly;
    messageX_ = lx + (layoutWidth - messageWidth) / 2;
    messageY_ = ly + 17;

    const int rowY = ly + 17 + 9 * lines + 8 + 16;
    const auto row = layout::centeredRow(layoutWidth, rowY, {kButtonWidth, kButtonWidth}, kButtonGap);
    addButton(yesLabel_, {lx + row[0].x, row[0].y, row[0].width, row[0].height}, [this] { answer(true); });
    addButton(noLabel_, {lx + row[1].x, row[1].y, row[1].width, row[1].height}, [this] { answer(false); });
}

void ConfirmScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    if (consoleStyle) return ConsoleDialog::render(graphics, mouseX, mouseY, time);
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    graphics.text(title_, static_cast<float>(titleX_), static_cast<float>(titleY_), kWhite);
    // The message lines are centred on the block, like the game's MultiLineTextWidget.
    int blockWidth = 0;
    for (const std::string& line : lines_) blockWidth = std::max(blockWidth, font().width(line));
    int y = messageY_;
    for (const std::string& line : lines_) {
        const int x = messageX_ + (blockWidth - font().width(line)) / 2;
        graphics.text(line, static_cast<float>(x), static_cast<float>(y), kWhite);
        y += 9;
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
