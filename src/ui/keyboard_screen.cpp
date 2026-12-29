#include "falcon/ui/keyboard_screen.hpp"

#include "falcon/ui/menu_colors.hpp"

#include "falcon/platform/control_schemes.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cctype>

namespace falcon {
namespace {

constexpr int kWordColumns = 2, kWordRows = 4, kWordH = 12, kWordsH = kWordRows * kWordH + 14;  // the words over the keys, and the line under them
constexpr int kBar = 18;                                                                        // the text on a bar of its own

std::string bareWord(const std::string& word) { return word.starts_with("minecraft:") ? word.substr(10) : word; }

// What the @ words mean, while one is pointed at.
constexpr std::pair<const char*, const char*> kWho[] = {{"@a", "Every player"}, {"@e", "Every entity"}, {"@n", "The nearest entity"}, {"@p", "The nearest player"}, {"@r", "A player at random"},
                                                        {"@s", "You"}, {"~ ~ ~", "Where you stand"}, {"~ ~", "Where you stand"}};

// LCE's keys: four rows of ten, then the wide Space and seven more. With Shift, what a real keyboard has there.
constexpr const char* kKeys[2][5] = {{"1234567890", "qwertyuiop", "asdfghjkl;", "zxcvbnm,./", "\\[]`-='"}, {"!@#$%^&*()", "QWERTYUIOP", "ASDFGHJKL:", "ZXCVBNM<>?", "|{}~_+\""}};

// A cell of the columns at the keyboard's sides, and Space: a yellow sign, and before it the button that does the same.
class SignKey : public Button {
public:
    enum class Sign { Left, Right, Up, Down, Shift, Delete, Enter, Tick, Space };
    SignKey(Sign sign, std::string glyph, const Rect& r) : Button("", r.x, r.y, r.width, r.height), sign_(sign), glyph_(std::move(glyph)) {}
    bool lit = false;  // (Shift, while it is on)

protected:
    void renderContents(GuiGraphics& g) override {
        const bool on = isHovered(), classic = promptsAreClassic();
        if (sign_ == Sign::Space) {
            drawBackground(g);
        } else {
            g.fill(x, y, x + width, y + height, menuColors.keyDark);
            g.fill(x, y, x + width, y + height - 1, menuColors.keyLight);
            g.fill(x + 1, y + 1, x + width, y + height - 1, on ? 0xFF8F9CF0u : lit ? 0xFFC8B060u : menuColors.key);
        }
        const int glyph = glyph_.empty() ? 0 : padGlyphWidth(glyph_, classic, true) + 2, middle = y + height / 2;
        int at = x + (width - glyph - kWidth) / 2;
        if (glyph > 0) drawPadGlyph(g, glyph_, sign_ == Sign::Space ? x + 3 : at, middle - 1, classic, 0xFFE0E0E0u, true);
        if (sign_ != Sign::Space) at += glyph;
        else at = x + width / 2 - 6;
        g.pushPose();
        g.pose().translate(static_cast<float>(at), static_cast<float>(middle - 5));
        g.pose().scale(0.5f);
        // The sign in half units, on a field of 22 x 20: its white edge first, then the yellow a unit in.
        for (int pass = 0; pass < 2; ++pass) {
            const std::uint32_t c = pass == 0 ? 0xFFFFFFFFu : 0xFFFFE000u;
            const auto box = [&](int x0, int y0, int x1, int y1) {
                const int in = pass == 0 ? 1 : 0;
                g.fill(x0 - in, y0 - in, x1 + in, y1 + in, c);
            };
            switch (sign_) {
                case Sign::Left:
                    for (int i = 0; i < 6; ++i) box(4 + i, 10 - i, 5 + i, 10 + i + 1);
                    break;
                case Sign::Right:
                    for (int i = 0; i < 6; ++i) box(12 - i, 10 - i, 13 - i, 10 + i + 1);
                    break;
                case Sign::Up:
                    for (int i = 0; i < 6; ++i) box(10 - i, 6 + i, 11 + i, 7 + i);
                    break;
                case Sign::Down:
                    for (int i = 0; i < 6; ++i) box(10 - i, 13 - i, 11 + i, 14 - i);
                    break;
                case Sign::Shift:
                    for (int i = 0; i < 6; ++i) box(9 - i, 3 + i, 12 + i, 4 + i);
                    box(8, 9, 13, 16);
                    break;
                case Sign::Delete:
                    for (int i = 0; i < 6; ++i) box(1 + i, 10 - i, 2 + i, 10 + i + 1);
                    box(7, 5, 20, 16);
                    break;
                case Sign::Enter:
                    for (int i = 0; i < 5; ++i) box(3 + i, 12 - i, 4 + i, 12 + i + 1);
                    box(8, 11, 17, 14), box(15, 4, 18, 14);
                    break;
                case Sign::Tick:
                    for (int i = 0; i < 5; ++i) box(2 + i, 9 + i, 5 + i, 12 + i);
                    for (int i = 0; i < 10; ++i) box(7 + i, 13 - i, 10 + i, 16 - i);
                    break;
                case Sign::Space: box(0, 8, 3, 14), box(0, 12, 24, 15), box(21, 8, 24, 14); break;
            }
        }
        if (sign_ == Sign::Delete)
            for (int i = 0; i < 6; ++i) g.fill(10 + i, 8 + i, 12 + i, 9 + i, menuColors.keyDark), g.fill(15 - i, 8 + i, 17 - i, 9 + i, menuColors.keyDark);
        g.popPose();
    }

private:
    static constexpr int kWidth = 11;
    Sign sign_;
    std::string glyph_;
};

}  // namespace

KeyboardScreen::KeyboardScreen(ScreenNavigator& navigator, KeyboardTarget target) : Screen(navigator), target_(std::move(target)) { padTyping = true; }

KeyboardScreen::KeyboardScreen(ScreenNavigator& navigator, EditBox& box)
    : KeyboardScreen(navigator, KeyboardTarget{.type = [&box](unsigned int c) { box.charTyped(c); },
                                               .key = [&box](int k, int m) { return box.keyPressed(k, m); },
                                               .text = [&box] { return box.text(); },
                                               .closed = [&box, was = box.focused] { box.focused = was; },
                                               .caret = [&box] { return box.caret(); },
                                               .field = [&box] { return Rect{box.x, box.y, box.width, box.height}; }}) {
    box.focused = true;
}

KeyboardScreen::~KeyboardScreen() { padTyping = false; }

void KeyboardScreen::finish(bool back) {
    const std::function<void()> then = back && target_.back ? target_.back : target_.done;
    if (target_.closed) target_.closed();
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
bool KeyboardScreen::hasBar() const { return open() || !target_.field || covered_ || secondScreen.menu; }

void KeyboardScreen::init() {
    const bool fingers = secondScreen.roomy();
    const int side = fingers ? 40 : 31, step = fingers ? (width_ - 2 * side - 18) / 10 : 20;
    const int w = 10 * step + 4 + 2 * side + 14, title = open() ? 5 : 18;
    words_ = target_.words ? target_.words() : std::vector<std::string>();
    note_ = target_.note ? target_.note() : std::string();
    if (firstWord_ >= words_.size()) firstWord_ = 0;
    const bool withWords = !words_.empty() || !note_.empty();
    const int above = title + (hasBar() && !open() ? kBar : 0), room = withWords ? kWordsH : 0;  // over the words, and theirs
    const int rowStep = fingers ? std::min(30, (height_ - above - (target_.words ? kWordsH : 0) - 11) / 5) : 16;
    const int h = above + room + 5 * rowStep + 9;
    // At the foot of the screen, or at its top where it would hide what is typed into.
    int top = height_ - h - 1;
    if (target_.field && !hasBar()) {
        const Rect field = target_.field();
        if (field.y + field.height > top + 5) {
            if (field.y > h + 3) top = 1;
            else return covered_ = true, init();  // (hidden wherever the keyboard goes: with a bar, then)
        }
    }
    panel_ = {(width_ - w) / 2, std::max(1, top), w, h};
    wordsTop_ = panel_.y + above;

    wordButtons_.clear();
    constexpr std::size_t kPlaces = kWordColumns * kWordRows;
    const bool more = words_.size() > kPlaces;
    const std::size_t shown = std::min(words_.size() - firstWord_, more ? kPlaces - 1 : kPlaces);
    const auto place = [&](std::size_t i) {
        const int each = (w - 12) / kWordColumns, at = static_cast<int>(i);
        return Rect{panel_.x + 6 + at % kWordColumns * each, wordsTop_ + at / kWordColumns * kWordH, each - 1, kWordH - 1};
    };
    const int well = panel_.x + 7 + side, keysTop = wordsTop_ + room;
    const auto sign = [&](SignKey::Sign s, const char* glyph, int x, int from, int units, std::function<void()> press) -> SignKey& {  // (six units to a column)
        const int tall = 5 * rowStep + 4, y0 = keysTop + tall * from / 6, y1 = keysTop + tall * (from + units) / 6;
        auto& key = addWidget<SignKey>(s, glyph, Rect{x, y0, side, y1 - y0});
        key.onPress = std::move(press);
        return key;
    };
    const auto send = [this](int key) {
        return [this, key] { typed([&] { target_.key(key, 0); }); };
    };
    const auto upDown = [&](int key, int by) -> std::function<void()> {  // (the words' other pages, while there are any)
        if (words_.empty()) return send(key);
        return [this, by] { turnWords(by); };
    };
    const bool classic = promptsAreClassic();
    const int leftX = panel_.x + 4, rightX = well + 10 * step + 7;
    // (the keys first: the pointer starts on 1)
    well_ = {well, keysTop, 10 * step + 4, 5 * rowStep + 4};
    const char* const* rows = kKeys[shift_ ? 1 : 0];
    const auto key = [&](char c, const Rect& r) {
        addButton(std::string(1, c), r, [this, c] { typed([&] { target_.type(static_cast<unsigned char>(c)); }); });
    };
    for (int row = 0; row < 4; ++row)
        for (int i = 0; i < 10; ++i) key(rows[row][i], {well + 2 + i * step, keysTop + 2 + row * rowStep, step - 1, rowStep - 1});
    const int small = step * 4 / 5, space = 10 * step - 7 * small, last = keysTop + 2 + 4 * rowStep;
    addWidget<SignKey>(SignKey::Sign::Space, classic ? "Y" : "2", Rect{well + 2, last, space - 1, rowStep - 1}).onPress = [this] { typed([this] { target_.type(' '); }); };
    for (int i = 0; i < 7; ++i) key(rows[4][i], {well + 2 + space + i * small, last, small - 1, rowStep - 1});

    sign(SignKey::Sign::Left, classic ? "L" : "", leftX, 0, 2, send(263));
    sign(SignKey::Sign::Up, "", leftX, 2, 1, upDown(265, -1));
    if (target_.enter) sign(SignKey::Sign::Enter, "", leftX, 3, 1, send(257));
    else sign(SignKey::Sign::Down, "", leftX, 3, 1, upDown(264, 1));
    sign(SignKey::Sign::Shift, "-", leftX, 4, 2, [this] { shift(); }).lit = shift_;
    sign(SignKey::Sign::Right, classic ? "R" : "", rightX, 0, 2, send(262));
    sign(SignKey::Sign::Delete, classic ? "X" : "1", rightX, 2, 2, send(259));
    sign(SignKey::Sign::Tick, "+", rightX, 4, 2, [this] { finish(false); });

    for (std::size_t i = 0; i < shown; ++i) {
        const std::size_t index = firstWord_ + i;
        wordButtons_.emplace_back(&addButton("", place(i), [this, index] { typed([&] { target_.pick(index); }); }), words_[index]);
    }
    if (more) wordButtons_.emplace_back(&addButton("", place(kPlaces - 1), [this] { turnWords(1); }), "");
}

void KeyboardScreen::shift() {
    shift_ = !shift_;
    relayout();
}

bool KeyboardScreen::keyPressed(int key, int mods) {
    if (key == 259 || key == 261 || (key >= 262 && key <= 265 && (mods & 1) != 0)) {
        bool used = false;
        typed([&] { used = target_.key(key, mods); });
        return used;
    }  // (Backspace, Delete; shift+arrows edit)
    if (key == 256 || key == 257) {  // (Enter: the + button while this is open)
        finish(key == 256);
        return true;
    }
    if (key == 280) {  // (Caps Lock: the - button)
        navigator_.playButtonClick();
        shift();
        return true;
    }
    if (key >= 262 && key <= 265) return step(key == 262 ? 1 : key == 263 ? -1 : 0, key == 264 ? 1 : key == 265 ? -1 : 0), true;
    if (key == 258) {  // Tab: the bumpers, the caret
        typed([&] { target_.key((mods & 1) != 0 ? 263 : 262, 0); });
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void KeyboardScreen::step(int dx, int dy) {
    double px = 0.0, py = 0.0;
    navigator_.pointerPosition(px, py);
    // How far (x, y) is from a key, across and down.
    const auto away = [](const Widget& w, double x, double y) {
        return std::pair{std::max({w.x - x, x - (w.x + w.width), 0.0}), std::max({w.y - y, y - (w.y + w.height), 0.0})};
    };
    const Widget* at = nullptr;
    double least = 1e18;
    for (const auto& w : widgets_) {
        const auto [ax, ay] = away(*w, px, py);
        if (ax + ay < least) least = ax + ay, at = w.get();
    }
    if (at == nullptr) return;
    const auto middle = [](const Widget& w) { return std::pair{w.x + w.width / 2.0, w.y + w.height / 2.0}; };
    const Widget* to = nullptr;
    if (least > 0.0) {
        to = at;  // (from nowhere: onto the nearest)
    } else {
        const auto [cx, cy] = middle(*at);
        if (std::abs(px - steppedX_) > 1.0 || std::abs(py - steppedY_) > 1.0) lineX_ = std::clamp(px, at->x + 1.0, at->x + at->width - 1.0), lineY_ = std::clamp(py, at->y + 1.0, at->y + at->height - 1.0);
        // The nearest that way on the line; none: the furthest the other way, so it goes round.
        double bestScore = 1e18;
        for (const auto& w : widgets_) {
            if (w.get() == at) continue;
            const auto [wx, wy] = middle(*w);
            const auto [ax, ay] = away(*w, lineX_, lineY_);
            const double off = dx != 0 ? ay : ax;
            if (off > 2.0) continue;
            const double along = (wx - cx) * dx + (wy - cy) * dy;
            // Beside it, not a key that shares its row (or its column).
            const bool past = dx != 0 ? (dx > 0 ? w->x >= at->x + at->width : w->x + w->width <= at->x) : (dy > 0 ? w->y >= at->y + at->height : w->y + w->height <= at->y);
            const bool before = dx != 0 ? (dx < 0 ? w->x >= at->x + at->width : w->x + w->width <= at->x) : (dy < 0 ? w->y >= at->y + at->height : w->y + w->height <= at->y);
            if (!past && !before) continue;
            const double score = (past ? along : 1e6 + along) + off / 10.0;
            if (score < bestScore) bestScore = score, to = w.get();
        }
    }
    if (to == nullptr) return;
    const auto [x, y] = middle(*to);
    if (dx != 0 || least > 0.0) lineX_ = x;
    if (dy != 0 || least > 0.0) lineY_ = y;
    navigator_.pointAt(x, y);
    navigator_.pointerPosition(steppedX_, steppedY_);
    navigator_.playMenuSound("falcon:ui.focus");
}

// 2 or Y is Space and 1 or X deletes, wherever the pointer is.
bool KeyboardScreen::mouseClicked(double x, double y, int button) {
    if (button == 1 || (button == 0 && navigator_.isShiftDown())) {
        navigator_.playButtonClick();
        typed([&] {
            if (button == 1) target_.type(' ');
            else target_.key(259, 0);
        });
        return true;
    }
    return Screen::mouseClicked(x, y, button);
}

void KeyboardScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    const int barTop = panel_.y - kBar - 3;
    if (open()) target_.behind(graphics, width_, barTop);
    else renderBeneath(graphics, time, 0);
    graphics.renderer().flush();
    // The panel lets the screen under it show through, but for the well and the columns.
    const Rect& p = panel_;
    graphics.fill(p.x + 1, p.y, p.x + p.width - 1, p.y + p.height, 0xFF000000u & 0xC0FFFFFFu);
    graphics.fill(p.x, p.y + 1, p.x + p.width, p.y + p.height - 1, 0x60000000u);
    graphics.fill(p.x + 1, p.y + 1, p.x + p.width - 1, p.y + p.height - 1, withAlphaOf(0xB8000000u, menuColors.panel));
    graphics.fill(p.x + 1, p.y + 1, p.x + p.width - 1, p.y + 3, withAlphaOf(0xC0000000u, menuColors.light));
    graphics.fill(p.x + 1, p.y + 3, p.x + 3, p.y + p.height - 1, withAlphaOf(0xC0000000u, menuColors.light));
    graphics.fill(p.x + 3, p.y + p.height - 3, p.x + p.width - 1, p.y + p.height - 1, withAlphaOf(0xA0000000u, menuColors.dark));
    graphics.fill(p.x + p.width - 3, p.y + 3, p.x + p.width - 1, p.y + p.height - 3, withAlphaOf(0xA0000000u, menuColors.dark));
    consoleWell(graphics, well_.x, well_.y, well_.width, well_.height);
    const std::string title = target_.title ? target_.title() : "Keyboard";
    if (!open()) {
        const float scale = 1.5f * static_cast<float>(graphics.textWidth(title)) < static_cast<float>(p.width - 20) ? 1.5f : 1.0f;
        graphics.pushPose();
        graphics.pose().translate(static_cast<float>(p.x + p.width / 2) - scale * static_cast<float>(graphics.textWidth(title)) / 2.0f, static_cast<float>(p.y + 10) - 4.0f * scale);
        graphics.pose().scale(scale);
        graphics.text(title, 0.0f, 0.0f, menuColors.pack ? menuColors.ink : 0xFF303030u, false);
        graphics.popPose();
    }
    if (hasBar()) {  // the text on its bar, the caret where it is
        const int edge = consolePromptLeft(graphics, width_), bx = open() ? edge + 2 : p.x + 8, by = open() ? barTop + 2 : p.y + 19, bw = open() ? width_ - 2 * edge - 4 : p.width - 16;
        consoleField(graphics, bx - 1, by - 1, bw + 2, kBar - 2, true);
        const std::vector<char32_t> chars = decodeUtf8(target_.text());
        const std::u32string text(chars.begin(), chars.end());
        const std::size_t caret = std::min(text.size(), target_.caret ? target_.caret() : text.size());
        std::u32string from = text.substr(0, caret);
        while (!from.empty() && graphics.textWidth(encodeUtf8(from)) > bw - 12) from.erase(0, 1);  // (a long text shows its end)
        const std::string before = encodeUtf8(from), after = encodeUtf8(text.substr(caret));
        graphics.pushScissor(bx, by, bx + bw, by + kBar);
        graphics.text(before, static_cast<float>(bx + 3), static_cast<float>(by + 3), 0xFFFFFFFFu);
        const int caretX = bx + 3 + graphics.textWidth(before);
        graphics.text(after, static_cast<float>(caretX + 1), static_cast<float>(by + 3), 0xFFFFFFFFu);
        if (static_cast<long long>(time.millis / 500.0) % 2 == 0) {
            if (after.empty()) graphics.text("_", static_cast<float>(caretX + 1), static_cast<float>(by + 3), 0xFFFFFFFFu);
            else graphics.fill(caretX, by + 2, caretX + 1, by + 12, 0xFFFFFFFFu);
        }
        graphics.popScissor();
    }
    Screen::render(graphics, mouseX, mouseY, time);
    // The words, over their buttons: dark bars (green when chosen).
    std::string note = note_;
    for (const auto& [button, word] : wordButtons_) {
        const Widget& b = *button;
        const bool on = b.isHovered();
        const std::string shown = word.empty() ? "More (" + std::to_string(words_.size()) + ")" : bareWord(word);
        graphics.fill(b.x, b.y, b.x + b.width, b.y + b.height, on ? 0xFFDDEEDDu : 0xFF8B8B8Bu);
        graphics.fill(b.x + 1, b.y + 1, b.x + b.width - 1, b.y + b.height - 1, on ? 0xFF5A7D50u : 0xFF3C3C3Cu);
        graphics.textIn(shown, static_cast<float>(b.x + 4), static_cast<float>(b.y + 2), b.width - 8, word.empty() ? 0xFFF0D060u : 0xFFFFFFFFu, on);
        for (const auto& [who, meaning] : kWho) {
            if (on && word == who) note = meaning;
        }
    }
    if (!note.empty()) graphics.textIn(note, static_cast<float>(p.x + 8), static_cast<float>(wordsTop_ + kWordRows * kWordH + 2), p.width - 16, menuColors.pack ? menuColors.ink : 0xFF303030u, /*pointed=*/true, false);
}

}  // namespace falcon
