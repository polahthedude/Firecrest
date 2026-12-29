#include "falcon/ui/widgets.hpp"

#include "falcon/ui/menu_colors.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/util/console.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>

namespace falcon {
namespace {

constexpr std::uint32_t kActiveText = 0x00FFFFFFu;
constexpr std::uint32_t kInactiveText = 0x00A0A0A0u;  // -6250336 in the game's signed ARGB
constexpr int kSliderHandleWidth = 8;

// Button/slider label: centred horizontally between 2px margins, and vertically at
// (top + bottom - lineHeight) / 2 + 1; twice the size in a row for a finger. A long one: GuiGraphics::textIn.
void drawCentredLabel(GuiGraphics& graphics, const std::string& message, int x, int y, int width,
                      int height, bool active, float alpha, bool pointed, std::uint32_t rgb = 0, bool shadow = true) {
    const std::uint32_t argb = argbWithAlpha(rgb != 0 ? rgb : active ? kActiveText : kInactiveText, alpha);
    if (secondScreen.roomy() && height >= 24) return labelIn(graphics, message, x + 4, y + height / 2, width - 8, argb, pointed, shadow, true);
    const int textY = (y + (y + height) - Font::kLineHeight) / 2 + 1;
    graphics.textIn(message, static_cast<float>(x + 3), static_cast<float>(textY), width - 6, argb, pointed, shadow, true);
}

// ---- the console look (consoleStyle), after Legacy Console Edition's menus ----
// The game's own stone button, turned lavender with a yellow label under the pointer; tick boxes, slider bars and fields from fills,
// in menuColors: a resource pack's own where one redraws the menus.
constexpr std::uint32_t kFocusText = 0xFFFF40u, kPanelText = 0x404040u, kLavender = 0x8F9CF0u, kBar = 0x262626u, kFocusBar = 0x2E3B5Cu;

void focusTint(GuiGraphics& g, int x, int y, int w, int h, float alpha) {  // (inside the button's black outline)
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, argbWithAlpha(kLavender, alpha * 0.65f));
}

// A dark bar (sliders, text fields): a black outline, yellow under the pointer.
void consoleBar(GuiGraphics& g, int x, int y, int w, int h, bool focus, float alpha) {
    g.fill(x, y, x + w, y + h, argbWithAlpha(focus ? kFocusText : 0u, alpha));
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, argbWithAlpha(focus ? kFocusBar : kBar, alpha));
}

// A 13-unit tick box in the middle of `height`: sunken grey (lavender under the pointer), a yellow tick with a dark edge when ticked, and its label.
void consoleTick(GuiGraphics& g, int x, int y, int height, bool checked, bool focus, const std::string& label, std::uint32_t labelRgb, float alpha, int room) {
    const auto c = [alpha](std::uint32_t rgb) { return argbWithAlpha(rgb, alpha); };
    if (secondScreen.roomy() && height >= 24) {  // (the box at twice its size, and its words where they fit so)
        g.pushPose();
        g.pose().translate(static_cast<float>(x), static_cast<float>(y + (height - 26) / 2)).scale(2.0f);
        consoleTick(g, 0, 0, 13, checked, focus, std::string(), labelRgb, alpha, 0);
        g.popPose();
        labelIn(g, label, x + 34, y + height / 2, room - 36, c(focus ? kFocusText : labelRgb), focus, focus);
        return;
    }
    y += (height - 13) / 2;
    const bool ringed = focus && menuColors.pack;  // (a pack's box keeps its colour and gets the white edge its buttons have)
    g.fill(x, y, x + 13, y + 13, c(ringed ? 0xFFFFFFu : menuColors.slotDark));
    g.fill(x + 1, y + 1, x + 13, y + 13, c(ringed ? 0xFFFFFFu : menuColors.slotLight));
    g.fill(x + 1, y + 1, x + 12, y + 12, c(focus && !ringed ? kLavender : menuColors.tickBox));
    if (checked) {
        for (int pass = 0; pass < 2; ++pass) {  // the edge, then the yellow inside it
            const int grow = pass == 0 ? 1 : 0;
            const std::uint32_t col = c(pass == 0 ? menuColors.tickEdge : menuColors.tick);
            for (int i = 0; i < 3; ++i) g.fill(x + 2 + i - grow, y + 5 + i - grow, x + 4 + i + grow, y + 7 + i + grow, col);
            for (int i = 0; i < 7; ++i) g.fill(x + 5 + i - grow, y + 7 - i - grow, x + 7 + i + grow, y + 9 - i + grow, col);
        }
    }
    g.textIn(label, static_cast<float>(x + 17), static_cast<float>(y + 3), room > 0 ? room - 17 : 10000, c(focus ? kFocusText : labelRgb), focus, focus);
}

}  // namespace

void bigText(GuiGraphics& g, const std::string& text, int x, int middle, std::uint32_t argb, bool shadow) {
    g.pushPose();
    g.pose().translate(static_cast<float>(x), static_cast<float>(middle - 8)).scale(2.0f);
    g.text(text, 0.0f, 0.5f, argb, shadow);
    g.popPose();
}

void labelIn(GuiGraphics& g, const std::string& text, int x, int middle, int room, std::uint32_t argb, bool pointed, bool shadow, bool centred) {
    if (!secondScreen.roomy()) return g.textIn(text, static_cast<float>(x), static_cast<float>(middle - 4), room, argb, pointed, shadow, centred);
    g.pushPose();
    g.pose().translate(static_cast<float>(x), static_cast<float>(middle - 8)).scale(2.0f);
    g.textIn(text, 0.0f, 0.5f, room / 2, argb, pointed, shadow, centred);
    g.popPose();
}

void consoleTitle(GuiGraphics& g, const std::string& text, int width) {
    const bool big = 2 * g.textWidth(text) <= width - 48;
    const int w = (big ? 2 : 1) * g.textWidth(text) + 28, x = (width - w) / 2;
    consoleTab(g, {x, 3, w, kConsoleTitle - 3}, {6, kConsoleTitle, width - 12, 200}, true);
    if (big) bigText(g, text, x + 14, kConsoleTitle / 2 + 3, 0xFF404040u, false);
    else g.text(text, static_cast<float>(x + 14), static_cast<float>(kConsoleTitle / 2 - 1), 0xFF404040u, false);
}

void consoleGround(GuiGraphics& g, int width, int height) {
    const MenuColors& m = menuColors;
    g.fill(0, 0, width, height, m.panel);
    g.fill(0, 0, 1, height, m.light);
    g.fill(width - 1, 0, width, height, m.dark);
    g.fill(0, 17, width, 18, m.dark);  // (the hotbar's strip ends here)
    g.fill(0, 18, width, 19, m.light);
}

void consoleCell(GuiGraphics& g, const Rect& r, int kind) {
    const MenuColors& m = menuColors;
    const std::uint32_t kFill[] = {m.cell, m.panel, 0xFF58A03Cu}, kLight[] = {m.cellLight, m.light, 0xFF94D070u}, kDark[] = {m.cellDark, m.dark, 0xFF30641Eu};
    const int x1 = r.x + r.width, y1 = r.y + r.height;
    g.fill(r.x, r.y, x1, y1, 0xFF000000u);
    g.fill(r.x + 1, r.y + 1, x1 - 1, y1 - 1, kDark[kind]);
    g.fill(r.x + 1, r.y + 1, x1 - 2, y1 - 2, kLight[kind]);
    g.fill(r.x + 2, r.y + 2, x1 - 2, y1 - 2, kFill[kind]);
}

void consoleWideBar(GuiGraphics& g, int x, int y, int w, int h, int thumbY, int thumbHeight) {
    g.fill(x, y, x + w, y + h, 0xFF000000u);
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, menuColors.pack ? menuColors.slot : 0xFF505050u);
    g.fill(x, thumbY, x + w, thumbY + thumbHeight, 0xFF000000u);
    g.fill(x + 1, thumbY + 1, x + w - 1, thumbY + thumbHeight - 1, menuColors.pack ? menuColors.dark : 0xFF6E6E6Eu);
    g.fill(x + 1, thumbY + 1, x + w - 3, thumbY + thumbHeight - 3, menuColors.light);
    g.fill(x + 3, thumbY + 3, x + w - 3, thumbY + thumbHeight - 3, menuColors.panel);
}

void consoleSlot(GuiGraphics& g, int x, int y, int size) {
    g.fill(x, y, x + size, y + size, menuColors.slotDark);
    g.fill(x + 1, y + 1, x + size, y + size, menuColors.slotLight);
    g.fill(x + 1, y + 1, x + size - 1, y + size - 1, menuColors.slot);
}

void consolePanel(GuiGraphics& g, int x, int y, int w, int h) {
    const std::uint32_t kLight = menuColors.light, kFill = menuColors.panel, kDark = menuColors.dark;
    for (int i = 0; i < 4; ++i) g.fill(x + 3 - i, y + i, x + w - 3 + i, y + h - i, menuColors.edge);  // (the outline, its corners stepped)
    for (int i = 0; i < 3; ++i) g.fill(x + 3 - i, y + 1 + i, x + w - 3 + i, y + h - 1 - i, kLight);
    g.fill(x + w - 3, y + 3, x + w - 1, y + h - 3, kDark);
    g.fill(x + 3, y + h - 3, x + w - 3, y + h - 1, kDark);
    g.fill(x + w - 3, y + h - 3, x + w - 2, y + h - 2, kDark);
    g.fill(x + w - 3, y + 2, x + w - 2, y + 3, kFill);  // (where light and dark meet)
    g.fill(x + 2, y + h - 3, x + 3, y + h - 2, kFill);
    g.fill(x + 3, y + 3, x + w - 3, y + h - 3, kFill);
    g.fill(x + 3, y + 3, x + 4, y + 4, kLight);
    g.fill(x + w - 4, y + h - 4, x + w - 3, y + h - 3, kDark);
}

Rect consoleTabRect(const Rect& panel, int count, int index, int depth) {
    const int left = panel.width * index / count, right = panel.width * (index + 1) / count;
    return {panel.x + left, panel.y - depth, right - left - (index + 1 < count ? 1 : 0), depth};
}

void consoleTab(GuiGraphics& g, const Rect& t, const Rect& p, bool open, TabSide side) {
    // Drawn as if it stood on top: u runs along the panel's edge, v from the tab's outer edge into the panel, whose outline is at v = depth.
    const bool left = side == TabSide::Left, bottom = side == TabSide::Bottom;
    const int len = left ? t.height : t.width;
    const int depth = left ? p.x - t.x : bottom ? t.y + t.height - p.y - p.height : p.y - t.y;
    const auto put = [&](int u0, int v0, int u1, int v1, std::uint32_t c) {
        if (left) g.fill(t.x + v0, t.y + u0, t.x + v1, t.y + u1, c);
        else if (bottom) g.fill(t.x + u0, t.y + t.height - v1, t.x + u1, t.y + t.height - v0, c);
        else g.fill(t.x + u0, t.y + v0, t.x + u1, t.y + v1, c);
    };
    const MenuColors& m = menuColors;
    const std::uint32_t kBlack = m.edge;
    const std::uint32_t light = open ? m.light : m.shutLight, fill = open ? m.panel : m.shut, dark = open ? m.dark : m.shutDark;
    const std::uint32_t outer = bottom ? dark : light;  // (the light comes from the top left; the low side is always lit, the high one never)
    const bool atLow = left ? t.y <= p.y : t.x <= p.x, atHigh = left ? t.y + t.height >= p.y + p.height : t.x + t.width >= p.x + p.width;
    const int v = open ? 0 : 3;
    for (int i = 0; i < 3; ++i) put(3 - i, v + i, len - 3 + i, v + i + 1, kBlack);
    put(0, v + 3, len, depth, kBlack);
    put(3, v + 1, len - 3, v + 3, outer);
    put(2, v + 2, 3, v + 3, outer == light ? light : fill);
    put(len - 3, v + 2, len - 2, v + 3, outer == dark ? dark : fill);
    put(1, v + 3, 3, depth, light);
    put(len - 3, v + 3, len - 1, depth, dark);
    put(3, v + 3, len - 3, depth, fill);
    if (outer == light) put(3, v + 3, 4, v + 4, light);
    else put(len - 4, v + 3, len - 3, v + 4, dark);
    if (!open) {  // (the panel's outline runs on under it; at an end, the tab shows behind the panel's stepped corner)
        for (int i = 0; i < 2; ++i) {
            if (atLow) put(1, depth + i, 3 - i, depth + i + 1, light);
            if (atHigh) put(len - 3 + i, depth + i, len - 1, depth + i + 1, dark);
        }
        if (atLow) put(0, depth, 1, depth + 3, kBlack);
        if (atHigh) put(len - 1, depth, len, depth + 3, kBlack);
        return;
    }
    put(3, depth, len - 3, depth + 4, fill);
    // Each side of the tab: straight on at the panel's end, else into the panel's own edge, with a step where a light edge meets a dark one.
    if (atLow) put(0, depth, 1, depth + 4, kBlack), put(1, depth, 3, depth + 4, light);
    else if (outer == light) put(1, depth, 3, depth + 1, light);
    else put(1, depth, 3, depth + 2, light), put(2, depth + 2, 3, depth + 3, light);
    if (atHigh) put(len - 1, depth, len, depth + 4, kBlack), put(len - 3, depth, len - 1, depth + 4, dark);
    else if (outer == dark) put(len - 3, depth, len - 1, depth + 1, dark);
    else put(len - 3, depth, len - 1, depth + 2, dark), put(len - 3, depth + 2, len - 2, depth + 3, dark);
}

// (Both in half pixels of the GUI, as the pointer: LCE's edges are finer than ours.)
void consoleThumb(GuiGraphics& g, int x, int y, int size, bool scrolls) {
    const MenuColors& m = menuColors;
    const std::uint32_t edge = m.pack ? m.edge : scrolls ? 0xFF000000u : 0xFF6E6E6Eu, light = scrolls ? m.light : m.pack ? m.shutLight : 0xFFDEDEDEu, face = scrolls ? m.panel : m.pack ? m.shut : 0xFFBEBEBEu, dark = scrolls ? m.dark : m.pack ? m.shutDark : 0xFF8E8E8Eu;
    const int n = 2 * size;
    g.pushPose();
    g.pose().translate(static_cast<float>(x), static_cast<float>(y)).scale(0.5f);
    for (int i = 0; i < 3; ++i) g.fill(2 - i, 1 + i, n - 2 + i, n - 1 - i, edge);  // the corners step in: 3, 2, 1
    g.fill(3, 0, n - 3, n, edge), g.fill(0, 3, n, n - 3, edge);
    g.fill(3, 1, n - 3, n - 1, dark), g.fill(1, 3, n - 1, n - 3, dark), g.fill(2, 2, n - 2, n - 2, dark);
    g.fill(3, 1, n - 4, 4, light), g.fill(1, 3, 4, n - 4, light), g.fill(2, 2, n - 4, 4, light), g.fill(4, 4, 5, 5, light);
    g.fill(4, 4, n - 4, n - 4, face), g.fill(4, 4, 5, 5, light), g.fill(n - 5, n - 5, n - 4, n - 4, dark);
    g.popPose();
}

void consoleArrow(GuiGraphics& g, int x, int y, ArrowWay way) {  // its dark base, then white down both sides
    const bool forward = way == ArrowWay::Down || way == ArrowWay::Right, across = way == ArrowWay::Left || way == ArrowWay::Right;
    g.pushPose();
    g.pose().translate(static_cast<float>(way == ArrowWay::Left ? x + 5 : x), static_cast<float>(way == ArrowWay::Up ? y + 5 : y)).scale(0.5f);
    const auto row = [&](int i, int from, int to, std::uint32_t c) {
        const int a = forward ? i : -i - 1, b = forward ? i + 1 : -i;
        if (across) g.fill(a, from, b, to, c);
        else g.fill(from, a, to, b, c);
    };
    row(0, 0, 18, 0xFF404040u);
    for (int i = 1; i < 9; ++i) row(i, i, 18 - i, 0xFFFFFFFFu), row(i, i + 1, std::max(i + 1, 17 - i), 0xFFFFD000u);
    g.popPose();
}

void consoleScrollbar(GuiGraphics& g, int x, int y, int h, double at, bool scrolls) {
    const int top = y + kConsoleScrollArrow, bottom = y + h - kConsoleScrollArrow;
    const std::uint32_t light = scrolls || menuColors.pack ? menuColors.slotLight : 0xFFE1E1E1u;
    g.fill(x, top, x + 9, bottom, scrolls || menuColors.pack ? menuColors.slotDark : 0xFF808080u);
    g.fill(x + 1, top + 1, x + 9, bottom, light);
    g.fill(x + 1, top + 1, x + 8, bottom - 1, menuColors.pack ? menuColors.slot : scrolls ? 0xFFA6A6A6u : 0xFFB5B5B5u);
    consoleThumb(g, x - 1, top + static_cast<int>(at * (bottom - top - kConsoleScrollThumb)), kConsoleScrollThumb, scrolls);
    if (!scrolls) return;
    if (at > 0.0) consoleArrow(g, x, top - 7, ArrowWay::Up);
    if (at < 1.0) consoleArrow(g, x, bottom + 2, ArrowWay::Down);
}

void consoleCursor(GuiGraphics& g, float x, float y) {
    g.renderer().flush();
    g.pushPose();
    g.pose().translate(x, y).scale(0.5f);
    // Around the open middle (-1..1): the rim of it, the ring, the four arms; first the black edge of everything, then the white.
    const auto around = [&g](int in, int out, std::uint32_t c) {  // a square ring from `in` to `out`
        g.fill(-out, -out, out + 1, -in, c), g.fill(-out, in + 1, out + 1, out + 1, c);
        g.fill(-out, -in, -in, in + 1, c), g.fill(in + 1, -in, out + 1, in + 1, c);
    };
    const auto arms = [&g](int half, int from, int to, std::uint32_t c) {
        g.fill(-half, -to, half + 1, -from + 1, c), g.fill(-half, from, half + 1, to + 1, c);
        g.fill(-to, -half, -from + 1, half + 1, c), g.fill(from, -half, to + 1, half + 1, c);
    };
    constexpr std::uint32_t kBlack = 0xFF000000u, kWhite = 0xFFFFFFFFu;
    around(1, 5, kBlack);
    arms(3, 6, 6, kBlack);
    arms(2, 6, 13, kBlack);
    around(2, 4, kWhite);
    arms(3, 5, 5, kWhite);
    arms(1, 5, 12, kWhite);
    g.popPose();
}

void consoleWell(GuiGraphics& g, int x, int y, int w, int h) {
    g.fill(x, y, x + w, y + h, menuColors.slotDark);
    g.fill(x + 1, y + 1, x + w, y + h, menuColors.slotLight);
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, menuColors.slot);
}

void consoleTip(GuiGraphics& g, int x, int y, int w, int h) {
    g.renderer().flush();
    constexpr std::uint32_t kEdge = 0xFFE8E8E8u;
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, 0xDC2E3D49u);  // (what is under it shows through a little)
    g.fill(x + 1, y, x + w - 1, y + 1, kEdge), g.fill(x + 1, y + h - 1, x + w - 1, y + h, kEdge);  // (round corners)
    g.fill(x, y + 1, x + 1, y + h - 1, kEdge), g.fill(x + w - 1, y + 1, x + w, y + h - 1, kEdge);
}

void consoleField(GuiGraphics& g, int x, int y, int w, int h, bool chosen) {
    if (menuColors.field) return g.blitSprite(chosen ? "widget/text_field_highlighted" : "widget/text_field", x, y, w, h);
    if (chosen) g.fill(x - 1, y - 1, x + w + 1, y + h + 1, 0xFFFFFF00u);
    g.fill(x, y, x + w, y + h, 0xFF323232u);
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, 0xFF646464u);
}

void outlinedText(GuiGraphics& g, const std::string& text, float x, float y, float scale) {
    g.pushPose();
    g.pose().translate(x, y).scale(scale);
    const float left = static_cast<float>(-g.textWidth(text) / 2);
    for (int i = 0; i < 9; ++i)
        if (i != 4) g.text(text, left + static_cast<float>(i % 3 - 1) * 0.5f, static_cast<float>(i / 3 - 1) * 0.5f, 0xFF000000u, false);
    g.text(text, left, 0.0f, 0xFFFFFFFFu, false);
    g.popPose();
}

int consolePromptLeft(const GuiGraphics& g, int width) { return g.insetX() > 0 ? 0 : width * 5 / 100; }

static PadShape fullShape(std::string_view name, bool classic) {
    if (handheld) {  // (drawHandheldButton's, in whole pixels there)
        if (name == "START") return {74, 22};
        if (name == "SELECT") return {86, 22};
        if (name == "ZL" || name == "ZR") return {38, 24};
        if (name == "L" || name == "R") return {32, 24};
        return {26, 26, 0, false, name.size() > 1};
    }
    if (name == "Up" || name.size() > 2) return {26, 26, 0, false, true};  // the D-pad: Up, Down, Left, Right, Sides
    if (name == "ZL" || name == "ZR") return {40, 24, 10};
    if (name == "L" || name == "R") return {32, 20, 10};
    if (name == "C") return {30, 22, 0, true};
    if (name == "Z") return {26, 26, 3};
    if (name == "B" && !classic) return {22, 28, 3};
    return {26, 26, 13};
}

// (small: five sixths of it, in whole even numbers, so a letter still has a middle to stand in)
PadShape padShape(std::string_view name, bool classic, bool small) {
    PadShape s = fullShape(name, classic);
    if (!small) return s;
    const auto even = [](int v) { return (v * 5 + 6) / 12 * 2; };
    s.width = even(s.width), s.height = even(s.height);
    s.corner = std::min((s.corner * 5 + 3) / 6, std::min(s.width, s.height) / 2);
    return s;
}

namespace {

constexpr std::uint32_t kPadInk = 0xFF30343Cu;

// How far a point is inside a button's outline (negative: outside), all in half GUI units.
float insidePad(std::string_view name, bool classic, const PadShape& s, float x, float y) {
    const float w = static_cast<float>(s.width), h = static_cast<float>(s.height);
    const auto box = [](float px, float py, float x0, float y0, float x1, float y1, float radius) {
        const float dx = std::abs(px - (x0 + x1) * 0.5f) - (x1 - x0) * 0.5f + radius, dy = std::abs(py - (y0 + y1) * 0.5f) - (y1 - y0) * 0.5f + radius;
        return radius - std::hypot(std::max(dx, 0.0f), std::max(dy, 0.0f)) - std::min(std::max(dx, dy), 0.0f);
    };
    if (s.cross) {
        const float arm = std::round(w * 0.31f);
        return std::max(box(x, y, arm, 0.0f, w - arm, h, 2.5f), box(x, y, 0.0f, arm, w, h - arm, 2.5f));
    }
    if (s.oval) {  // (close enough to the distance for a line one or two wide)
        const float nx = (x - w * 0.5f) / (w * 0.5f), ny = (y - h * 0.5f) / (h * 0.5f), k = std::hypot(nx, ny), slope = std::hypot(nx / (w * 0.5f), ny / (h * 0.5f));
        return slope < 1.0e-4f ? h * 0.5f : k * (1.0f - k) / slope;
    }
    float radius = static_cast<float>(s.corner);
    const bool above = y < h * 0.5f, left = x < w * 0.5f;
    if (name == "B" && !classic) radius = above ? w * 0.5f : w * 0.25f;       // the trigger under the Remote: round at the top
    else if (name == "Z" && !classic) radius = above ? w * 0.16f : w * 0.34f;  // the Nunchuk's lower one: round at the bottom
    else if (name == "L" || name == "R") radius = above && left == (name == "L") ? h * 0.6f : h * 0.2f;  // the shoulders: round where the controller ends
    else if (name == "ZL" || name == "ZR") radius = left == (name == "ZL") ? h * (above ? 0.5f : 0.34f) : h * 0.16f;  // the triggers: round all down that side
    return box(x, y, 0.0f, 0.0f, w, h, radius);
}

}  // namespace

// The Wii's buttons as pictures, a dot for every half GUI unit: white with a dark rim, three tones from the light at the top to the foot, no soft edges;
// the pressed arm of a D-pad is the blue of the console's own light. The letter is drawn over it.
Image padImage(std::string_view name, bool classic, bool small) {
    const PadShape s = padShape(name, classic, small);
    Image out;
    out.width = s.width, out.height = s.height;
    out.rgba.resize(static_cast<std::size_t>(out.width) * static_cast<std::size_t>(out.height) * 4);
    const float w = static_cast<float>(s.width), h = static_cast<float>(s.height), rim = 1.6f;
    const float arm = std::round(w * 0.31f), core = w * 0.5f - arm - rim;
    const auto colour = [&](float x, float y, float in) -> std::uint32_t {
        constexpr std::uint32_t kRim = 0x1E2128u;
        if (in < rim) return kRim;
        const float dx = x - w * 0.5f, dy = y - h * 0.5f, ax = std::abs(dx), ay = std::abs(dy), sign = small ? 4.0f : 5.0f;
        if ((name == "+" || name == "-") && ((ay < 1.0f && ax < sign) || (name == "+" && ax < 1.0f && ay < sign))) return kPadInk & 0xFFFFFFu;
        const bool edge = in < rim + 1.0f;
        const int tone = edge && dy < 0.0f ? 0 : edge && dy > h * 0.2f ? 3 : dy < h * 0.08f ? 1 : 2;  // the shine, the face, its lower half, the foot's edge
        if (s.cross) {
            const float along = std::max(ax, ay);
            const bool lit = along > core && ((name == "Up" && -dy >= along) || (name == "Down" && dy >= along) || ((name == "Left" || name == "Sides") && -dx >= along) || ((name == "Right" || name == "Sides") && dx >= along));
            constexpr std::uint32_t kLit[] = {0x9BE2FFu, 0x35B6F2u, 0x1C9CE0u, 0x0C74BAu};
            if (lit) return kLit[tone];
            if (along < core * 0.55f) return 0xB4BBC8u;  // (the dip in its middle)
        }
        constexpr std::uint32_t kFace[] = {0xFFFFFFu, 0xF0F2F6u, 0xD3D8E1u, 0xA3ABBAu};
        return kFace[tone];
    };
    for (int py = 0; py < out.height; ++py) {
        for (int px = 0; px < out.width; ++px) {
            const float x = static_cast<float>(px) + 0.5f, y = static_cast<float>(py) + 0.5f;
            const float in = insidePad(name, classic, s, x, y);
            if (in <= 0.0f) continue;
            const std::uint32_t rgb = colour(x, y, in);
            unsigned char* to = &out.rgba[(static_cast<std::size_t>(py) * static_cast<std::size_t>(out.width) + static_cast<std::size_t>(px)) * 4];
            to[0] = static_cast<unsigned char>(rgb >> 16), to[1] = static_cast<unsigned char>(rgb >> 8), to[2] = static_cast<unsigned char>(rgb), to[3] = 255;
        }
    }
    return out;
}

namespace {

// A New 3DS's buttons as they look on it, in whole units: its GUI scale is 1, and there is no half pixel. A, B, X and Y have the colours of its
// buttons, L and R the round outer corner of the shoulders, ZL and ZR too but lower; START and SELECT are pills with their names.
int drawHandheldButton(GuiGraphics& g, std::string_view name, int x, int y) {
    constexpr std::uint32_t kEdge = 0xFF181818u, kDark = 0xFF46464Eu, kShine = 0xFF6C6C76u, kWhiteInk = 0xFFFFFFFFu;
    const PadShape s = padShape(name, true, false);
    const int w = s.width / 2, h = s.height / 2, top = y - h / 2;
    // rows of a box with rounded corners: `left` and `right` at its top, `foot` at its bottom, `in` from its outline
    const auto box = [&](double left, double right, double foot, int in, int from, int to, std::uint32_t argb) {
        for (int i = std::max(from, in); i < std::min(to, h - in); ++i) {
            const auto inset = [&](double r) {
                r = std::max(0.0, r - in);
                const double down = r - (i - in) - 0.5, up = std::max(0.0, foot - in) - (h - in - 1 - i) - 0.5, f = std::max(0.0, foot - in);
                const double a = down > 0.0 ? r - std::sqrt(std::max(0.0, r * r - down * down)) : 0.0, b = up > 0.0 ? f - std::sqrt(std::max(0.0, f * f - up * up)) : 0.0;
                return in + static_cast<int>(std::lround(std::max(a, b)));
            };
            g.fill(x + inset(left), top + i, x + w - inset(right), top + i + 1, argb);
        }
    };
    if (s.cross) {
        const auto cross = [&](int in, std::uint32_t argb) {
            g.fill(x + 4 + in, top + in, x + 9 - in, top + h - in, argb), g.fill(x + in, top + 4 + in, x + w - in, top + 9 - in, argb);
        };
        cross(0, kEdge), cross(1, kDark);
        if (name == "Up") g.fill(x + 5, top + 1, x + 8, top + 5, kWhiteInk);
        if (name == "Down") g.fill(x + 5, top + h - 5, x + 8, top + h - 1, kWhiteInk);
        if (name == "Left" || name == "Sides") g.fill(x + 1, top + 5, x + 5, top + 8, kWhiteInk);
        if (name == "Right" || name == "Sides") g.fill(x + w - 5, top + 5, x + w - 1, top + 8, kWhiteInk);
        return w;
    }
    double left = 6.5, right = 6.5, foot = 6.5;
    std::uint32_t face = kDark, shine = kShine;
    if (name == "L" || name == "ZL") left = 7.0, right = 2.0, foot = 2.0;
    else if (name == "R" || name == "ZR") left = 2.0, right = 7.0, foot = 2.0;
    else if (name.size() > 1) left = right = foot = 5.5;
    else if (name == "A") face = 0xFFD8303Au, shine = 0xFFF06A70u;
    else if (name == "B") face = 0xFFD08A00u, shine = 0xFFF2B93Cu;
    else if (name == "X") face = 0xFF2F62D0u, shine = 0xFF6C97F0u;
    else if (name == "Y") face = 0xFF23904Au, shine = 0xFF5CC07Eu;
    box(left, right, foot, 0, 0, h, kEdge), box(left, right, foot, 1, 0, h, face), box(left, right, foot, 1, 0, 2, shine);
    const std::string word(name);
    g.text(word, static_cast<float>(x + (w - (g.textWidth(word) - 1)) / 2), static_cast<float>(y - 3), kWhiteInk, false);
    return w;
}

int drawOneButton(GuiGraphics& g, std::string_view name, int x, int y, bool classic, bool small) {
    if (handheld) return drawHandheldButton(g, name, x, y);
    const PadShape s = padShape(name, classic, small);
    const bool whole = g.renderer().guiScale() == 1;  // (no half units there: a letter between two pixels cannot be read)
    const auto at = [whole](float v) { return whole ? std::floor(v + 0.5f) : v; };
    const int scale = std::max(1, g.renderer().guiScale());
    const float left = static_cast<float>(x), top = std::round((static_cast<float>(y) + 0.5f - static_cast<float>(s.height) * 0.25f) * static_cast<float>(scale)) / static_cast<float>(scale);
    // (kept for good, and never freed: the graphics are gone before the program's statics are)
    static auto& pictures = *new std::map<std::string, Texture2D, std::less<>>;
    const std::string key = std::string(name) + (classic ? "c" : "r") + (small ? "s" : "n");
    auto it = pictures.find(key);
    if (it == pictures.end()) it = pictures.emplace(key, Texture2D(padImage(name, classic, small), FilterMode::Nearest)).first;
    const Texture2D& picture = it->second;
    g.renderer().quad(picture, left, top, left + static_cast<float>(picture.width()) * 0.5f, top + static_cast<float>(picture.height()) * 0.5f,
                      0.0f, 0.0f, 1.0f, 1.0f, 0xFFFFFFFFu);
    if (!s.cross && name != "+" && name != "-") {
        {  // (a letter is 7 high, and its width has a free column at the right)
            std::string letter(name);
            float up = 0.0f;
            if (classic && letter.size() == 1 && std::string_view("ABXY").find(letter[0]) != std::string_view::npos) {  // (the Classic Controller's are small letters)
                letter[0] = static_cast<char>(letter[0] - 'A' + 'a');
                if (letter[0] != 'b') up = 1.0f;  // (no higher than an x: its middle is lower)
            }
            if (small) g.textSmall(letter, left + (static_cast<float>(s.width) * 0.5f - g.textSmallInk(letter)) * 0.5f, top + static_cast<float>(s.height / 2 - 5) * 0.5f - up * 0.5f, kPadInk, false);
            else g.text(letter, at(left + (static_cast<float>(s.width) * 0.5f - static_cast<float>(g.textWidth(letter) - 1)) * 0.5f), static_cast<float>(y - 3) - up, kPadInk, false);
        }
    }
    return (s.width + 1) / 2;
}

constexpr int kPadPlus = 9;  // the + between two buttons, with its room

}  // namespace

int padGlyphWidth(std::string_view name, bool classic, bool small) {
    const std::size_t both = name.find('&');
    if (both != std::string_view::npos) return padGlyphWidth(name.substr(0, both), classic, small) + kPadPlus + padGlyphWidth(name.substr(both + 1), classic, small);
    return (padShape(name, classic, small).width + 1) / 2;
}

int drawPadGlyph(GuiGraphics& g, std::string_view name, int x, int y, bool classic, std::uint32_t plus, bool small) {
    const std::size_t both = name.find('&');
    if (both == std::string_view::npos) return drawOneButton(g, name, x, y, classic, small);
    const int first = drawOneButton(g, name.substr(0, both), x, y, classic, small);
    if (small) g.textSmall("+", static_cast<float>(x + first + 2), static_cast<float>(y - 2), plus, false);
    else g.text("+", static_cast<float>(x + first + 2), static_cast<float>(y - 3), plus, false);
    return first + kPadPlus + drawOneButton(g, name.substr(both + 1), x + first + kPadPlus, y, classic, small);
}

void drawConsolePrompts(GuiGraphics& g, std::string_view prompts, int width, int height, bool classic) {
    const int right = width - consolePromptLeft(g, width);
    int x = consolePromptLeft(g, width);
    const int y = height - 9;  // (the glyphs' middle, in the kConsolePromptRow every screen leaves free: Screen::resize)
    while (!prompts.empty()) {
        const std::size_t bar = prompts.find('|');
        const std::string_view one = prompts.substr(0, bar);
        prompts = bar == std::string_view::npos ? std::string_view() : prompts.substr(bar + 1);
        if (one.size() < 3) continue;
        const std::string_view glyph = one.substr(0, one.find(' '));
        const std::string label(one.substr(one.find(' ') + 1));
        const bool small = smallText != 1.0f;
        if (x + padGlyphWidth(glyph, classic, small) + 3 + g.textSmallWidth(label) > right) continue;
        x += drawPadGlyph(g, glyph, x, y, classic, 0xFFE0E0E0u, small) + 3;
        g.textSmall(label, static_cast<float>(x), static_cast<float>(y - (small ? 2 : 3)), 0xFFE0E0E0u);
        x += g.textSmallWidth(label) + 8;
    }
}

void Widget::render(GuiGraphics& graphics, int mouseX, int mouseY) {
    if (!visible) return;
    mouseX_ = mouseX;
    mouseY_ = mouseY;
    // Like the game, hover only counts inside the active scissor (e.g. the visible part of a list).
    hovered_ = graphics.containsPointInScissor(mouseX, mouseY) && contains(mouseX, mouseY);
    renderContents(graphics);
    if (hovered_ && interactive) graphics.requestCursor(hoverCursor());
    if (hovered_ && !tooltip.empty() && !secondScreen.roomy()) graphics.setTooltip(tooltip, mouseX, mouseY, x, y, width, height);  // (the row last tapped on a 3DS would cover the ones under it)
}

bool Widget::mouseClicked(double px, double py, int button) {
    if (!visible || !active || !interactive || button != 0 || !contains(px, py)) return false;
    if (onPress) onPress();
    return true;
}

// ---- Button -----------------------------------------------------------------------------

void Button::drawBackground(GuiGraphics& graphics) const {
    const char* sprite = !active ? "widget/button_disabled"
                                 : (isHovered() && (!consoleStyle || menuColors.button) ? "widget/button_highlighted" : "widget/button");  // (the console look tints it, but a pack's own is as the pack means it)
    graphics.blitSprite(sprite, x, y, width, height, argbWhite(alpha));
    if (consoleStyle && isHovered() && !(active && menuColors.button)) focusTint(graphics, x, y, width, height, alpha);  // (a disabled one shows the focus too)
}

void Button::drawLabel(GuiGraphics& graphics) const {
    if (consoleStyle) return drawCentredLabel(graphics, message_, x, y, width, height, active, alpha, isHovered(), isHovered() ? kFocusText : 0);
    drawCentredLabel(graphics, message_, x, y, width, height, active, alpha, isHovered());
}

void Button::renderContents(GuiGraphics& graphics) {
    drawBackground(graphics);
    drawLabel(graphics);
}

// ---- ConsoleTab -------------------------------------------------------------------------

void ConsoleTab::renderContents(GuiGraphics& graphics) {
    consoleTab(graphics, {x, y, width, height}, panel_, current_);
    const int top = current_ ? y : y + 3;
    drawCentredLabel(graphics, message_, x, top + 1, width, y + height - top, true, alpha, isHovered(), isHovered() ? kFocusText : kPanelText, isHovered());
}

// ---- LockedButton -----------------------------------------------------------------------

void LockedButton::renderContents(GuiGraphics& graphics) {
    constexpr int kLockCell = 20;  // the padlock sprites are 20x20
    const std::uint32_t tint = argbWhite(alpha);
    graphics.blitSprite("widget/button_disabled", x, y, width, height, tint);
    if (consoleStyle && isHovered()) focusTint(graphics, x, y, width, height, alpha);
    graphics.blitSprite("widget/locked_button_disabled", x, y, kLockCell, height, tint);
    drawCentredLabel(graphics, message_, x + kLockCell, y, width - kLockCell, height,
                     /*active=*/false, alpha, isHovered());
}

// ---- IconButton -------------------------------------------------------------------------

void IconButton::renderContents(GuiGraphics& graphics) {
    drawBackground(graphics);
    const int iconX = x + width / 2 - iconWidth_ / 2;
    const int iconY = y + height / 2 - iconHeight_ / 2;
    graphics.blitSprite(icon_, iconX, iconY, iconWidth_, iconHeight_, argbWhite(alpha));
}

// ---- PlainTextButton --------------------------------------------------------------------

void PlainTextButton::renderContents(GuiGraphics& graphics) {
    graphics.text(message_, static_cast<float>(x), static_cast<float>(y), argbWhite(alpha),
                  /*shadow=*/true, /*underline=*/isHovered());
}

// ---- LabelWidget ------------------------------------------------------------------------

void LabelWidget::renderContents(GuiGraphics& graphics) {
    // StringWidget: drawn at (x, y + (height - lineHeight) / 2).
    graphics.text(text_, static_cast<float>(x),
                  static_cast<float>(y + (height - Font::kLineHeight) / 2), argbWithAlpha(rgb_, alpha), rgb_ != kPanelText);  // (the console panels' dark text has no shadow)
}

// ---- CheckboxWidget ---------------------------------------------------------------------

bool CheckboxWidget::mouseClicked(double px, double py, int button) {
    if (!Widget::mouseClicked(px, py, button)) return false;
    checked_ = !checked_;
    if (onChange) onChange(checked_);
    return true;
}

void CheckboxWidget::renderContents(GuiGraphics& graphics) {
    if (consoleStyle) return consoleTick(graphics, x, y, height, checked_, isHovered(), label_, kPanelText, alpha, width);
    const char* sprite = checked_ ? (isHovered() ? "widget/checkbox_selected_highlighted" : "widget/checkbox_selected")
                                  : (isHovered() ? "widget/checkbox_highlighted" : "widget/checkbox");
    graphics.blitSprite(sprite, x, y, kBoxSize, kBoxSize, argbWhite(alpha));
    graphics.text(label_, static_cast<float>(x + kBoxSize + kLabelGap),
                  static_cast<float>(y + (kBoxSize - Font::kLineHeight) / 2 + 1), argbWithAlpha(0xE0E0E0u, alpha));
}

// ---- CycleButton ------------------------------------------------------------------------

CycleButton::CycleButton(int px, int py, int w, int h, int valueCount, int initialIndex,
                         std::function<std::string(int index)> labelFor,
                         std::function<bool()> shiftDown)
    : Button({}, px, py, w, h),
      count_(std::max(valueCount, 1)),
      index_(std::clamp(initialIndex, 0, std::max(valueCount, 1) - 1)),
      labelFor_(std::move(labelFor)),
      shiftDown_(std::move(shiftDown)) {
    message_ = labelFor_(index_);
    onPress = [this] {
        if (count_ <= 1) return;  // nothing to cycle to
        const int step = (shiftDown_ && shiftDown_()) ? -1 : 1;  // shift+click goes backwards
        index_ = ((index_ + step) % count_ + count_) % count_;
        message_ = labelFor_(index_);
        if (onChange) onChange(index_);
    };
}

bool CycleButton::keyPressed(int key, int) {  // the console look's d-pad on a row of values: one along, not past the ends
    constexpr int kRight = 262, kLeft = 263;
    if (!consoleStyle || !active || !tickCaption.empty() || count_ <= 1 || (key != kRight && key != kLeft)) return false;
    const int to = index_ + (key == kRight ? 1 : -1);
    if (to < 0 || to >= count_) return true;
    index_ = to;
    message_ = labelFor_(index_);
    if (onChange) onChange(index_);
    return true;
}

void CycleButton::renderContents(GuiGraphics& graphics) {
    if (consoleStyle && !tickCaption.empty()) return consoleTick(graphics, x, y, height, index_ == 0, isHovered(), tickCaption, active ? kPanelText : 0x8B8B8Bu, alpha, width);
    if (consoleStyle && count_ > 1) {  // (LCE picks from a few values on a slider too)
        const bool focus = active && isHovered();
        if (menuColors.slider) graphics.blitSprite(focus ? "widget/slider_highlighted" : "widget/slider", x, y, width, height, argbWhite(alpha));
        else consoleBar(graphics, x, y, width, height, focus, alpha);
        graphics.blitSprite(focus ? "widget/slider_handle_highlighted" : "widget/slider_handle", x + index_ * (width - kSliderHandleWidth) / (count_ - 1), y,
                            kSliderHandleWidth, height, argbWhite(alpha));
        return drawCentredLabel(graphics, message_, x, y, width, height, active, alpha, focus, focus ? kFocusText : 0);
    }
    Button::renderContents(graphics);
}

void CycleButton::setValues(int valueCount, int index) {
    count_ = std::max(valueCount, 1);
    index_ = std::clamp(index, 0, count_ - 1);
    message_ = labelFor_(index_);
}

// ---- EditBox ----------------------------------------------------------------------------

EditBox::EditBox(const Font& font, int px, int py, int w, int h, std::string hint,
                 std::size_t maxLength)
    : Widget(px, py, w, h), font_(font), hint_(std::move(hint)), maxLength_(maxLength) {}

std::string EditBox::text() const { return encodeUtf8(chars_); }

void EditBox::setText(const std::string& utf8) {
    chars_.clear();
    for (const char32_t cp : decodeUtf8(utf8)) {
        if (chars_.size() < maxLength_) chars_.push_back(cp);
    }
    selection_.collapseTo(chars_.size());
}

void EditBox::changed() {
    if (onChange) onChange(text());
}

int EditBox::prefixWidth(std::size_t count) const {
    return font_.width(encodeUtf8(chars_.substr(0, count)));
}

std::size_t EditBox::positionAt(double px) const {
    // The character boundary nearest to the point.
    const double relative = px - (bordered ? x + 4 : x) + shift_;
    std::size_t best = 0;
    double bestDistance = relative < 0 ? -relative : relative;
    for (std::size_t i = 1; i <= chars_.size(); ++i) {
        const double d = std::abs(static_cast<double>(prefixWidth(i)) - relative);
        if (d < bestDistance) {
            bestDistance = d;
            best = i;
        }
    }
    return best;
}

bool EditBox::mouseClicked(double px, double py, int button) {
    if (!visible || !active || button != 0 || !contains(px, py)) return false;
    selection_.collapseTo(positionAt(px));  // the caret goes where the click is; dragging from there selects
    dragging_ = true;
    return true;
}

void EditBox::mouseDragged(double px, double /*py*/) {
    if (dragging_) selection_.cursor = positionAt(px);
}

bool EditBox::mouseReleased(double /*px*/, double /*py*/, int button) {
    if (button == 0) dragging_ = false;
    return false;  // (a text box does not take the release: nothing clicks)
}

bool EditBox::keyPressed(int key, int mods) {
    bool textChanged = false;
    if (!editKey(chars_, selection_, maxLength_, key, mods, textChanged)) return false;
    if (textChanged) changed();
    return true;
}

void EditBox::charTyped(unsigned int codePoint) {
    if (!isAllowedTextChar(static_cast<char32_t>(codePoint)) || (chars_.size() >= maxLength_ && !selection_.any())) return;
    insertText(chars_, selection_, maxLength_, std::u32string(1, static_cast<char32_t>(codePoint)));
    changed();
}

void EditBox::renderContents(GuiGraphics& graphics) {
    if (bordered && consoleStyle) {
        consoleField(graphics, x, y, width, height, focused || isHovered());
    } else if (bordered) {
        graphics.blitSprite(focused ? "widget/text_field_highlighted" : "widget/text_field", x, y, width, height, argbWhite(alpha));
    }
    const int inner = bordered ? width - 8 : width, caretAt = prefixWidth(selection_.cursor);
    shift_ = prefixWidth(chars_.size()) + 6 <= inner ? 0 : std::clamp(shift_, std::max(caretAt + 6 - inner, 0), caretAt);
    const int textX = (bordered ? x + 4 : x) - shift_;
    const int textY = bordered ? y + (height - 8) / 2 : y;
    constexpr std::uint32_t kTextColor = 0xFFE0E0E0u;  // EditBox.DEFAULT_TEXT_COLOR
    constexpr std::uint32_t kHintColor = 0xFFAAAAAAu;  // ChatFormatting.GRAY

    if (chars_.empty() && !focused) {
        graphics.text(consoleStyle ? ellipsize(font_, hint_, inner) : hint_, static_cast<float>(textX), static_cast<float>(textY), kHintColor);
        return;
    }
    struct Clip {  // (only text that is too long is clipped)
        GuiGraphics* g;
        ~Clip() {
            if (g != nullptr) g->popScissor();
        }
    } clip{prefixWidth(chars_.size()) + 6 > inner ? &graphics : nullptr};
    if (clip.g != nullptr) graphics.pushScissor(textX + shift_, y, textX + shift_ + inner, y + height);
    graphics.text(text(), static_cast<float>(textX), static_cast<float>(textY), kTextColor);
    if (selection_.any()) {  // what is selected: a light bar with the text in blue on it (the game inverts the colours there)
        const int from = textX + prefixWidth(selection_.begin()), to = textX + prefixWidth(selection_.end());
        graphics.fill(from, textY - 1, to, textY + 1 + Font::kLineHeight, 0xFFFFFFFFu);
        graphics.text(encodeUtf8(chars_.substr(selection_.begin(), selection_.end() - selection_.begin())), static_cast<float>(from), static_cast<float>(textY), 0xFF1F1FFFu, false);
    }
    if (focused && (static_cast<long long>(graphics.timeMillis()) / 300) % 2 == 0) {
        const int caretX = textX + prefixWidth(selection_.cursor);
        if (selection_.cursor == chars_.size()) {
            graphics.text("_", static_cast<float>(caretX), static_cast<float>(textY), kTextColor);
        } else {
            graphics.fill(caretX, textY - 1, caretX + 1, textY + 1 + Font::kLineHeight, 0xFFD0D0D0u);
        }
    }
}

int FieldRow::rowHeight() const { return secondScreen.roomy() ? 34 : 26; }

void FieldRow::renderContents(GuiGraphics& graphics) {
    graphics.text(caption_, static_cast<float>(x), static_cast<float>(y + 1), argbWithAlpha(isHovered() ? kFocusText : kPanelText, alpha), isHovered());
    box.x = x, box.y = y + 10, box.width = width, box.height = height - 10;
    box.render(graphics, isHovered() ? x + 1 : -10000, y + 11);
}

// ---- SliderWidget -----------------------------------------------------------------------

SliderWidget::SliderWidget(int px, int py, int w, int h, double initialValue, LabelFunction label)
    : Widget(px, py, w, h),
      value_(std::clamp(initialValue, 0.0, 1.0)),
      labelFunction_(std::move(label)) {
    message_ = labelFunction_ ? labelFunction_(value_) : std::string();
}

void SliderWidget::setValue(double value) {
    const double old = value_;
    value_ = std::clamp(value, 0.0, 1.0);
    if (old != value_ && onValueChanged) onValueChanged(value_);
    if (labelFunction_) message_ = labelFunction_(value_);
}

void SliderWidget::syncValue(double value) {
    value_ = std::clamp(value, 0.0, 1.0);
    if (labelFunction_) message_ = labelFunction_(value_);
}

void SliderWidget::setValueFromMouse(double px) {
    setValue((px - (x + kSliderHandleWidth / 2)) / static_cast<double>(width - kSliderHandleWidth));
}

bool SliderWidget::mouseClicked(double px, double py, int button) {
    if (!visible || !active || button != 0 || !contains(px, py)) return false;
    dragging_ = true;
    setValueFromMouse(px);
    return true;
}

bool SliderWidget::mouseReleased(double, double, int button) {
    if (button != 0 || !dragging_) return false;
    dragging_ = false;
    return true;  // the game plays the click when a slider is let go
}

void SliderWidget::mouseDragged(double px, double) {
    if (dragging_) setValueFromMouse(px);
}

CursorType SliderWidget::hoverCursor() const {
    if (!active) return CursorType::NotAllowed;
    return dragging_ || consoleStyle ? CursorType::ResizeHorizontal : CursorType::PointingHand;
}

bool SliderWidget::keyPressed(int key, int) {
    constexpr int kRight = 262, kLeft = 263;
    if (!active || (key != kRight && key != kLeft)) return false;
    setValue(value_ + (key == kRight ? 1.0 : -1.0) / 32.0);  // ponytail: 1/32 of the track a press; a slider with more steps skips some
    return true;
}

void SliderWidget::renderContents(GuiGraphics& graphics) {
    const std::uint32_t tint = argbWhite(alpha);
    if (consoleStyle) {  // a dark bar with the game's handle on it
        const bool focus = active && (isHovered() || dragging_);
        if (focus && !menuColors.slider) consoleBar(graphics, x, y, width, height, true, alpha);
        else graphics.blitSprite(focus ? "widget/slider_highlighted" : "widget/slider", x, y, width, height, tint);  // (LCE's bar is dark stone)
        const int handleX = x + static_cast<int>(value_ * static_cast<double>(width - kSliderHandleWidth));
        graphics.blitSprite(focus ? "widget/slider_handle_highlighted" : "widget/slider_handle", handleX, y, kSliderHandleWidth, height, tint);
        return drawCentredLabel(graphics, message_, x, y, width, height, active, alpha, focus, focus ? kFocusText : 0);
    }
    graphics.blitSprite("widget/slider", x, y, width, height, tint);

    const int handleX = x + static_cast<int>(value_ * static_cast<double>(width - kSliderHandleWidth));
    const bool highlighted = active && (isHovered() || dragging_);
    graphics.blitSprite(highlighted ? "widget/slider_handle_highlighted" : "widget/slider_handle",
                        handleX, y, kSliderHandleWidth, height, tint);

    drawCentredLabel(graphics, message_, x, y, width, height, active, alpha, isHovered());
}

}  // namespace falcon
