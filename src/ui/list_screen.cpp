#include "falcon/ui/list_screen.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/ui/console_layout.hpp"
#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

int javaRound(double v) { return static_cast<int>(std::floor(v + 0.5)); }

// A section title row: a text widget (padding 4) centred in a row of 18, plus 18 above it unless
// it is the first row.
class HeaderRow : public ScrollList::Entry {
public:
    HeaderRow(std::string text, int screenWidth, bool first)
        : Entry(secondScreen.roomy() ? 22 : consoleStyle ? (first ? 13 : 19) : first ? 18 : 36), text_(std::move(text)), screenWidth_(screenWidth), paddingTop_(first ? 0 : 18) {}

    void render(GuiGraphics& g, const Rect& r, int, int, const ScrollList::RowState& state) override {
        const int widgetWidth = g.textWidth(text_, true) + 8;
        const int widgetX = screenWidth_ / 2 - widgetWidth / 2;
        const int widgetY = r.y + 2 + paddingTop_;
        if (consoleStyle) return labelIn(g, text_, r.x, secondScreen.roomy() ? r.y + 12 : r.y + r.height - 7, r.width, 0xFF404040u, state.hovered, false);  // (on the light panel)
        g.text(text_, static_cast<float>(widgetX + 4), static_cast<float>(widgetY + 4), kWhite, true, true, true);
    }

private:
    std::string text_;
    int screenWidth_;
    int paddingTop_;
};

}  // namespace

ListScreenLayout computeListScreenLayout(int width, int height, int titleWidth) {
    using namespace metrics;
    ListScreenLayout l;
    l.title = {(width - titleWidth) / 2, javaRound((kHeaderHeight - kLineHeight) / 2.0), titleWidth, kLineHeight};
    l.list = {0, kHeaderHeight, width, height - kHeaderHeight - kFooterHeight};
    l.done = {layout::centeredX(width, kWideButtonWidth),
              height - kFooterHeight + (kFooterHeight - kButtonHeight) / 2, kWideButtonWidth, kButtonHeight};  // (33 - 20) / 2 truncates to 6
    return l;
}

// ---- ListRow ------------------------------------------------------------------------------

void ListRow::place(const Rect& r) {
    int index = 0;
    if (consoleStyle) {  // (one to a row, as wide as it)
        for (auto& child : children_) child->x = r.x, child->y = r.y, child->width = r.width;
        return;
    }
    for (auto& child : children_) {
        child->x = screenWidth_ / 2 - 155 + 160 * index;
        child->y = r.y + 2;
        ++index;
    }
}

void ListRow::render(GuiGraphics& graphics, const Rect& r, int mouseX, int mouseY, const ScrollList::RowState&) {
    place(r);
    for (auto& child : children_) child->render(graphics, mouseX, mouseY);
}

ScrollList::ClickOutcome ListRow::mouseClicked(const Rect& r, double px, double py, int button) {
    place(r);
    for (auto& child : children_) {
        const bool sound = child->clicksOnPress();  // (asked first: the click may close the screen, and the child with it)
        if (child->mouseClicked(px, py, button)) return {true, sound};
    }
    return {};
}

bool ListRow::mouseReleased(const Rect&, double px, double py, int button) {
    bool click = false;
    for (auto& child : children_) click = child->mouseReleased(px, py, button) || click;
    return click;
}

void ListRow::mouseDragged(const Rect&, double px, double py) {
    for (auto& child : children_) child->mouseDragged(px, py);
}

// ---- ListScreen ---------------------------------------------------------------------------

ListScreen::ListScreen(ScreenNavigator& navigator, std::string titleKey)
    : Screen(navigator), titleKey_(std::move(titleKey)) {}

void ListScreen::init() {
    if (consoleStyle) {  // LCE's option pages: one column on a panel under the logo, no title
        const Rect p = panelRect();
        list_ = &addWidget<ScrollList>(p.x, p.y + 6, p.width, p.height - 12, metrics::kRowHeight, p.width - 2 * ScrollList::kConsolePad,
                                       ScrollList::ScrollbarPlacement::RightOfRow, /*shrinkRowsWhenScrollable=*/false, /*selectable=*/false);
        addOptions();
        list_->setScrollAmount(scroll_);
        addAround();
        return;
    }
    const std::string title = text(titleKey_);
    const ListScreenLayout l = computeLayout(font().width(title));

    addLabel(title, l.title.x, l.title.y);
    list_ = &addWidget<ScrollList>(l.list.x, l.list.y, l.list.width, l.list.height, metrics::kRowHeight, kBigWidth,
                                   ScrollList::ScrollbarPlacement::RightOfRow,
                                   /*shrinkRowsWhenScrollable=*/false, /*selectable=*/false);
    addOptions();
    addFooter(l);
}

ListScreenLayout ListScreen::computeLayout(int titleWidth) const { return computeListScreenLayout(width_, height_, titleWidth); }

int ListScreen::rowsWidth() const { return list_->x * 2 + list_->width; }

void ListScreen::addFooter(const ListScreenLayout& l) {
    if (consoleStyle) return;  // (B goes back; the prompt row says so)
    addButton(text("gui.done"), l.done, [this] { onClose(); });
}

void ListScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    if (consoleStyle) {
        if (showsLogo()) ui().drawLogo(graphics, width_, height_);
        scroll_ = list_->scrollAmount();
        if (const Rect tip = tipRect(); tip.width > 0) {
            graphics.setTimeMillis(time.millis);
            for (auto& widget : widgets_) widget->render(graphics, mouseX, mouseY);
            return renderTip(graphics, tip, graphics.takeTooltip());
        }
    }
    Screen::render(graphics, mouseX, mouseY, time);
    const bool tabs = std::any_of(widgets_.begin(), widgets_.end(), [](const auto& widget) { return dynamic_cast<const ConsoleTab*>(widget.get()) != nullptr; });
    if (secondScreen.roomy() && !tabs) consoleTitle(graphics, text(titleKey_), width_);  // (its tabs are where the title would be)
}

Rect ListScreen::panelRect() const { return consolePage(width_, height_); }

void ListScreen::renderTip(GuiGraphics& graphics, const Rect& r, const std::string& tip) {
    consoleTip(graphics, r.x, r.y, r.width, r.height);
    if (tip != tipFor_) tipFor_ = tip, tipLines_ = tip.empty() ? std::vector<std::string>() : wrapText(font(), tip, r.width - 10);
    int y = r.y + 6;
    for (const std::string& line : tipLines_) {
        if (y + 9 > r.y + r.height - 3) break;
        graphics.text(line, static_cast<float>(r.x + 5), static_cast<float>(y), 0xFFFFFFFFu);
        y += 10;
    }
}

std::unique_ptr<FieldRow> ListScreen::makeField(std::string caption, std::string& value, std::size_t maxLength, std::function<void()> changed, std::string hint) {
    auto row = std::make_unique<FieldRow>(font(), std::move(caption), value, maxLength, std::move(hint));
    row->box.onChange = [&value, changed = std::move(changed)](const std::string& text) {
        value = text;
        if (changed) changed();
    };
    row->onPress = [this, box = &row->box] { navigator_.push(std::make_unique<KeyboardScreen>(navigator_, *box)); };
    return row;
}

void ListScreen::addBig(std::unique_ptr<Widget> widget) {
    auto& row = list_->addEntry<ListRow>(rowsWidth());
    if (consoleStyle) {  // LCE packs its pages closer than the PC game: 13-unit ticks, 16-unit bars, 18-unit buttons
        const auto* cycle = dynamic_cast<const CycleButton*>(widget.get());
        const bool tick = cycle != nullptr && !cycle->tickCaption.empty();
        const bool bar = dynamic_cast<const SliderWidget*>(widget.get()) != nullptr || (cycle != nullptr && cycle->valueCount() > 1);
        const bool roomy = secondScreen.roomy();
        const int own = widget->rowHeight();
        widget->height = own > 0 ? own : roomy ? 28 : tick ? 15 : bar ? 16 : 18;
        row.height = widget->height + (tick && !roomy ? 0 : 3);
    }
    row.add(std::move(widget));
}

void ListScreen::addPair(std::unique_ptr<Widget> left, std::unique_ptr<Widget> right) {
    if (consoleStyle) {  // LCE's option pages: one column, every option the full width
        for (auto* w : {&left, &right}) {
            if (*w == nullptr) continue;
            addBig(std::move(*w));
        }
        return;
    }
    auto& row = list_->addEntry<ListRow>(rowsWidth());
    row.add(std::move(left));
    if (right) row.add(std::move(right));
}

void ListScreen::addHeader(const std::string& headerText) {
    list_->addEntry<HeaderRow>(headerText, rowsWidth(), list_->entryCount() == 0);
}

std::string ListScreen::optionLabel(const std::string& captionKey, const std::string& value) const {
    return formatLanguageString(text("options.generic_value"), {text(captionKey), value});
}

std::function<bool()> ListScreen::shiftDown() const {
    return [this] { return navigator_.isShiftDown(); };
}

std::unique_ptr<CycleButton> ListScreen::makeToggle(const std::string& captionKey, bool initial, int width,
                                                    std::function<void(bool)> onChange) {
    auto button = std::make_unique<CycleButton>(
        0, 0, width, kWidgetHeight, 2, initial ? 0 : 1,
        [this, captionKey](int i) { return optionLabel(captionKey, text(i == 0 ? "options.on" : "options.off")); },
        shiftDown());
    button->tickCaption = text(captionKey);
    button->onChange = [onChange = std::move(onChange)](int i) {
        if (onChange) onChange(i == 0);
    };
    return button;
}

std::unique_ptr<CycleButton> ListScreen::makeChoice(const std::string& captionKey, std::vector<std::string> valueKeys,
                                                    int current, int width, std::function<void(int)> onChange) {
    const int count = static_cast<int>(valueKeys.size());
    auto button = std::make_unique<CycleButton>(
        0, 0, width, kWidgetHeight, count, current,
        [this, captionKey, valueKeys = std::move(valueKeys)](int i) {
            return optionLabel(captionKey, text(valueKeys[static_cast<std::size_t>(i)]));
        },
        shiftDown());
    button->onChange = std::move(onChange);
    return button;
}

std::unique_ptr<SliderWidget> ListScreen::makeSlider(double initial, int width, std::function<std::string(double)> label,
                                                     std::function<void(double)> onChange) {
    auto slider = std::make_unique<SliderWidget>(0, 0, width, kWidgetHeight, initial, std::move(label));
    slider->onValueChanged = std::move(onChange);
    return slider;
}

double ListScreen::intToSlider(int min, int max, int v) {
    if (v <= min) return 0.0;
    if (v >= max) return 1.0;
    return (static_cast<double>(v) + 0.5 - min) / static_cast<double>(max + 1 - min);
}

std::unique_ptr<SliderWidget> ListScreen::makeIntSlider(int min, int max, int current, int width,
                                                        std::function<std::string(int)> label,
                                                        std::function<void(int)> onChange) {
    // OptionInstance.IntRange: toSliderValue / fromSliderValue.
    const auto fromSlider = [min, max](double s) {
        const double clamped = std::min(s, 0.99999);
        return std::min(max, min + static_cast<int>(std::floor(clamped * static_cast<double>(max + 1 - min))));
    };
    return makeSlider(
        intToSlider(min, max, current), width,
        [label = std::move(label), fromSlider](double s) { return label(fromSlider(s)); },
        [onChange = std::move(onChange), fromSlider](double s) {
            if (onChange) onChange(fromSlider(s));
        });
}

std::string ListScreen::percentLabel(const std::string& captionKey, double value) const {
    return formatLanguageString(text("options.percent_value"),
                                {text(captionKey), std::to_string(static_cast<int>(value * 100.0))});
}

std::string ListScreen::percentOrOffLabel(const std::string& captionKey, double value) const {
    return value == 0.0 ? optionLabel(captionKey, text("options.off")) : percentLabel(captionKey, value);
}

std::string ListScreen::pixelLabel(const std::string& captionKey, int pixels) const {
    return formatLanguageString(text("options.pixel_value"), {text(captionKey), std::to_string(pixels)});
}

std::string ListScreen::numberOrOffLabel(const std::string& captionKey, int value) const {
    return optionLabel(captionKey, value == 0 ? text("options.off") : std::to_string(value));
}

std::unique_ptr<Button> ListScreen::makeLink(const std::string& labelKey, int width,
                                             std::function<std::unique_ptr<Screen>()> open) {
    auto button = std::make_unique<Button>(text(labelKey), 0, 0, width, kWidgetHeight);
    button->onPress = [this, open = std::move(open)] {
        if (auto screen = open()) navigator_.push(std::move(screen));  // a link without a screen yet does nothing
    };
    return button;
}

}  // namespace falcon
