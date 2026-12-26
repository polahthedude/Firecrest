#include "falcon/game/sign_edit_screen.hpp"

#include "falcon/ui/gui_graphics.hpp"
#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>

namespace falcon {
namespace {
constexpr int kKeyEnter = 257, kKeyTab = 258, kKeyBackspace = 259, kKeyDelete = 261, kKeyRight = 262, kKeyLeft = 263, kKeyDown = 264, kKeyUp = 265,
              kKeyHome = 268, kKeyEnd = 269, kKeyPadEnter = 335;
}

SignEditScreen::SignEditScreen(ScreenNavigator& navigator, const SignSideText& text, bool hanging, bool wall, std::string wood, Done done)
    : Screen(navigator), text_(text), hanging_(hanging), wall_(wall), wood_(std::move(wood)), done_(std::move(done)) {
    for (std::size_t i = 0; i < 4; ++i) {
        const std::vector<char32_t> cps = decodeUtf8(text.lines[i]);
        lines_[i].assign(cps.begin(), cps.end());
    }
    caret_ = lines_[0].size();
}

void SignEditScreen::init() {
    addButton(text("gui.done"), Rect{width_ / 2 - 100, height_ / 4 + 144, 200, 20}, [this] { onClose(); });
}

int SignEditScreen::lineWidth(const std::u32string& line) const { return font().width(encodeUtf8(line)); }

bool SignEditScreen::focusFirst() {
    if (!consoleStyle || keyboardShown_) return Screen::focusFirst();
    keyboardShown_ = true;
    navigator_.push(std::make_unique<KeyboardScreen>(navigator_, KeyboardTarget{
        .type = [this](unsigned int c) { charTyped(c); }, .key = [this](int k, int m) { return keyPressed(k, m); },
        .text = [this] { return encodeUtf8(lines_[static_cast<std::size_t>(line_)]); }, .done = [this] { onClose(); }, .caret = [this] { return caret_; },
        .title = [this] { return "Edit Sign: Line " + std::to_string(line_ + 1) + " of 4"; }}));
    return true;
}

void SignEditScreen::onClose() {
    if (!finished_) {
        finished_ = true;
        std::array<std::string, 4> out;
        for (std::size_t i = 0; i < 4; ++i) out[i] = encodeUtf8(lines_[i]);
        if (done_) done_(out);
    }
    Screen::onClose();
}

void SignEditScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    const std::string title = text(hanging_ ? "hanging_sign.edit" : "sign.edit");
    g.text(title, static_cast<float>(width_ / 2 - g.textWidth(title) / 2), 40.0f, kWhite);
    // The picture: SignEditScreen's gui/signs/<wood> (24 x 26, 3.9 times over, a wall sign's top 12 rows only), HangingSignEditScreen's
    // gui/hanging_signs/<wood> (16 x 16, 4.5 times over).
    const int centerY = hanging_ ? 125 : 90;
    if (hanging_) {
        g.blit(g.textures().get("gui/hanging_signs/" + wood_ + ".png"), width_ / 2 - 36, centerY - 13 - 36, 0.0f, 0.0f, 72, 72, 16, 16, 16, 16);
    } else {
        const int rows = wall_ ? 12 : 26;
        g.blit(g.textures().get("gui/signs/" + wood_ + ".png"), width_ / 2 - 47, centerY + 27 - 51, 0.0f, 0.0f, 94, rows * 39 / 10, 24, rows, 24, 26);
    }
    // The lines (AbstractSignEditScreen.renderSignText): centred, the dark colour unless it glows, the caret blinking every 300 ms.
    const std::uint32_t argb = 0xFF000000u | (text_.glow ? dyeTextColor(text_.color) : signDarkColor(text_));
    const int lineHeight = signLineHeight(hanging_);
    const bool caretOn = static_cast<long long>(time.millis / 300.0) % 2 == 0;
    for (int i = 0; i < 4; ++i) {
        const std::u32string& line = lines_[static_cast<std::size_t>(i)];
        const std::string utf8 = encodeUtf8(line);
        const int w = g.textWidth(utf8);
        const int x = width_ / 2 - w / 2, y = centerY + i * lineHeight - 2 * lineHeight;
        g.text(utf8, static_cast<float>(x), static_cast<float>(y), argb, false);
        if (i == line_ && caretOn) {
            const int cx = x + g.textWidth(encodeUtf8(line.substr(0, caret_)));
            if (caret_ >= line.size()) g.text("_", static_cast<float>(cx), static_cast<float>(y), argb, false);
            else g.fill(cx, y - 1, cx + 1, y + 9, argb);
        }
    }
    Screen::render(g, mouseX, mouseY, time);
}

bool SignEditScreen::keyPressed(int key, int mods) {
    std::u32string& line = lines_[static_cast<std::size_t>(line_)];
    if (key == kKeyUp) {
        line_ = (line_ + 3) & 3;
        caret_ = lines_[static_cast<std::size_t>(line_)].size();
        return true;
    }
    if (key == kKeyDown || key == kKeyEnter || key == kKeyPadEnter || key == kKeyTab) {
        line_ = (line_ + 1) & 3;
        caret_ = lines_[static_cast<std::size_t>(line_)].size();
        return true;
    }
    if (key == kKeyBackspace) {
        if (caret_ > 0) line.erase(--caret_, 1);
        return true;
    }
    if (key == kKeyDelete) {
        if (caret_ < line.size()) line.erase(caret_, 1);
        return true;
    }
    if (key == kKeyLeft) {
        caret_ = caret_ > 0 ? caret_ - 1 : 0;
        return true;
    }
    if (key == kKeyRight) {
        caret_ = std::min(line.size(), caret_ + 1);
        return true;
    }
    if (key == kKeyHome) {
        caret_ = 0;
        return true;
    }
    if (key == kKeyEnd) {
        caret_ = line.size();
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void SignEditScreen::charTyped(unsigned int codePoint) {
    if (codePoint < 32 || codePoint == 127 || codePoint == 0xA7) return;  // (StringUtil.isAllowedChatCharacter: no control characters, no section sign)
    std::u32string& line = lines_[static_cast<std::size_t>(line_)];
    std::u32string longer = line;
    longer.insert(caret_, 1, static_cast<char32_t>(codePoint));
    if (lineWidth(longer) > signMaxLineWidth(hanging_)) return;  // (the line would not fit the sign)
    line = std::move(longer);
    ++caret_;
}

}  // namespace falcon
