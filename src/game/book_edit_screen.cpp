#include "falcon/game/book_edit_screen.hpp"

#include "falcon/ui/gui_graphics.hpp"
#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/block_containers.hpp"

#include <algorithm>

namespace falcon {
namespace {
constexpr int kKeyEnter = 257, kKeyBackspace = 259, kKeyPadEnter = 335;
constexpr std::size_t kMaxPages = 100, kMaxPageChars = 1024;  // (BookEditScreen.MAX_PAGES, WritableBookContent.PAGE_EDIT_LENGTH)
constexpr int kPageWidth = 114, kLineHeight = 9, kShownLines = 14;  // (a page takes no more: MultiLineEditBox.setLineLimit)
constexpr int kPageTop = 44;  // the first line of the page (and the top of the console's pointer target for it)
}  // namespace

BookEditScreen::BookEditScreen(ScreenNavigator& navigator, const std::vector<std::string>& pages, std::string author, Done done)
    : Screen(navigator), author_(std::move(author)), done_(std::move(done)) {
    for (const std::string& page : pages) {
        const std::vector<char32_t> cps = decodeUtf8(page);
        pages_.emplace_back(cps.begin(), cps.end());
    }
    if (pages_.empty()) pages_.emplace_back();
}

void BookEditScreen::init() {
    const int y = height_ / 4 + 144;
    signButton_ = nullptr;  // (every build makes new widgets: the Sign and Close button is set again below)
    if (signing_) {  // BookSignScreen: the title box takes 15 characters, and Sign and Close is off while the title is blank
        EditBox& box = addEditBox(Rect{width_ / 2 - 57, 44, 114, 20}, "", 15);
        box.bordered = false;
        box.setText(title_);
        box.onChange = [this](const std::string& typed) {
            title_ = typed;
            if (signButton_ != nullptr) signButton_->active = !bookSignTitle(title_).empty();
        };
        if (!consoleStyle) setFocus(&box);  // typing goes straight in (on the console, A on the box opens the keyboard)
        signButton_ = &addButton(text("book.finalizeButton"), Rect{width_ / 2 - 98, y, 96, 20}, [this] {
            signed_ = true;
            onClose();
        });
        signButton_->active = !bookSignTitle(title_).empty();
        addButton(text("gui.cancel"), Rect{width_ / 2 + 2, y, 96, 20}, [this] {
            signing_ = false;
            relayout();
        });
        return;
    }
    addButton("<", Rect{width_ / 2 - 120, y, 20, 20}, [this] { turnPage(-1); });
    addButton(">", Rect{width_ / 2 + 100, y, 20, 20}, [this] { turnPage(1); });
    addButton(text("book.signButton"), Rect{width_ / 2 - 98, y, 96, 20}, [this] {
        signing_ = true;  // (the title page: it does not close the book)
        relayout();
    });
    addButton(text("gui.done"), Rect{width_ / 2 + 2, y, 96, 20}, [this] { onClose(); });
}

void BookEditScreen::addNavTargets(std::vector<NavTarget>& out) {
    if (consoleStyle && !signing_) out.push_back(NavTarget{Rect{width_ / 2 - kPageWidth / 2, kPageTop, kPageWidth, kShownLines * kLineHeight}});
}

void BookEditScreen::turnPage(int by) {
    if (by > 0 && page_ + 1 == static_cast<int>(pages_.size())) {
        if (pages_.size() < kMaxPages) pages_.emplace_back();
    }
    page_ = std::clamp(page_ + by, 0, static_cast<int>(pages_.size()) - 1);
}

// The on-screen keyboard types into the page. Its Done only returns to the page; its B closes the book (and keeps the pages).
void BookEditScreen::openPageKeyboard() {
    keyboardShown_ = true;
    navigator_.push(std::make_unique<KeyboardScreen>(navigator_, KeyboardTarget{
        .type = [this](unsigned int c) { charTyped(c); }, .key = [this](int k, int m) { return keyPressed(k, m); },
        .text = [this] { return encodeUtf8(pages_[static_cast<std::size_t>(page_)]); }, .back = [this] { onClose(); },
        .caret = [this] { return pages_[static_cast<std::size_t>(page_)].size(); },
        .title = [this] { return "Edit Book: Page " + std::to_string(page_ + 1) + " of " + std::to_string(pages_.size()); }, .enter = true}));
}

bool BookEditScreen::focusFirst() {
    if (!consoleStyle || keyboardShown_) return Screen::focusFirst();
    openPageKeyboard();
    return true;
}

bool BookEditScreen::mouseClicked(double x, double y, int button) {
    const int left = width_ / 2 - kPageWidth / 2;
    if (consoleStyle && !signing_ && x >= left && x < left + kPageWidth && y >= kPageTop && y < kPageTop + kShownLines * kLineHeight) {
        openPageKeyboard();
        return true;
    }
    return Screen::mouseClicked(x, y, button);
}

void BookEditScreen::onClose() {
    if (!finished_) {
        finished_ = true;
        std::vector<std::string> out;
        for (const std::u32string& page : pages_) out.push_back(encodeUtf8(page));
        // ponytail: vanilla's Escape on the title page closes without saving; Falcon's book keeps its pages on Escape everywhere.
        if (done_) done_(out, signed_ ? std::optional<std::string>(bookSignTitle(title_)) : std::nullopt);
    }
    Screen::onClose();
}

std::vector<std::u32string> BookEditScreen::wrap(const std::u32string& text) const {
    std::vector<std::u32string> lines(1);
    for (const char32_t c : text) {
        if (c == U'\n') {
            lines.emplace_back();
            continue;
        }
        std::u32string next = lines.back() + c;
        if (c == U' ' || font().width(encodeUtf8(next)) <= kPageWidth) {
            lines.back() = std::move(next);
            continue;
        }
        const std::size_t space = next.rfind(U' ');  // (whole words; one too long for a line is cut)
        lines.back() = space == std::u32string::npos ? next.substr(0, next.size() - 1) : next.substr(0, space + 1);
        lines.push_back(space == std::u32string::npos ? std::u32string(1, c) : next.substr(space + 1));
    }
    return lines;
}

void BookEditScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    const int left = width_ / 2 - kPageWidth / 2;
    if (signing_) {  // BookSignScreen: the prompt, the author and the warning (the title box is a widget)
        const std::string prompt = text("book.editTitle");
        g.text(prompt, static_cast<float>(width_ / 2 - g.textWidth(prompt) / 2), 34.0f, 0xFF000000u, false);
        const std::string by = formatLanguageString(text("book.byAuthor"), {author_});
        g.text(by, static_cast<float>(width_ / 2 - g.textWidth(by) / 2), 70.0f, 0xFF404040u, false);
        const std::vector<char32_t> warning = decodeUtf8(text("book.finalizeWarning"));
        const std::vector<std::u32string> lines = wrap(std::u32string(warning.begin(), warning.end()));
        for (std::size_t i = 0; i < lines.size(); ++i) {
            g.text(encodeUtf8(lines[i]), static_cast<float>(left), static_cast<float>(88 + static_cast<int>(i) * kLineHeight), 0xFF000000u, false);
        }
        Screen::render(g, mouseX, mouseY, time);
        return;
    }
    const std::string title = "Edit Book";
    g.text(title, static_cast<float>(width_ / 2 - g.textWidth(title) / 2), 20.0f, kWhite);
    const std::string label = "Page " + std::to_string(page_ + 1) + " of " + std::to_string(pages_.size());
    g.text(label, static_cast<float>(width_ / 2 - g.textWidth(label) / 2), 30.0f, kWhite);
    const std::vector<std::u32string> lines = wrap(pages_[static_cast<std::size_t>(page_)]);
    const bool caretOn = static_cast<long long>(time.millis / 300.0) % 2 == 0;
    for (std::size_t i = 0; i < lines.size() && i < static_cast<std::size_t>(kShownLines); ++i) {
        const std::string utf8 = encodeUtf8(lines[i]);
        g.text(utf8, static_cast<float>(left), static_cast<float>(kPageTop + static_cast<int>(i) * kLineHeight), 0xFF000000u, false);
    }
    if (caretOn && lines.size() <= static_cast<std::size_t>(kShownLines)) {  // the caret after the last character
        const int x = left + g.textWidth(encodeUtf8(lines.back()));
        g.text("_", static_cast<float>(x), static_cast<float>(kPageTop + static_cast<int>(lines.size() - 1) * kLineHeight), 0xFF000000u, false);
    }
    Screen::render(g, mouseX, mouseY, time);
}

bool BookEditScreen::keyPressed(int key, int mods) {
    if (signing_) {  // the title box has the keys; Enter signs, as Sign and Close does (only with a title)
        if ((key == kKeyEnter || key == kKeyPadEnter) && !bookSignTitle(title_).empty()) {
            signed_ = true;
            onClose();
            return true;
        }
        return Screen::keyPressed(key, mods);
    }
    std::u32string& page = pages_[static_cast<std::size_t>(page_)];
    if (key == kKeyEnter || key == kKeyPadEnter) {
        typeInto(page, U'\n');
        return true;
    }
    if (key == kKeyBackspace) {
        if (!page.empty()) page.pop_back();
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void BookEditScreen::charTyped(unsigned int codePoint) {
    if (signing_) {
        Screen::charTyped(codePoint);
        return;
    }
    if (codePoint < 32 || codePoint == 127 || codePoint == 0xA7) return;  // (StringUtil.isAllowedChatCharacter)
    typeInto(pages_[static_cast<std::size_t>(page_)], static_cast<char32_t>(codePoint));
}

void BookEditScreen::typeInto(std::u32string& page, char32_t c) const {
    if (page.size() >= kMaxPageChars) return;
    page.push_back(c);
    if (wrap(page).size() > static_cast<std::size_t>(kShownLines)) page.pop_back();  // (the page is full)
}

}  // namespace falcon
