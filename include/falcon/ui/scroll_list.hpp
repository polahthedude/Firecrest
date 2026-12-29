#pragma once

#include "falcon/platform/second_screen.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/ui/widgets.hpp"

#include <functional>
#include <memory>
#include <vector>

namespace falcon {

// A vertically scrolling list of rows, like the game's AbstractSelectionList: a translucent
// background, rows clipped to the list, header/footer separator lines, a mouse-wheel and a
// draggable scrollbar (shown only when the rows do not all fit).
class ScrollList : public Widget {
public:
    struct ClickOutcome {
        bool consumed = false;
        bool clickSound = false;  // play the UI click for this press
    };

    // What the list knows about a row when it is drawn.
    struct RowState {
        bool hovered = false;      // the cursor is over this row
        bool selected = false;     // this is the list's selected row
        bool listFocused = false;  // the list has keyboard focus
    };

    class Entry {
    public:
        explicit Entry(int entryHeight) : height(entryHeight) {}
        virtual ~Entry() = default;

        int height;

        // `r` is the row's rectangle. The mouse position is far off-screen when the cursor is not
        // over the visible part of the list.
        virtual void render(GuiGraphics& graphics, const Rect& r, int mouseX, int mouseY,
                            const RowState& state) = 0;
        virtual ClickOutcome mouseClicked(const Rect& /*r*/, double /*px*/, double /*py*/, int /*button*/) {
            return {};
        }
        // Returns true if the release should play the click sound.
        virtual bool mouseReleased(const Rect& /*r*/, double /*px*/, double /*py*/, int /*button*/) {
            return false;
        }
        virtual void mouseDragged(const Rect& /*r*/, double /*px*/, double /*py*/) {}
        // Where the arrow keys can go in this row (`r` as in render): the whole row in a list you pick rows from, else nothing
        // (a row of buttons gives its buttons).
        virtual void navTargets(const Rect& r, bool selectable, std::vector<NavTarget>& out) {
            if (selectable) out.push_back({r});
        }
    };

    enum class ScrollbarPlacement {
        RightOfRow,   // 8px right of the row (options lists)
        InsideRight,  // over the right edge of the list (pack lists)
    };

    // `rowWidth` 0 means "the list width minus 4". With `shrinkRowsWhenScrollable` rows are 6px
    // narrower while the scrollbar is shown.
    ScrollList(int px, int py, int w, int h, int itemHeight, int rowWidth,
               ScrollbarPlacement placement, bool shrinkRowsWhenScrollable, bool selectable);

    template <class T, class... Args>
    T& addEntry(Args&&... args) {
        auto entry = std::make_unique<T>(std::forward<Args>(args)...);
        T& ref = *entry;
        entries_.push_back(std::move(entry));
        clampScroll();
        return ref;
    }
    void clearEntries();
    void keepEntries(std::size_t first);  // the first so many stay, the rest go
    [[nodiscard]] std::size_t entryCount() const { return entries_.size(); }

    // Moves/resizes the list (e.g. after a window resize); the scroll position is re-clamped.
    void setBounds(int px, int py, int w, int h);

    [[nodiscard]] int contentHeight() const;
    [[nodiscard]] int maxScroll() const;
    [[nodiscard]] bool scrollable() const { return maxScroll() > 0; }
    [[nodiscard]] double scrollAmount() const { return scroll_; }
    void setScrollAmount(double amount);
    // The console look has no bar but where `keepsBar` asks for one (greyed out while it all fits, as LCE's): a list shows whole rows only, and
    // yellow arrows in its lower right corner say where there are more (`arrows`).
    bool keepsBar = false;
    [[nodiscard]] bool arrows() const { return consoleStyle && !keepsBar && !wide(); }
    [[nodiscard]] bool showsBar() const { return !arrows() && (scrollable() || (consoleStyle && selectable_)); }
    [[nodiscard]] int scrollerHeight() const;
    [[nodiscard]] int scrollbarX() const;
    [[nodiscard]] int rowLeft() const { return wide() ? x + 14 : x + width / 2 - baseRowWidth() / 2; }
    [[nodiscard]] int entryWidth() const;
    // The rectangle of entry `index` at the current scroll position.
    [[nodiscard]] Rect entryRect(std::size_t index) const;

    [[nodiscard]] int selectedIndex() const { return selected_; }
    void setSelectedIndex(int index) { selected_ = index; }  // silently
    // Selects a row (-1 for none) as a click or the arrow keys do: scrolls it into view when asked
    // and calls onSelectionChanged.
    void select(int index, bool scrollIntoView = false);
    void scrollToEntry(int index);

    // The user changed the selection (click or Up/Down); -1 means nothing is selected any more.
    std::function<void(int index)> onSelectionChanged;
    // Enter, Keypad Enter or Space on the selected row (in the console look, a click too: A opens a row at once).
    std::function<void(int index)> onActivate;
    // The console look's second button (2, or a right click) on a row, which is selected first.
    std::function<void(int index)> onOptions;
    // Where the console look draws the list's panel: this much wider than the rows at each side.
    static constexpr int kConsolePad = 9, kConsoleBarPad = 14;  // (with a scroll bar in it)
    [[nodiscard]] Rect consoleFrame() const;
    int consoleHead = 0;  // room kept in the panel over the rows (a tick, a title)
    bool bare = false;    // a well alone: the panel is its screen's
    int consoleFoot = 0;  // room kept in the panel under the rows (a line about the row pointed at)

    bool mouseClicked(double px, double py, int button) override;
    bool keyPressed(int key, int mods) override;
    bool mouseReleased(double px, double py, int button) override;
    void mouseDragged(double px, double py) override;
    bool mouseScrolled(double px, double py, double dy) override;
    void navTargets(std::vector<NavTarget>& out) override;  // every row's, the hidden ones too (moveFocus scrolls to them)
    [[nodiscard]] bool clicksOnPress() const override { return clickSound_; }
    [[nodiscard]] bool focusable() const override { return true; }

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    [[nodiscard]] int baseRowWidth() const { return wide() ? width - 14 - 4 - kConsoleWideBar - 12 : rowWidth_ > 0 ? rowWidth_ : width - 4; }
    // A list as wide as the second screen: its rows from edge to edge beside a scroll bar for a finger.
    [[nodiscard]] bool wide() const { return secondScreen.roomy() && width >= 300; }
    [[nodiscard]] int scrollbarY() const;
    [[nodiscard]] int shownHeight() const;  // the height the rows have: less the arrows' where there are any
    [[nodiscard]] bool shown(const Rect& row) const;
    [[nodiscard]] Rect arrow(bool down) const;  // where a finger or a pointer presses it
    [[nodiscard]] bool overScrollbar(double px, double py) const;
    [[nodiscard]] int entryIndexAt(double px, double py) const;
    void clampScroll();

    std::vector<std::unique_ptr<Entry>> entries_;
    int itemHeight_;
    int rowWidth_;
    ScrollbarPlacement placement_;
    bool shrinkRows_;
    bool selectable_;

    double scroll_ = 0.0;
    int selected_ = -1;
    bool scrolling_ = false;
    double lastDragY_ = 0.0;
    bool clickSound_ = false;
    bool overScrollbarHover_ = false;
};

// A row that is only a label, run when clicked (the console menus' "Create World" and "Add Server").
class LabelEntry : public ScrollList::Entry {
public:
    LabelEntry(int height, std::string label, const char* icon, std::function<void()> press)  // `icon`: one of the game's textures
        : Entry(height), label_(std::move(label)), icon_(icon), press_(std::move(press)) {}
    void render(GuiGraphics& g, const Rect& r, int, int, const ScrollList::RowState& state) override {
        const Texture2D& icon = g.textures().get(icon_);
        g.blit(icon, r.x + 5, r.y + (r.height - 20) / 2, 0.0f, 0.0f, 20, 20, 16, 16, 16, 16);
        labelIn(g, label_, r.x + 33, r.y + r.height / 2, r.width - 38, state.hovered ? 0xFFFFFF40u : 0xFFFFFFFFu, state.hovered);
    }
    ScrollList::ClickOutcome mouseClicked(const Rect&, double, double, int) override {
        press_();
        return {true, true};
    }

private:
    std::string label_;
    const char* icon_;
    std::function<void()> press_;
};

}  // namespace falcon
