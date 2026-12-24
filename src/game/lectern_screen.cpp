#include "falcon/game/lectern_screen.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/ui/gui_graphics.hpp"

#include <algorithm>

namespace falcon {
namespace {
constexpr int kPageWidth = 114;  // (the book's text column)
constexpr int kMaxLines = 14;    // (a page's lines in the game)
}  // namespace

LecternScreen::LecternScreen(ScreenNavigator& navigator, std::vector<std::string> pages, int page, Turn turn, std::function<void()> takeBook)
    : Screen(navigator), pages_(std::move(pages)), page_(page), turn_(std::move(turn)), takeBook_(std::move(takeBook)) {}

void LecternScreen::init() {
    showPage(page_);
    // The arrows sit either side of the page number; the last row is Take Book and Done.
    previous_ = &addButton("<", {width_ / 2 - 130, 150, 20, 20}, [this] { showPage(turn_(-1)); });
    next_ = &addButton(">", {width_ / 2 + 110, 150, 20, 20}, [this] { showPage(turn_(1)); });
    if (!takeBook_) {
        addButton(text("gui.done"), {width_ / 2 - 100, 180, 200, 20}, [this] { onClose(); });
        return;
    }
    addButton(text("lectern.take_book"), {width_ / 2 - 102, 180, 98, 20}, [this] {
        if (takeBook_) takeBook_();
        navigator_.pop();
    });
    addButton(text("gui.done"), {width_ / 2 + 4, 180, 98, 20}, [this] { onClose(); });
}

void LecternScreen::onClose() {
    if (onClosed) onClosed();
    Screen::onClose();
}

void LecternScreen::showPage(int page) {
    const int last = std::max(0, static_cast<int>(pages_.size()) - 1);
    page_ = std::clamp(page, 0, last);
    lines_ = pages_.empty() ? std::vector<std::string>() : wrapText(font(), pages_[static_cast<std::size_t>(page_)], kPageWidth);
    if (lines_.size() > static_cast<std::size_t>(kMaxLines)) lines_.resize(kMaxLines);
}

void LecternScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    if (const int now = turn_(0); now != page_) showPage(now);  // (a server turns it, or another reader)
    if (previous_ != nullptr) previous_->active = page_ > 0;
    if (next_ != nullptr) next_->active = page_ < static_cast<int>(pages_.size()) - 1;
    int y = 30;
    for (const std::string& line : lines_) {
        g.text(line, static_cast<float>(width_ / 2 - kPageWidth / 2), static_cast<float>(y), kWhite);
        y += 9;
    }
    const std::string number = std::to_string(page_ + 1) + " / " + std::to_string(std::max<std::size_t>(1, pages_.size()));
    g.text(number, static_cast<float>(width_ / 2 - g.textWidth(number) / 2), 156.0f, kWhite);
    Screen::render(g, mouseX, mouseY, time);
}

}  // namespace falcon
