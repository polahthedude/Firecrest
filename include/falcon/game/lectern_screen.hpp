#pragma once

#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>
#include <vector>

namespace falcon {

// The lectern's reader (LecternScreen): one page of the book at a time, the page's text wrapped to 114 pixels, a "<" and ">" to turn
// the page (none past the first or the last), the page number, then Take Book and Done. Turning asks the session for the new page
// (it pulses the redstone); Take Book hands the book over and closes the reader.
// ponytail: plain text, not the book's paper picture, with no page-turn sounds; a page is cut after 14 lines.
class LecternScreen final : public Screen {
public:
    using Turn = std::function<int(int delta)>;  // turns the page by delta, returns the page now
    LecternScreen(ScreenNavigator& navigator, std::vector<std::string> pages, int page, Turn turn, std::function<void()> takeBook);  // (no takeBook: a book read in the hand)

    std::function<void()> onClosed;  // told when it is closed with Done or Escape
    void onClose() override;
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    void showPage(int page);

    std::vector<std::string> pages_;
    int page_;
    Turn turn_;
    std::function<void()> takeBook_;
    std::vector<std::string> lines_;
    Button* previous_ = nullptr;
    Button* next_ = nullptr;
};

}  // namespace falcon
