#pragma once

#include "falcon/ui/text_edit.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/util/console.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The Legacy Console look (ports/wii/docs/lce-ui-plan.md): buttons, sliders, boxes and fields drawn as flat bevelled panels with a gold
// border on the one under the pointer, instead of the game's sprites, and the arrow keys (a controller's d-pad) moving the
// pointer from one button or slot to the next. Not vanilla, so off on the PC; on by default on the Wii, which has no mouse.
// FALCON_CONSOLE_UI=1 or 0 sets it anywhere (client.cpp).
#ifdef FALCON_CONSOLE
inline bool consoleStyle = true;
#else
inline bool consoleStyle = false;
#endif

class ScrollList;

// The console look's surfaces (widgets.cpp), from fills only:
// a raised light grey panel (black outline with its corners cut, white top and left, grey bottom and right), what menus and
// containers sit on;
void consolePanel(GuiGraphics& g, int x, int y, int w, int h);
// a tab at the edge of a panel, drawn after it. `tab` reaches from its outer edge to the panel's; a closed one stands 3 lower. The open one runs
// into the panel; one at the panel's end takes over its corner. consoleTabRect places the `index`-th of `count` along the panel's top;
enum class TabSide { Top, Bottom, Left };
void consoleTab(GuiGraphics& g, const Rect& tab, const Rect& panel, bool open, TabSide side = TabSide::Top);
[[nodiscard]] Rect consoleTabRect(const Rect& panel, int count, int index, int depth);
// a scroll bar's raised square with round corners; faint where there is nothing to scroll;
void consoleThumb(GuiGraphics& g, int x, int y, int size, bool scrolls = true);
// a scroll bar `h` high with its arrows: a pale groove, the thumb standing out 1 on both sides of it `at` (0 to 1) the way down, and a yellow arrow
// beyond each end that has more;
constexpr int kConsoleScrollbarWidth = 9, kConsoleScrollArrow = 7, kConsoleScrollThumb = 11;
void consoleScrollbar(GuiGraphics& g, int x, int y, int h, double at, bool scrolls = true);
// one of those arrows alone, 9 wide and 5 high, its corner at (x, y): a list that has more rows that way;
enum class ArrowWay { Up, Down, Left, Right };
void consoleArrow(GuiGraphics& g, int x, int y, ArrowWay way);  // (5 wide and 9 high to a side)
// the pointer in the menus, its middle at (x, y): LCE's white cross with an open centre, at half the GUI's pixel size;
void consoleCursor(GuiGraphics& g, float x, float y);
// a sunken grey well, what slots and lists sit in;
void consoleWell(GuiGraphics& g, int x, int y, int w, int h);
// one slot's square (18 x 18 at x, y: a slot's item goes at x + 1, y + 1);
void consoleSlot(GuiGraphics& g, int x, int y, int size = 18);
// the prompt row at the bottom left: "A Select|B Back", each a button in its own shape, then what it does. The first come first: one with no room left is
// not shown;
void drawConsolePrompts(GuiGraphics& g, std::string_view prompts, int width, int height, bool classic);
// a controller's button as it looks (padButtonGlyph's name): the Remote's round ones and its tall B, the Nunchuk's oval C and square Z, the Classic
// Controller's (`classic`) small letters, pill L and R and oval ZL and ZR, or the D-pad with that arm lit ("Sides": left and right). "-&A" is two buttons, `plus` the colour of the + between
// them. `compact`: drawn for text at smallText's size (11 high), else 13 high, its middle at `y`; returns how wide it is;
int drawPadGlyph(GuiGraphics& g, std::string_view name, int x, int y, bool classic, std::uint32_t plus = 0xFFE0E0E0u, bool compact = false);
[[nodiscard]] int padGlyphWidth(std::string_view name, bool classic, bool compact = false);
// a button's outline, in half GUI units: its size and its corners' radius; or an oval as large as it, or the D-pad's cross.
struct PadShape {
    int width, height;
    int corner = 0;
    bool oval = false, cross = false;
    bool operator==(const PadShape&) const = default;
};
[[nodiscard]] PadShape padShape(std::string_view name, bool classic, bool compact = false);
[[nodiscard]] Image menuIcon(std::string_view name);  // world, gear, players, paper or door; empty for another name
[[nodiscard]] Image padImage(std::string_view name, bool classic, bool compact);  // its picture, a dot for each half unit, without the letter
// how far in that row starts (and whatever is at its right end stops): nothing where the screen size already keeps it off the edge;
[[nodiscard]] int consolePromptLeft(const GuiGraphics& g, int width);
// Words at twice their size, the middle of the line at `middle`; and a row's: at that size on a second screen where `room` is enough;
void bigText(GuiGraphics& g, const std::string& text, int x, int middle, std::uint32_t argb, bool shadow = true);
void labelIn(GuiGraphics& g, const std::string& text, int x, int middle, int room, std::uint32_t argb, bool pointed, bool shadow = true, bool centred = false);
// a second screen's menus: the title on a tab over the panel (drawn after it), a scroll bar a finger can hold; and where a unit is two
// pixels, the ground of an item window and a small tab or button (0 grey, 1 the open one, 2 green);
constexpr int kConsoleTitle = 30, kConsoleWideBar = 28;
void consoleTitle(GuiGraphics& g, const std::string& text, int width);
void consoleGround(GuiGraphics& g, int width, int height);
void consoleCell(GuiGraphics& g, const Rect& r, int kind);
void consoleWideBar(GuiGraphics& g, int x, int y, int w, int h, int thumbY, int thumbHeight);
// a tooltip's or a tip's slate box.
void consoleTip(GuiGraphics& g, int x, int y, int w, int h);
// The bar one types into: a grey field with a dark edge, and a yellow outline round that while it is `chosen`. And a white line of text with a black edge all round, centred on `x`.
void consoleField(GuiGraphics& g, int x, int y, int w, int h, bool chosen);
void outlinedText(GuiGraphics& g, const std::string& text, float x, float y, float scale);

// Somewhere the arrow keys can move the pointer to (Screen::moveFocus): a widget, a list row, a slot. A target inside a list
// says which row it is in, so the list can scroll it into view first.
struct NavTarget {
    Rect rect;
    class Widget* widget = nullptr;  // the widget there (a slider steps with left and right), if it is one
    ScrollList* list = nullptr;
    int entry = -1;
};

// Base GUI widget: a rectangle that can be hovered and clicked.
class Widget {
public:
    Widget(int px, int py, int w, int h) : x(px), y(py), width(w), height(h) {}
    virtual ~Widget() = default;

    int x;
    int y;
    int width;
    int height;
    bool active = true;
    bool visible = true;
    bool interactive = true;  // false for plain labels: no hover cursor, never consumes clicks
    float alpha = 1.0f;
    std::function<void()> onPress;
    // Shown in a box next to the cursor while the widget is hovered ('\n' starts a new paragraph).
    std::string tooltip;

    [[nodiscard]] bool isHovered() const { return hovered_; }
    [[nodiscard]] bool contains(double px, double py) const {
        return px >= x && py >= y && px < x + width && py < y + height;
    }

    // Updates hover state, draws the widget and asks for the matching cursor shape.
    void render(GuiGraphics& graphics, int mouseX, int mouseY);

    // Returns true if the click was consumed.
    virtual bool mouseClicked(double px, double py, int button);
    // Returns true if the release should play the click sound (sliders click on release).
    virtual bool mouseReleased(double /*px*/, double /*py*/, int /*button*/) { return false; }
    virtual void mouseDragged(double /*px*/, double /*py*/) {}
    // Whether pressing this widget plays the click sound right away.
    [[nodiscard]] virtual bool clicksOnPress() const { return true; }

    // Mouse wheel over the widget (dy > 0 = up). Returns true if consumed.
    virtual bool mouseScrolled(double /*px*/, double /*py*/, double /*dy*/) { return false; }
    // Keyboard input, delivered only to the focused widget.
    virtual bool keyPressed(int /*key*/, int /*mods*/) { return false; }
    virtual void charTyped(unsigned int /*codePoint*/) {}
    [[nodiscard]] virtual bool focusable() const { return false; }
    bool focused = false;
    // Where the arrow keys can go in this widget: itself, unless it is a label (a list gives its rows or their buttons).
    virtual void navTargets(std::vector<NavTarget>& out) {
        if (visible && interactive) out.push_back({{x, y, width, height}, this});
    }
    // How high it is in a list of the console look's rows when that is its own affair (0: as the list has its buttons, bars and ticks).
    [[nodiscard]] virtual int rowHeight() const { return 0; }

protected:
    virtual void renderContents(GuiGraphics& graphics) = 0;
    [[nodiscard]] virtual CursorType hoverCursor() const {
        return active ? CursorType::PointingHand : CursorType::NotAllowed;
    }

    int mouseX_ = 0;  // the mouse position passed to the current render()
    int mouseY_ = 0;

private:
    bool hovered_ = false;
};

// Standard 20px-tall button: nine-slice background sprite and a centred label.
class Button : public Widget {
public:
    Button(std::string message, int px, int py, int w, int h)
        : Widget(px, py, w, h), message_(std::move(message)) {}

    void setMessage(std::string message) { message_ = std::move(message); }
    [[nodiscard]] const std::string& message() const { return message_; }

protected:
    void renderContents(GuiGraphics& graphics) override;
    void drawBackground(GuiGraphics& graphics) const;
    void drawLabel(GuiGraphics& graphics) const;

    std::string message_;
};

// One tab of the console look's tabbed panels (Play Game's Load / Create / Join): the current one is joined to the
// panel under it, the others sit a little lower and darker.
class ConsoleTab : public Button {
public:
    ConsoleTab(std::string message, const Rect& r, const Rect& panel, bool current)
        : Button(std::move(message), r.x, r.y, r.width, r.height), panel_(panel), current_(current) {}
    [[nodiscard]] bool isCurrent() const { return current_; }

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    Rect panel_;
    bool current_;
};

// A button that is locked: it cannot be pressed and shows the padlock sprite. The wide body is the
// disabled button background, the left 20px is the padlock cell (`widget/locked_button_*`), and
// the label is centred in the space to its right.
class LockedButton : public Button {
public:
    LockedButton(std::string message, int px, int py, int w, int h) : Button(std::move(message), px, py, w, h) {
        active = false;  // hovering shows the "not allowed" cursor and clicks are ignored
    }

protected:
    void renderContents(GuiGraphics& graphics) override;
};

// Button with a sprite icon centred on top of the normal background.
class IconButton : public Button {
public:
    IconButton(std::string iconSprite, int iconW, int iconH, int px, int py, int size)
        : Button({}, px, py, size, size),
          icon_(std::move(iconSprite)),
          iconWidth_(iconW),
          iconHeight_(iconH) {}

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    std::string icon_;
    int iconWidth_;
    int iconHeight_;
};

// Borderless text that gets underlined while hovered (the copyright line).
class PlainTextButton : public Widget {
public:
    PlainTextButton(std::string message, int px, int py, int w, int h)
        : Widget(px, py, w, h), message_(std::move(message)) {}

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    std::string message_;
};

// Plain white text with a shadow, no background, not clickable (a screen title).
class LabelWidget : public Widget {
public:
    LabelWidget(std::string text, int px, int py, int w, int h, std::uint32_t rgb = 0xFFFFFFu)
        : Widget(px, py, w, h), text_(std::move(text)), rgb_(rgb & 0xFFFFFFu) {
        interactive = false;
    }

    bool mouseClicked(double, double, int) override { return false; }

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    std::string text_;
    std::uint32_t rgb_;
};

// A button that steps through a fixed list of values: click = next, shift+click = previous
// (CycleButton). The label is produced from the current index by `labelFor`.
class CycleButton : public Button {
public:
    CycleButton(int px, int py, int w, int h, int valueCount, int initialIndex,
                std::function<std::string(int index)> labelFor, std::function<bool()> shiftDown);

    // Called with the new index after every change.
    std::function<void(int index)> onChange;
    [[nodiscard]] int index() const { return index_; }
    [[nodiscard]] int valueCount() const { return count_; }

    // Replaces the number of values (the list behind the button changed) and the selected one,
    // refreshing the label. Does not call onChange.
    void setValues(int valueCount, int index);

    // With a single value there is nothing to cycle to: the button does nothing, not even click.
    [[nodiscard]] bool clicksOnPress() const override { return count_ > 1; }
    bool keyPressed(int key, int mods) override;
    // An on/off button (value 0 is on) with this caption is drawn in the console look as a tick box with it beside.
    std::string tickCaption;

protected:
    [[nodiscard]] CursorType hoverCursor() const override { return consoleStyle && tickCaption.empty() && count_ > 1 ? CursorType::ResizeHorizontal : Button::hoverCursor(); }
    void renderContents(GuiGraphics& graphics) override;

private:
    int count_;
    int index_;
    std::function<std::string(int)> labelFor_;
    std::function<bool()> shiftDown_;
};

// Single-line text input (EditBox): caret, backspace/delete, arrows/home/end, max length, and a
// grey hint shown while it is empty and unfocused.
class EditBox : public Widget {
public:
    EditBox(const Font& font, int px, int py, int w, int h, std::string hint, std::size_t maxLength = 32);

    std::function<void(const std::string& text)> onChange;
    bool bordered = true;  // false: no frame is drawn, and the text starts at the edge (the anvil's name box is on a picture of its own)
    [[nodiscard]] std::string text() const;
    [[nodiscard]] std::size_t caret() const { return selection_.cursor; }  // (in characters)
    void setText(const std::string& utf8);

    bool mouseClicked(double px, double py, int button) override;
    void mouseDragged(double px, double py) override;  // drags a selection
    bool mouseReleased(double px, double py, int button) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    [[nodiscard]] bool focusable() const override { return true; }
    [[nodiscard]] bool clicksOnPress() const override { return false; }  // typing is silent

protected:
    void renderContents(GuiGraphics& graphics) override;
    [[nodiscard]] CursorType hoverCursor() const override { return CursorType::Text; }

private:
    void changed();
    [[nodiscard]] int prefixWidth(std::size_t chars) const;
    [[nodiscard]] std::size_t positionAt(double px) const;  // the character boundary nearest to an x

    const Font& font_;
    std::string hint_;
    std::size_t maxLength_;
    std::u32string chars_;
    TextSelection selection_;  // the caret and what is selected
    bool dragging_ = false;
    int shift_ = 0;            // how far text longer than the box is moved left, so that the caret shows
};

// The console look's text box with its caption over it, a row of a list: pressing it opens the on-screen keyboard (ListScreen::makeField).
class FieldRow : public Widget {
public:
    FieldRow(const Font& font, std::string caption, const std::string& text, std::size_t maxLength, std::string hint = {})
        : Widget(0, 0, 100, 0), box(font, 0, 0, 100, 16, std::move(hint), maxLength), caption_(std::move(caption)) {
        box.setText(text);
        height = rowHeight();
    }
    [[nodiscard]] int rowHeight() const override;
    EditBox box;

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    std::string caption_;
};

// A tick box with its label to the right (Checkbox): a click toggles it. The 17x17 box is drawn from the
// widget/checkbox sprites; the widget is as wide as the box plus the label.
class CheckboxWidget : public Widget {
public:
    static constexpr int kBoxSize = 17;
    static constexpr int kLabelGap = 4;

    CheckboxWidget(std::string label, int px, int py, int labelWidth, bool checked)
        : Widget(px, py, kBoxSize + kLabelGap + labelWidth, kBoxSize), label_(std::move(label)), checked_(checked) {}

    // Called with the new state after every click.
    std::function<void(bool checked)> onChange;
    [[nodiscard]] bool checked() const { return checked_; }
    void setChecked(bool checked) { checked_ = checked; }

    bool mouseClicked(double px, double py, int button) override;

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    std::string label_;
    bool checked_;
};

// Horizontal slider with an 8px handle. The value runs 0..1 and the label is recomputed from it.
class SliderWidget : public Widget {
public:
    using LabelFunction = std::function<std::string(double value)>;

    SliderWidget(int px, int py, int w, int h, double initialValue, LabelFunction label);

    // Called whenever the value actually changes (also while dragging).
    std::function<void(double value)> onValueChanged;

    [[nodiscard]] double value() const { return value_; }
    [[nodiscard]] bool dragging() const { return dragging_; }
    void setValue(double value);  // clamps to 0..1
    // Sets the value and refreshes the label without calling onValueChanged (to re-sync a widget
    // after the option behind it was changed elsewhere).
    void syncValue(double value);

    bool mouseClicked(double px, double py, int button) override;
    bool mouseReleased(double px, double py, int button) override;
    void mouseDragged(double px, double py) override;
    // Left and right step the value (the console look's d-pad; the game's own sliders take the arrow keys when focused).
    bool keyPressed(int key, int mods) override;
    [[nodiscard]] bool clicksOnPress() const override { return false; }

protected:
    void renderContents(GuiGraphics& graphics) override;
    [[nodiscard]] CursorType hoverCursor() const override;

private:
    void setValueFromMouse(double px);

    double value_;
    bool dragging_ = false;
    LabelFunction labelFunction_;
    std::string message_;
};

}  // namespace falcon
