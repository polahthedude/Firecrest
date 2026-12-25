#include "falcon/ui/confirm_screen.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/text/text_layout.hpp"

#include <algorithm>

namespace falcon {
namespace {

constexpr int kMaxRows = 15;

}  // namespace

ConfirmScreen::ConfirmScreen(ScreenNavigator& navigator, std::string title, std::string message, std::string yesLabel,
                             std::string noLabel, std::function<void(bool)> callback)
    : Screen(navigator),
      title_(std::move(title)),
      message_(std::move(message)),
      yesLabel_(std::move(yesLabel)),
      noLabel_(std::move(noLabel)),
      callback_(std::move(callback)) {}

void ConfirmScreen::answer(bool yes) {
    navigator_.pop();
    if (callback_) callback_(yes);
}

// (from one of the console look's buttons to the next: taller where a finger presses them)
static int confirmStep() { return secondScreen.roomy() ? 30 : 22; }

void ConfirmScreen::init() {
    using namespace metrics;
    if (consoleStyle) {  // LCE's dialog: a panel with the title and message at its left, then No over Yes, full width
        const int w = std::min(260, width_ - 20), inner = w - 24;
        titleLines_ = wrapText(font(), title_, inner);
        lines_ = wrapText(font(), message_, inner);
        if (lines_.size() > kMaxRows) lines_.resize(kMaxRows);
        const int h = 12 + 9 * static_cast<int>(titleLines_.size()) + 8 + 9 * static_cast<int>(lines_.size()) + 12 + 2 * confirmStep() + 10;
        titleX_ = messageX_ = width_ / 2 - w / 2 + 12;
        titleY_ = height_ / 2 - h / 2 + 12;
        messageY_ = titleY_ + 9 * static_cast<int>(titleLines_.size()) + 8;
        const int buttonY = messageY_ + 9 * static_cast<int>(lines_.size()) + 12;
        addButton(noLabel_, {titleX_, buttonY, inner, confirmStep() - 2}, [this] { answer(false); });
        addButton(yesLabel_, {titleX_, buttonY + confirmStep(), inner, confirmStep() - 2}, [this] { answer(true); });
        return;
    }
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
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    if (consoleStyle) {
        const int w = std::min(260, width_ - 20);
        const int h = messageY_ - titleY_ + 12 + 9 * static_cast<int>(lines_.size()) + 12 + 2 * confirmStep() + 10;
        consolePanel(graphics, width_ / 2 - w / 2, titleY_ - 12, w, h);
        int y = titleY_;
        for (const std::string& line : titleLines_) {
            graphics.text(line, static_cast<float>(titleX_), static_cast<float>(y), 0xFF404040u, false);
            y += 9;
        }
        y = messageY_;
        for (const std::string& line : lines_) {
            graphics.text(line, static_cast<float>(messageX_), static_cast<float>(y), 0xFF404040u, false);
            y += 9;
        }
        Screen::render(graphics, mouseX, mouseY, time);
        return;
    }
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
