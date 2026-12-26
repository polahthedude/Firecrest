#include "falcon/ui/keyboard_screen.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cctype>

namespace falcon {
namespace {

constexpr int kStep = 20, kRowStep = 18, kKeyH = 16;  // a key is 18 x 16, 2 apart
constexpr int kPanelW = 10 * kStep + 46 + 10;
constexpr int kWordColumns = 2, kWordRows = 4, kWordH = 12, kWordsH = kWordRows * kWordH + 14;  // the words over the keys, and the line under them

std::string bareWord(const std::string& word) { return word.starts_with("minecraft:") ? word.substr(10) : word; }

// What the @ words mean, while one is pointed at.
constexpr std::pair<const char*, const char*> kWho[] = {{"@a", "Every player"}, {"@e", "Every entity"}, {"@n", "The nearest entity"}, {"@p", "The nearest player"}, {"@r", "A player at random"},
                                                        {"@s", "You"}, {"~ ~ ~", "Where you stand"}, {"~ ~", "Where you stand"}};

std::string fitted(GuiGraphics& g, std::string text, int width) {
    if (g.textWidth(text) <= width) return text;
    while (!text.empty() && g.textWidth(text + "...") > width) text.pop_back();
    return text + "...";
}

// The three rows under the digits, staggered as on the picture of LCE's keyboard: letters, or the symbols page.
constexpr const char* kLetters[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm,."};
constexpr const char* kSymbols[] = {"!@#$%^&*()", "-_=+[]{};", "'\":/?<>~|"};

}  // namespace

KeyboardScreen::KeyboardScreen(ScreenNavigator& navigator, EditBox& box)
    : KeyboardScreen(navigator, KeyboardTarget{[&box](unsigned int c) { box.charTyped(c); }, [&box](int k, int m) { return box.keyPressed(k, m); },
                                               [&box] { return box.text(); }, nullptr, nullptr, [&box] { return box.caret(); }, nullptr, nullptr, nullptr, nullptr}) {}

void KeyboardScreen::finish(bool back) {
    const std::function<void()> then = back && target_.back ? target_.back : target_.done;
    onClose();
    navigator_.popBeneath();
    if (then) then();
}

void KeyboardScreen::typed(const std::function<void()>& change) {
    change();
    if (!target_.words) return;
    firstWord_ = 0;
    relayout();
}

void KeyboardScreen::turnWords(int by) {
    constexpr std::size_t kShown = kWordColumns * kWordRows - 1;  // (the last place is "More")
    if (words_.size() <= kShown + 1) return;
    const std::size_t pages = (words_.size() + kShown - 1) / kShown, page = firstWord_ / kShown;
    firstWord_ = (page + pages + static_cast<std::size_t>(by + static_cast<int>(pages))) % pages * kShown;
    relayout();
}

bool KeyboardScreen::mouseScrolled(double x, double y, double dy) {
    if (words_.empty() || dy == 0.0) return Screen::mouseScrolled(x, y, dy);
    turnWords(dy > 0.0 ? -1 : 1);
    return true;
}

bool KeyboardScreen::open() const { return target_.behind && !secondScreen.menu; }

void KeyboardScreen::init() {
    head_ = open() ? 7 : 42;
    const int h = head_ + 5 * kRowStep + 6;
    words_ = target_.words ? target_.words() : std::vector<std::string>();
    note_ = target_.note ? target_.note() : std::string();
    if (firstWord_ >= words_.size()) firstWord_ = 0;
    const bool withWords = !words_.empty() || !note_.empty();
    const int room = target_.words ? kWordsH : 0;
    keysTop_ = open() ? height_ - h - 1 : std::max(4, (height_ - h - room) / 2 - (room > 0 ? 0 : 10)) + room;
    panel_ = {width_ / 2 - kPanelW / 2, keysTop_ - (withWords ? kWordsH : 0), kPanelW, h + (withWords ? kWordsH : 0)};
    const int left = panel_.x + 8, top = keysTop_ + head_;
    wordButtons_.clear();
    constexpr std::size_t kPlaces = kWordColumns * kWordRows;
    const bool more = words_.size() > kPlaces;
    const std::size_t shown = std::min(words_.size() - firstWord_, more ? kPlaces - 1 : kPlaces);
    const auto place = [&](std::size_t i) {
        const int w = (kPanelW - 16) / kWordColumns, at = static_cast<int>(i);
        return Rect{left + at % kWordColumns * w, keysTop_ + head_ - 4 - kWordsH + at / kWordColumns * kWordH, w - 1, kWordH - 1};
    };
    for (std::size_t i = 0; i < shown; ++i) {
        const std::size_t index = firstWord_ + i;
        wordButtons_.emplace_back(&addButton("", place(i), [this, index] { typed([&] { target_.pick(index); }); }), words_[index]);
    }
    if (more) wordButtons_.emplace_back(&addButton("", place(kPlaces - 1), [this] { turnWords(1); }), "");
    // `units` of kStep across, at `at` units from the left of row `row`.
    const auto key = [&](std::string label, int row, double at, double units, std::function<void()> press) {
        addButton(std::move(label), {left + static_cast<int>(at * kStep), top + row * kRowStep, static_cast<int>(units * kStep) - 2, kKeyH}, std::move(press));
    };
    const auto typeKey = [&](char c, int row, double at) {
        const char shown = shift_ && !symbols_ ? static_cast<char>(std::toupper(static_cast<unsigned char>(c))) : c;
        key(std::string(1, shown), row, at, 1, [this, shown] { typed([&] { target_.type(static_cast<unsigned char>(shown)); }); });
    };
    for (int i = 0; i < 10; ++i) typeKey("1234567890"[i], 0, i);
    key("Delete", 0, 10, 2.3, [this] { typed([this] { target_.key(259, 0); }); });
    const char* const* rows = symbols_ ? kSymbols : kLetters;
    for (int i = 0; rows[0][i] != '\0'; ++i) typeKey(rows[0][i], 1, 1 + i);
    for (int i = 0; rows[1][i] != '\0'; ++i) typeKey(rows[1][i], 2, 0.5 + i);
    key("Enter", 2, 9.5, 2, [this] {
        if (target_.words) finish(false);  // (the chat: Enter sends)
        else target_.key(257, 0);
    });
    key("Shift", 3, 0, 2, [this] {
        shift_ = !shift_;
        relayout();
    });
    for (int i = 0; rows[2][i] != '\0'; ++i) typeKey(rows[2][i], 3, 2 + i);
    key(symbols_ ? "abc" : "#+=", 4, 0, 2, [this] {
        symbols_ = !symbols_;
        relayout();
    });
    key("Space", 4, 2, 5, [this] { typed([this] { target_.type(' '); }); });
    key("<", 4, 7, 1, [this] { typed([this] { target_.key(263, 0); }); });
    key(">", 4, 8, 1, [this] { typed([this] { target_.key(262, 0); }); });
    key(target_.doneLabel, 4, 9, 2.3, [this] { finish(false); });
}

bool KeyboardScreen::keyPressed(int key, int mods) {
    if (key == 259 || key == 261 || (key >= 262 && key <= 265 && (mods & 1) != 0)) {
        bool used = false;
        typed([&] { used = target_.key(key, mods); });
        return used;
    }  // (Backspace, Delete; shift+arrows edit)
    if (key == 256) {
        finish(true);
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void KeyboardScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    constexpr int kBar = 18;
    const int barTop = panel_.y - kBar - 3;
    if (open()) target_.behind(graphics, width_, barTop);
    else ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    consolePanel(graphics, panel_.x, panel_.y, panel_.width, panel_.height);
    const std::string title = target_.title ? target_.title() : "Keyboard";
    if (!open()) graphics.text(title, static_cast<float>(panel_.x + panel_.width / 2 - graphics.textWidth(title) / 2), static_cast<float>(panel_.y + 7), 0xFF404040u, false);
    // The text on its bar, the caret where it is.
    const int edge = consolePromptLeft(graphics, width_), bx = open() ? edge + 2 : panel_.x + 8, by = open() ? barTop + 2 : panel_.y + 20, bw = open() ? width_ - 2 * edge - 4 : panel_.width - 16;
    consoleField(graphics, bx - 1, by - 1, bw + 2, kBar - 2, true);
    const std::vector<char32_t> chars = decodeUtf8(target_.text());
    const std::u32string text(chars.begin(), chars.end());
    const std::size_t caret = std::min(text.size(), target_.caret ? target_.caret() : text.size());
    std::string before = encodeUtf8(text.substr(0, caret));
    const std::string after = encodeUtf8(text.substr(caret));
    while (!before.empty() && graphics.textWidth(before) > bw - 12) before.erase(0, 1);  // (a long text shows its end)
    graphics.text(before, static_cast<float>(bx + 3), static_cast<float>(by + 3), 0xFFFFFFFFu);
    const int caretX = bx + 3 + graphics.textWidth(before);
    graphics.text(after, static_cast<float>(caretX + 1), static_cast<float>(by + 3), 0xFFFFFFFFu);
    if (static_cast<long long>(time.millis / 500.0) % 2 == 0) {
        if (after.empty()) graphics.text("_", static_cast<float>(caretX + 1), static_cast<float>(by + 3), 0xFFFFFFFFu);
        else graphics.fill(caretX, by + 2, caretX + 1, by + 12, 0xFFFFFFFFu);
    }
    Screen::render(graphics, mouseX, mouseY, time);
    // The words, over their buttons: dark bars (green when chosen); the line under them has the whole of a word that was cut.
    std::string note = note_;
    for (const auto& [button, word] : wordButtons_) {
        const Widget& b = *button;
        const bool on = b.isHovered();
        const std::string shown = word.empty() ? "More (" + std::to_string(words_.size()) + ")" : bareWord(word);
        graphics.fill(b.x, b.y, b.x + b.width, b.y + b.height, on ? 0xFFDDEEDDu : 0xFF8B8B8Bu);
        graphics.fill(b.x + 1, b.y + 1, b.x + b.width - 1, b.y + b.height - 1, on ? 0xFF5A7D50u : 0xFF3C3C3Cu);
        const std::string cut = fitted(graphics, shown, b.width - 8);
        graphics.text(cut, static_cast<float>(b.x + 4), static_cast<float>(b.y + 2), word.empty() ? 0xFFF0D060u : 0xFFFFFFFFu);
        if (on && cut != shown) note = shown;
        for (const auto& [who, meaning] : kWho) {
            if (on && word == who) note = meaning;
        }
    }
    if (!note.empty()) graphics.text(fitted(graphics, note, bw), static_cast<float>(bx), static_cast<float>(keysTop_ + head_ - 4 - kWordsH + kWordRows * kWordH + 2), 0xFF404040u, false);
}

}  // namespace falcon
