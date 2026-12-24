#include "falcon/game/home_menu_screen.hpp"

#include <algorithm>
#include <cmath>
#include <vector>

namespace falcon {
namespace {

constexpr int kTop = 34, kBottom = 40;  // the bars, inside the part of the screen the menus may use
constexpr std::uint32_t kBar = 0xFF22262Cu, kEdge = 0xFF35B8E8u, kGlow = 0xFF62D2F6u, kFace = 0xFFF4F6F8u, kFaceLow = 0xFFDCE2E8u, kInk = 0xFF4A5058u;

// A rectangle with round corners, from rows of fills.
void rounded(GuiGraphics& g, int x, int y, int w, int h, int radius, std::uint32_t argb) {
    g.fill(x, y + radius, x + w, y + h - radius, argb);
    for (int i = 0; i < radius; ++i) {
        const double d = radius - i - 0.5;
        const int in = radius - static_cast<int>(std::lround(std::sqrt(radius * radius - d * d)));
        g.fill(x + in, y + i, x + w - in, y + i + 1, argb);
        g.fill(x + in, y + h - 1 - i, x + w - in, y + h - i, argb);
    }
}

void centred(GuiGraphics& g, const std::string& text, float cx, float cy, float scale, std::uint32_t argb) {
    g.pushPose();
    g.pose().translate(cx, cy).scale(scale);
    g.text(text, static_cast<float>(-g.textWidth(text)) / 2.0f, -3.5f, argb, false);
    g.popPose();
}

void house(GuiGraphics& g, int x, int y, std::uint32_t argb) {  // the HOME button's sign, 11 x 10
    for (int i = 0; i < 5; ++i) g.fill(x + 5 - i, y + i, x + 6 + i, y + i + 1, argb);
    g.fill(x + 2, y + 5, x + 5, y + 10, argb), g.fill(x + 6, y + 5, x + 9, y + 10, argb);
    g.fill(x + 5, y + 5, x + 6, y + 7, argb);
}

class HomeButton final : public Widget {
public:
    enum class Look { Round, Bar };  // Bar: a word on the top or bottom bar, lit under the pointer
    HomeButton(std::string label, const Rect& r, Look look, float scale, std::function<void()> press)
        : Widget(r.x, r.y, r.width, r.height), label_(std::move(label)), look_(look), scale_(scale) {
        onPress = std::move(press);
    }

protected:
    void renderContents(GuiGraphics& g) override {
        const float cx = static_cast<float>(x) + static_cast<float>(width) / 2.0f, cy = static_cast<float>(y) + static_cast<float>(height) / 2.0f;
        if (look_ == Look::Bar) {
            if (isHovered()) rounded(g, x, y, width, height, 5, 0xFF3A6E88u);
            return centred(g, label_, cx, cy, scale_, kWhite);
        }
        const int radius = std::min(height / 2, 12), grow = isHovered() ? 3 : 1;
        rounded(g, x - grow, y - grow, width + 2 * grow, height + 2 * grow, radius + grow, isHovered() ? kGlow : 0xFF9AA4AEu);
        rounded(g, x, y, width, height, radius, kFaceLow);
        rounded(g, x, y, width, height - 3, std::min(radius, (height - 3) / 2), kFace);
        centred(g, label_, cx, cy, scale_, kInk);
    }

private:
    std::string label_;
    Look look_;
    float scale_;
};

}  // namespace

void HomeMenuScreen::show(Page page) {
    page_ = page;
    pageChanged_ = true;
    relayout();
}

void HomeMenuScreen::leave(bool menu, bool saved) {
    if (!saved && actions_.save && !actions_.save()) {
        toMenu_ = menu;
        return show(Page::NotSaved);
    }
    if (menu) return actions_.toSystemMenu();
    actions_.toTitle();  // (every screen over the title goes, this one too)
}

void HomeMenuScreen::init() {
    using Look = HomeButton::Look;
    const auto add = [this](const std::string& label, Rect r, Look look, float scale, std::function<void()> press) { addWidget<HomeButton>(label, r, look, scale, std::move(press)); };
    const int cx = width_ / 2, middle = kTop + (height_ - kTop - kBottom) / 2;
    const auto pair = [&](const std::string& left, std::function<void()> onLeft, const std::string& right, std::function<void()> onRight) {
        add(left, {cx - 104, middle + 22, 96, 26}, Look::Round, 1.0f, std::move(onLeft));
        add(right, {cx + 8, middle + 22, 96, 26}, Look::Round, 1.0f, std::move(onRight));
    };
    switch (page_) {
        case Page::Main: {
            const int w = std::min(126, (width_ - 36) / 2);
            add("Wii Menu", {cx - w - 8, middle - 28, w, 56}, Look::Round, 1.5f, [this] { show(Page::AskMenu); });
            add("Reset", {cx + 8, middle - 28, w, 56}, Look::Round, 1.5f, [this] { show(Page::AskReset); });
            add("Wii Remote Settings", {4, height_ - kBottom + 8, 128, 24}, Look::Bar, 1.0f, [this] { show(Page::Remote); });
            break;
        }
        case Page::AskMenu: pair("Yes", [this] { leave(true, false); }, "No", [this] { show(Page::Main); }); break;
        case Page::AskReset: pair("Yes", [this] { leave(false, false); }, "No", [this] { show(Page::Main); }); break;
        case Page::NotSaved: pair("Quit Anyway", [this] { leave(toMenu_, true); }, "Go Back", [this] { show(Page::Main); }); break;
        case Page::Remote: {
            const auto volume = [this](double by) { controls_.speaker = std::clamp(std::round((controls_.speaker + by) * 10.0) / 10.0, 0.0, 1.0); };
            add("-", {cx - 30, middle - 36, 24, 24}, Look::Round, 1.5f, [volume] { volume(-0.1); });
            add("+", {cx + 92, middle - 36, 24, 24}, Look::Round, 1.5f, [volume] { volume(0.1); });
            add(controls_.rumble ? "On" : "Off", {cx - 30, middle + 4, 146, 24}, Look::Round, 1.0f, [this] {
                controls_.rumble = !controls_.rumble;
                if (controls_.rumble && remoteRumble != nullptr) remoteRumble(200);
                relayout();
            });
            add("Back", {4, height_ - kBottom + 8, 60, 24}, Look::Bar, 1.0f, [this] { show(Page::Main); });
            break;
        }
    }
    add("   Close", {width_ - 72, 5, 68, 24}, Look::Bar, 1.0f, [this] { close(); });
}

bool HomeMenuScreen::focusFirst() {
    const bool asks = page_ == Page::AskMenu || page_ == Page::AskReset || page_ == Page::NotSaved;
    pointAtTarget(asks ? 1 : 0);  // (a question starts on the answer that changes nothing)
    return true;
}

bool HomeMenuScreen::mouseClicked(double x, double y, int button) {
    const std::shared_ptr<bool> alive = alive_;
    const bool clicked = Screen::mouseClicked(x, y, button);
    if (*alive && std::exchange(pageChanged_, false)) focusFirst();
    return clicked;
}

void HomeMenuScreen::onClose() {
    if (page_ == Page::Main) return close();
    show(Page::Main);
    pageChanged_ = false;
    focusFirst();
}

void HomeMenuScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    below_.render(g, -1000, -1000, {time.millis, 0.0f});  // (stopped, with nothing under the pointer)
    g.renderer().flush();
    open_ = std::min(1.0f, open_ + time.deltaTicks / 5.0f);  // (a quarter of a second)
    const float eased = 1.0f - (1.0f - open_) * (1.0f - open_);
    g.fillScreen(argbWithAlpha(0x000000u, 0.6f * eased));
    const int ix = g.insetX(), iy = g.insetY(), cx = width_ / 2, middle = kTop + (height_ - kTop - kBottom) / 2;

    const int up = static_cast<int>((1.0f - eased) * static_cast<float>(kTop + iy)), down = static_cast<int>((1.0f - eased) * static_cast<float>(kBottom + iy));
    g.fill(-ix, -iy, width_ + ix, kTop - up, kBar), g.fill(-ix, kTop - up, width_ + ix, kTop - up + 2, kEdge);
    g.fill(-ix, height_ - kBottom + down, width_ + ix, height_ + iy, kBar), g.fill(-ix, height_ - kBottom + down - 2, width_ + ix, height_ - kBottom + down, kEdge);
    if (open_ < 1.0f) return;

    centred(g, "HOME Menu", 58.0f, 17.0f, 1.5f, kWhite);
    for (int i = 0; i < 4; ++i) {  // the Remotes' batteries: P1 to P4, four bars each
        const int x = width_ - 124 + i * 31, y = height_ - kBottom + 8, bars = remoteBattery[static_cast<std::size_t>(i)];
        const std::uint32_t c = bars < 0 ? 0xFF565C64u : kWhite;
        centred(g, "P" + std::to_string(i + 1), static_cast<float>(x) + 12.0f, static_cast<float>(y) + 4.0f, 1.0f, c);
        g.fill(x, y + 12, x + 23, y + 22, c), g.fill(x + 23, y + 15, x + 25, y + 19, c), g.fill(x + 1, y + 13, x + 22, y + 21, kBar);
        for (int b = 0; b < bars; ++b) g.fill(x + 2 + b * 5, y + 14, x + 6 + b * 5, y + 20, bars == 1 ? 0xFFE05050u : kGlow);
    }
    const auto say = [&](const std::vector<std::string>& lines) {
        const int h = 24 + 12 * static_cast<int>(lines.size());
        int y = middle + 8 - h;
        rounded(g, cx - 132, y - 4, 264, 52 + h + 6, 10, 0xE0181B20u);
        y += 12;
        for (const std::string& line : lines) centred(g, line, static_cast<float>(cx), static_cast<float>(y), 1.0f, kWhite), y += 12;
    };
    const char* const left = actions_.onServer ? "You will leave the server." : actions_.inWorld ? "Your world will be saved first." : nullptr;
    const auto ask = [&](const std::string& question) { say(left != nullptr ? std::vector<std::string>{question, left} : std::vector<std::string>{question}); };
    switch (page_) {
        case Page::Main: break;
        case Page::AskMenu: ask("Return to the Wii Menu?"); break;
        case Page::AskReset: ask(actions_.inWorld ? "Go back to the title screen?" : "Reset the game?"); break;
        case Page::NotSaved: say({"The world could not be saved.", "What you did since the last save will be lost."}); break;
        case Page::Remote: {
            rounded(g, cx - 132, middle - 48, 264, 88, 10, 0xE0181B20u);
            g.text("Volume", static_cast<float>(cx - 118), static_cast<float>(middle - 28), kWhite, false);
            g.text("Rumble", static_cast<float>(cx - 118), static_cast<float>(middle + 12), kWhite, false);
            const int level = static_cast<int>(std::lround(controls_.speaker * 10.0));
            for (int i = 0; i < 10; ++i) g.fill(cx + i * 9, middle - 30, cx + 6 + i * 9, middle - 18, i < level ? kGlow : 0xFF565C64u);
            break;
        }
    }
    Screen::render(g, mouseX, mouseY, time);
    house(g, width_ - 64, 12, kWhite);
}

}  // namespace falcon
