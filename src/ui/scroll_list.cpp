#include "falcon/ui/scroll_list.hpp"

#include "falcon/ui/menu_colors.hpp"

#include <algorithm>

namespace falcon {
namespace {

int scrollbarWidth() { return consoleStyle ? kConsoleScrollbarWidth : 6; }
int trackInset() { return consoleStyle ? kConsoleScrollArrow : 0; }  // (the arrows at its ends)
constexpr int kArrowRow = 9;  // the console look's arrows, under the rows
constexpr int kMinScrollerHeight = 32;
constexpr int kContentPadding = 2;
constexpr int kFarAway = -10000;  // a mouse position that is never over anything

constexpr std::uint32_t kBackground = 0x70000000u;       // menu_list_background.png
constexpr std::uint32_t kSeparatorLight = 0x33FFFFFFu;   // header/footer separator rows
constexpr std::uint32_t kSeparatorDark = 0xBF000000u;

}  // namespace

ScrollList::ScrollList(int px, int py, int w, int h, int itemHeight, int rowWidth,
                       ScrollbarPlacement placement, bool shrinkRowsWhenScrollable, bool selectable)
    : Widget(px, py, w, h),
      itemHeight_(itemHeight),
      rowWidth_(rowWidth),
      placement_(placement),
      shrinkRows_(shrinkRowsWhenScrollable),
      selectable_(selectable) {
    interactive = false;  // the cursor is requested by the rows' own widgets / the scrollbar
}

void ScrollList::clearEntries() {
    entries_.clear();
    selected_ = -1;
    clampScroll();
}

void ScrollList::keepEntries(std::size_t first) {
    if (first < entries_.size()) entries_.resize(first);
    if (selected_ >= static_cast<int>(first)) selected_ = -1;
    clampScroll();
}

void ScrollList::setBounds(int px, int py, int w, int h) {
    x = px;
    y = py;
    width = w;
    height = h;
    clampScroll();
}

int ScrollList::contentHeight() const {
    int total = 0;
    for (const auto& e : entries_) total += e->height;
    return total + 2 * kContentPadding;
}

int ScrollList::maxScroll() const {
    const int over = contentHeight() - shownHeight();
    if (!arrows() || over <= 0) return std::max(0, over);
    int top = 0;  // (whole rows: the first that leaves room for all the rest)
    for (std::size_t i = 0; i + 1 < entries_.size() && top < over; ++i) top += entries_[i]->height;
    return top;
}

int ScrollList::shownHeight() const { return arrows() && contentHeight() > height ? height - kArrowRow : height; }

bool ScrollList::shown(const Rect& row) const {
    if (arrows()) return row.y >= y && row.y + row.height <= y + shownHeight();
    return row.y + row.height >= y && row.y <= y + height;
}

Rect ScrollList::arrow(bool down) const { return {rowLeft() + baseRowWidth() - (down ? 24 : 44), y + height - kArrowRow - 1, 16, kArrowRow + 3}; }

void ScrollList::setScrollAmount(double amount) {
    const double most = static_cast<double>(maxScroll());
    if (arrows() && amount > 0.0 && amount < most) {  // to a row's top: the next one down, or up
        int top = 0;
        for (const auto& e : entries_) {
            const int next = top + e->height;
            if (amount > scroll_ ? top >= amount : next > amount) break;
            top = next;
        }
        amount = top;
    }
    scroll_ = std::clamp(amount, 0.0, most);
}

void ScrollList::clampScroll() { setScrollAmount(scroll_); }

int ScrollList::scrollerHeight() const {
    if (wide()) return std::clamp(height * height / std::max(contentHeight(), 1), 32, std::max(height, 32));
    if (consoleStyle) return kConsoleScrollThumb;  // (LCE's is as large whatever the list)
    const int content = std::max(contentHeight(), 1);
    const auto raw = static_cast<int>(static_cast<float>(height * height) / static_cast<float>(content));
    return std::clamp(raw, kMinScrollerHeight, std::max(height - 8, kMinScrollerHeight));
}

int ScrollList::scrollbarX() const {
    if (wide()) return x + width - kConsoleWideBar - 12;
    return placement_ == ScrollbarPlacement::RightOfRow ? rowLeft() + baseRowWidth() + (consoleStyle ? 2 : 6 + 2)
                                                        : x + width - scrollbarWidth();
}

int ScrollList::scrollbarY() const {
    const int max = maxScroll();
    if (max <= 0) return y;
    const int inset = wide() ? 0 : trackInset(), top = y + inset;
    return std::max(top, static_cast<int>(scroll_) * (height - 2 * inset - scrollerHeight()) / max + top);
}

int ScrollList::entryWidth() const {
    if (wide()) return baseRowWidth();
    return baseRowWidth() - ((shrinkRows_ && showsBar()) ? scrollbarWidth() + (consoleStyle ? 2 : 0) : 0);
}

Rect ScrollList::entryRect(std::size_t index) const {
    int top = y + kContentPadding - static_cast<int>(scroll_);
    for (std::size_t i = 0; i < index && i < entries_.size(); ++i) top += entries_[i]->height;
    return {rowLeft(), top, entryWidth(), index < entries_.size() ? entries_[index]->height : 0};
}

bool ScrollList::overScrollbar(double px, double py) const {
    if (!scrollable()) return false;
    const int sx = scrollbarX();
    return px >= sx && px <= sx + (wide() ? kConsoleWideBar : scrollbarWidth()) && py >= y && py < y + height;
}

int ScrollList::entryIndexAt(double px, double py) const {
    if (!contains(px, py)) return -1;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Rect r = entryRect(i);
        if (px >= r.x && px < r.x + r.width && py >= r.y && py < r.y + r.height && shown(r)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// ---- drawing ----------------------------------------------------------------------------

void ScrollList::renderContents(GuiGraphics& graphics) {
    // The mouse only counts when it is over the visible part of the list.
    const bool mouseInside = isHovered();
    const int mouseX = mouseInside ? mouseX_ : kFarAway;
    const int mouseY = mouseInside ? mouseY_ : kFarAway;
    overScrollbarHover_ = mouseInside && overScrollbar(mouseX_, mouseY_);

    // The console look: the rows on a light panel, and a list you pick from in a sunken well, each row a stone button.
    if (consoleStyle) {
        const Rect f = consoleFrame();
        if (bare) consoleWell(graphics, x, y - 1, width, height + 2);
        else consolePanel(graphics, f.x, f.y, f.width, f.height);
        if (selectable_ && !bare) consoleWell(graphics, f.x + 6, y - 1, (wide() || showsBar() ? scrollbarX() - (wide() ? 3 : 1) : f.x + f.width - 6) - f.x - 6, height + 2);  // (the scroll bar stands beside it)
    } else {
        graphics.fill(x, y, x + width, y + height, kBackground);
    }

    graphics.enableScissor(x, y, x + width, y + height);
    const int bottom = y + height;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Rect r = entryRect(i);
        if (!shown(r)) continue;

        const bool hovered = mouseInside && !overScrollbarHover_ && mouseX >= r.x &&
                             mouseX < r.x + r.width && mouseY >= r.y && mouseY < r.y + r.height;
        if (consoleStyle && selectable_) {
            const bool lit = hovered || (static_cast<int>(i) == selected_ && !bare);
            graphics.blitSprite(lit && menuColors.button ? "widget/button_highlighted" : "widget/button", r.x, r.y, r.width, r.height);
            if (lit && !menuColors.button) graphics.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + r.height - 1, 0xA68F9CF0u);
        } else if (selectable_ && static_cast<int>(i) == selected_) {
            // Selection frame: white when the list has focus, grey otherwise, with a black inside.
            graphics.fill(r.x, r.y, r.x + r.width, r.y + r.height, focused ? 0xFFFFFFFFu : 0xFF808080u);
            graphics.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + r.height - 1, 0xFF000000u);
        }
        entries_[i]->render(graphics, r, mouseX, mouseY,
                            RowState{hovered, selectable_ && static_cast<int>(i) == selected_, focused});
    }
    graphics.disableScissor();

    // Separator lines just outside the visible area: faint white then dark above the list, dark
    // then faint white below it.
    if (!consoleStyle) {
        graphics.fill(x, y - 2, x + width, y - 1, kSeparatorLight);
        graphics.fill(x, y - 1, x + width, y, kSeparatorDark);
        graphics.fill(x, bottom, x + width, bottom + 1, kSeparatorDark);
        graphics.fill(x, bottom + 1, x + width, bottom + 2, kSeparatorLight);
    }

    if (arrows() && scrollable()) {
        for (const bool down : {false, true}) {
            if (down ? scroll_ >= maxScroll() : scroll_ <= 0.0) continue;
            const Rect a = arrow(down);
            consoleArrow(graphics, a.x + 3, a.y + 4, down ? ArrowWay::Down : ArrowWay::Up);
        }
    }
    if (wide() || showsBar()) {
        if (wide()) {
            consoleWideBar(graphics, scrollbarX(), y, kConsoleWideBar, height, scrollbarY(), scrollerHeight());
        } else if (consoleStyle) {
            consoleScrollbar(graphics, scrollbarX(), y, height, scroll_ / std::max(1, maxScroll()), scrollable());
        } else {
            graphics.blitSprite("widget/scroller_background", scrollbarX(), y, scrollbarWidth(), height);
            graphics.blitSprite("widget/scroller", scrollbarX(), scrollbarY(), scrollbarWidth(), scrollerHeight());
        }
        if (scrolling_) {
            graphics.requestCursor(CursorType::ResizeVertical);
        } else if (overScrollbarHover_) {
            graphics.requestCursor(CursorType::PointingHand);
        }
    }
}

// ---- input ------------------------------------------------------------------------------

Rect ScrollList::consoleFrame() const {
    if (wide()) return {x + 6, y - 6 - consoleHead, width - 12, height + 12 + consoleHead + consoleFoot};
    const int pad = keepsBar ? kConsoleBarPad : kConsolePad;  // (the scrollbar is in the right one)
    return {rowLeft() - pad, y - 6 - consoleHead, baseRowWidth() + 2 * pad, height + 12 + consoleHead + consoleFoot};
}

bool ScrollList::mouseClicked(double px, double py, int button) {
    if (visible && active && button == 1 && consoleStyle && onOptions) {
        const int index = entryIndexAt(px, py);
        if (index < 0) return false;
        select(index);
        onOptions(index);
        clickSound_ = true;
        return true;
    }
    if (!visible || !active || button != 0) return false;
    if (overScrollbar(px, py)) {
        if (consoleStyle && (py < scrollbarY() || py >= scrollbarY() + scrollerHeight())) {  // an arrow, or the groove: two rows that way
            setScrollAmount(scroll_ + (py < scrollbarY() ? -2.0 : 2.0) * itemHeight_);
            clickSound_ = true;
            return true;
        }
        scrolling_ = true;
        lastDragY_ = py;
        clickSound_ = false;
        return true;
    }
    if (arrows() && scrollable()) {
        for (const bool down : {false, true}) {
            const Rect a = arrow(down);
            if (px < a.x || px >= a.x + a.width || py < a.y || py >= a.y + a.height) continue;
            setScrollAmount(scroll_ + (down ? 1.0 : -1.0) * (shownHeight() - itemHeight_));  // (a page less a row)
            clickSound_ = true;
            return true;
        }
    }
    const int index = entryIndexAt(px, py);
    if (index < 0) return false;

    const Rect r = entryRect(static_cast<std::size_t>(index));
    const ClickOutcome outcome = entries_[static_cast<std::size_t>(index)]->mouseClicked(r, px, py, button);
    if (outcome.consumed) {
        clickSound_ = outcome.clickSound;
        return true;
    }
    if (selectable_) {  // plain click on a row selects it (silently)
        select(index);
        clickSound_ = false;
        if (consoleStyle && onActivate) {
            clickSound_ = true;
            onActivate(index);
        }
        return true;
    }
    return false;
}

void ScrollList::select(int index, bool scrollIntoView) {
    selected_ = index >= 0 && index < static_cast<int>(entries_.size()) ? index : -1;
    if (scrollIntoView && selected_ >= 0) scrollToEntry(selected_);
    if (onSelectionChanged) onSelectionChanged(selected_);
}

void ScrollList::scrollToEntry(int index) {
    if (index < 0 || index >= static_cast<int>(entries_.size())) return;
    const Rect r = entryRect(static_cast<std::size_t>(index));
    const int above = r.y - y - kContentPadding;            // how far the row sticks out over the top
    if (above < 0) setScrollAmount(scroll_ + above);
    const int below = (y + shownHeight()) - r.y - r.height - (arrows() ? 0 : kContentPadding);  // ... and under the bottom
    if (below < 0) setScrollAmount(scroll_ - below);
}

void ScrollList::navTargets(std::vector<NavTarget>& out) {
    if (!visible) return;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const std::size_t from = out.size();
        entries_[i]->navTargets(entryRect(i), selectable_, out);
        for (std::size_t t = from; t < out.size(); ++t) out[t].list = this, out[t].entry = static_cast<int>(i);
    }
}

bool ScrollList::keyPressed(int key, int /*mods*/) {
    if (!selectable_ || entries_.empty()) return false;
    if (consoleStyle) return false;  // (its d-pad moves the pointer, and Enter presses what that is on: Screen::moveFocus)
    constexpr int kEnter = 257;
    constexpr int kKeypadEnter = 335;
    constexpr int kSpace = 32;
    constexpr int kDown = 264;
    constexpr int kUp = 265;
    const int last = static_cast<int>(entries_.size()) - 1;
    if (key == kDown || key == kUp) {
        int next;
        if (key == kDown) {
            next = selected_ < 0 ? 0 : selected_ + 1;
        } else {
            next = selected_ < 0 ? last : selected_ - 1;
        }
        if (next < 0 || next > last) {  // past either end: the selection and the focus are dropped
            select(-1);
            focused = false;
        } else {
            select(next, /*scrollIntoView=*/true);
        }
        return true;
    }
    if ((key == kEnter || key == kKeypadEnter || key == kSpace) && selected_ >= 0) {
        if (onActivate) onActivate(selected_);
        return true;
    }
    return false;
}

bool ScrollList::mouseReleased(double px, double py, int button) {
    if (button == 0) scrolling_ = false;
    bool click = false;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        click = entries_[i]->mouseReleased(entryRect(i), px, py, button) || click;
    }
    return click;
}

void ScrollList::mouseDragged(double px, double py) {
    if (scrolling_) {
        const int bottom = y + height;
        if (py < y) {
            setScrollAmount(0.0);
        } else if (py > bottom) {
            setScrollAmount(maxScroll());
        } else {
            const double track = std::max(1, height - 2 * trackInset() - scrollerHeight());
            const double ratio = std::max(1.0, static_cast<double>(maxScroll()) / track);
            setScrollAmount(scroll_ + (py - lastDragY_) * ratio);
        }
        lastDragY_ = py;
        return;
    }
    for (std::size_t i = 0; i < entries_.size(); ++i) entries_[i]->mouseDragged(entryRect(i), px, py);
}

bool ScrollList::mouseScrolled(double px, double py, double dy) {
    if (!contains(px, py)) return false;
    setScrollAmount(scroll_ - dy * static_cast<double>(itemHeight_ / 2));
    return true;
}

}  // namespace falcon
