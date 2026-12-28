#include "falcon/ui/screen.hpp"

#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/ui/scroll_list.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

void Screen::resize(int width, int height) {
    width_ = width;
    fullHeight_ = height;
    height_ = consoleStyle && *prompts() != '\0' ? height - kConsolePromptRow : height;  // (the console look's prompt row is under every screen)
    widgets_.clear();
    init();
}

void Screen::setFocus(Widget* widget) {
    for (auto& w : widgets_) w->focused = (w.get() == widget);
}

void Screen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    graphics.setTimeMillis(time.millis);
    for (auto& widget : widgets_) widget->render(graphics, mouseX, mouseY);
    graphics.renderTooltip();  // a hovered widget's tooltip goes on top of everything
}

void Screen::renderBeneath(GuiGraphics& graphics, const FrameTime& time, std::uint32_t shade) {
    Screen* under = navigator_.beneath(*this);
    if (under == nullptr || under->width_ != width_ || under->fullHeight_ != fullHeight_ || under->staysOnFirst() != staysOnFirst()) {
        ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
        return;
    }
    under->render(graphics, -10000, -10000, time);
    if (shade != 0) graphics.renderer().flush(), graphics.fillScreen(shade);
}

bool Screen::mouseClicked(double x, double y, int button) {
    // Topmost widget first.
    for (auto it = widgets_.rbegin(); it != widgets_.rend(); ++it) {
        Widget& widget = **it;
        const bool sound = widget.clicksOnPress();
        const std::shared_ptr<bool> alive = alive_;
        ScreenNavigator& navigator = navigator_;  // (outlives its screens)
        clicking_ = true;
        const bool clicked = widget.mouseClicked(x, y, button);
        if (!*alive) {  // (its action closed this screen: the widget and this are gone)
            if (sound) navigator.playButtonClick();
            return true;
        }
        clicking_ = false;
        if (!clicked) continue;
        if (relayoutLater_) {  // (its action asked for new widgets: built now, and the old widget is not touched again)
            relayoutLater_ = false;
            relayout();
            if (sound) navigator.playButtonClick();
            return true;
        }
        setFocus(widget.focusable() ? &widget : nullptr);
        if (auto* box = dynamic_cast<EditBox*>(&widget); box != nullptr && consoleStyle && dynamic_cast<KeyboardScreen*>(this) == nullptr) {
            navigator_.push(std::make_unique<KeyboardScreen>(navigator_, *box));  // (A on a text box: the on-screen keyboard)
        }
        if (widget.clicksOnPress()) navigator_.playButtonClick();
        return true;
    }
    setFocus(nullptr);  // a click on empty space drops keyboard focus
    return false;
}

void Screen::mouseReleased(double x, double y, int button) {
    for (auto& widget : widgets_) {
        if (widget->mouseReleased(x, y, button)) navigator_.playButtonClick();
    }
}

void Screen::mouseDragged(double x, double y) {
    for (auto& widget : widgets_) widget->mouseDragged(x, y);
}

bool Screen::mouseScrolled(double x, double y, double dy) {
    for (auto it = widgets_.rbegin(); it != widgets_.rend(); ++it) {
        if ((*it)->mouseScrolled(x, y, dy)) return true;
    }
    return false;
}

bool Screen::keyPressed(int key, int mods) {
    for (auto& widget : widgets_) {
        if (consoleStyle && key >= 262 && key <= 265 && dynamic_cast<EditBox*>(widget.get()) != nullptr) continue;  // (the d-pad moves on)
        if (widget->focused && widget->keyPressed(key, mods)) return true;
    }
    return consoleStyle && moveFocus(key, mods);
}

bool Screen::focusFirst() {
    std::vector<NavTarget> targets;
    for (auto& widget : widgets_) widget->navTargets(targets);
    addNavTargets(targets);
    if (targets.empty()) return false;
    auto first = std::find_if(targets.begin(), targets.end(), [](const NavTarget& t) { return dynamic_cast<ConsoleTab*>(t.widget) == nullptr; });
    const Rect& r = (first != targets.end() ? *first : targets.front()).rect;  // (the first thing under the tabs)
    navigator_.pointAt(r.x + r.width / 2.0, r.y + r.height / 2.0);
    return true;
}

int Screen::pointedTarget() {
    std::vector<NavTarget> targets;
    for (auto& widget : widgets_) widget->navTargets(targets);
    addNavTargets(targets);
    double px = 0.0, py = 0.0;
    navigator_.pointerPosition(px, py);
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const Rect& r = targets[i].rect;
        if (px >= r.x && py >= r.y && px < r.x + r.width && py < r.y + r.height) return static_cast<int>(i);
    }
    return -1;
}

void Screen::pointAtTarget(int index) {
    std::vector<NavTarget> targets;
    for (auto& widget : widgets_) widget->navTargets(targets);
    addNavTargets(targets);
    if (index < 0 || index >= static_cast<int>(targets.size())) return;
    const Rect& r = targets[static_cast<std::size_t>(index)].rect;
    navigator_.pointAt(r.x + r.width / 2.0, r.y + r.height / 2.0);
}

std::optional<std::pair<double, double>> Screen::settlesOn(double x, double y) {
    constexpr double kReach = 8.0;
    constexpr int kSmall = 40;  // (on a wide one the pointer stays where it is)
    std::vector<NavTarget> targets;
    for (auto& widget : widgets_) widget->navTargets(targets);
    addNavTargets(targets);
    std::optional<std::pair<double, double>> best;
    double nearest = kReach * kReach;
    for (const NavTarget& t : targets) {
        const Rect& r = t.rect;
        const double dx = std::max({r.x - x, x - (r.x + r.width), 0.0}), dy = std::max({r.y - y, y - (r.y + r.height), 0.0});
        const double away = dx * dx + dy * dy;
        if (r.width > kSmall && away == 0.0) return std::nullopt;
        if (r.width > kSmall || away >= nearest) continue;
        nearest = away, best = {r.x + r.width / 2.0, r.y + r.height / 2.0};
    }
    return best;
}

std::string Screen::navReport() {
    const auto collect = [this] {
        std::vector<NavTarget> targets;
        for (auto& widget : widgets_) widget->navTargets(targets);
        addNavTargets(targets);
        return targets;
    };
    double px = 0.0, py = 0.0;
    navigator_.pointerPosition(px, py);
    const std::size_t count = collect().size();
    std::vector<bool> seen(count, false);
    std::vector<int> open;
    const auto visit = [&](int at) {
        if (at >= 0 && at < static_cast<int>(count) && !seen[static_cast<std::size_t>(at)]) seen[static_cast<std::size_t>(at)] = true, open.push_back(at);
    };
    focusFirst();
    visit(pointedTarget());
    while (!open.empty()) {
        const int at = open.back();
        open.pop_back();
        for (const int key : {265, 264, 263, 262}) {
            const auto now = collect();
            if (at >= static_cast<int>(now.size())) break;
            if (const NavTarget& t = now[static_cast<std::size_t>(at)]; t.list != nullptr) t.list->scrollToEntry(t.entry);
            pointAtTarget(at);
            (void)keyPressed(key, 0);
            visit(pointedTarget());
        }
    }
    std::string missed;
    const auto now = collect();
    for (std::size_t i = 0; i < std::min(count, now.size()); ++i) {
        const Rect& r = now[i].rect;
        if (!seen[i]) missed += " " + std::to_string(r.x) + "," + std::to_string(r.y) + " " + std::to_string(r.width) + "x" + std::to_string(r.height);
    }
    navigator_.pointAt(px, py);
    return std::to_string(count) + " things to reach" + (missed.empty() ? "" : ", NOT REACHED:" + missed);
}

bool Screen::moveFocus(int key, int mods) {
    constexpr int kEnter = 257, kRight = 262, kLeft = 263, kDown = 264, kUp = 265;
    if (key == kEnter) {  // a click where the pointer is (the keyboard's A)
        double px = 0.0, py = 0.0;
        navigator_.pointerPosition(px, py);
        mouseClicked(px, py, 0);
        mouseReleased(px, py, 0);
        return true;
    }
    if (key == 258) {  // Tab (the console's bumpers): the next of the screen's tabs, with shift the one before
        std::vector<ConsoleTab*> tabs;
        int now = -1;
        for (auto& widget : widgets_) {
            if (auto* tab = dynamic_cast<ConsoleTab*>(widget.get()); tab != nullptr) {
                if (tab->isCurrent()) now = static_cast<int>(tabs.size());
                tabs.push_back(tab);
            }
        }
        if (now < 0 || tabs.size() < 2) return false;
        const int n = static_cast<int>(tabs.size());
        const auto open = tabs[static_cast<std::size_t>((now + ((mods & 1) != 0 ? n - 1 : 1)) % n)]->onPress;  // (a copy: opening it may lay the screen out anew)
        if (!open) return false;
        navigator_.playButtonClick();
        open();
        return true;
    }
    if (key < kRight || key > kUp) return false;
    const int dx = key == kRight ? 1 : key == kLeft ? -1 : 0, dy = key == kDown ? 1 : key == kUp ? -1 : 0;
    std::vector<NavTarget> targets;
    for (auto& widget : widgets_) widget->navTargets(targets);
    addNavTargets(targets);
    double px = 0.0, py = 0.0;
    navigator_.pointerPosition(px, py);
    const NavTarget* at = nullptr;
    for (const NavTarget& t : targets) {
        if (px >= t.rect.x && py >= t.rect.y && px < t.rect.x + t.rect.width && py < t.rect.y + t.rect.height) at = &t;
    }
    if (at != nullptr && at->widget != nullptr && at->widget->keyPressed(key, mods)) return true;  // (a slider's left and right)
    const double ox = at != nullptr ? at->rect.x + at->rect.width / 2.0 : px, oy = at != nullptr ? at->rect.y + at->rect.height / 2.0 : py;
    // The nearest that way, what is in line counting for more: along + 2 x across, between centres.
    const NavTarget* best = nullptr;
    double bestScore = 1e18;
    for (const NavTarget& t : targets) {
        const double cx = t.rect.x + t.rect.width / 2.0, cy = t.rect.y + t.rect.height / 2.0;
        const double along = (cx - ox) * dx + (cy - oy) * dy, across = std::abs(dx != 0 ? cy - oy : cx - ox);
        if (along < 1.0 || &t == at) continue;
        if (dx != 0 ? t.rect.x <= ox && t.rect.x + t.rect.width > ox : t.rect.y <= oy && t.rect.y + t.rect.height > oy) continue;  // (a wide row under a tab is not beside it)
        if (const double score = along + 2.0 * across; score < bestScore) bestScore = score, best = &t;
    }
    if (best == nullptr && at != nullptr && dy != 0 && !alwaysShowsPointer()) {  // (past the last one of a menu: round to its other end)
        bestScore = 0.0;
        for (const NavTarget& t : targets) {
            const double cx = t.rect.x + t.rect.width / 2.0, cy = t.rect.y + t.rect.height / 2.0;
            const double back = (oy - cy) * dy;
            if (back >= 1.0 && back - 2.0 * std::abs(cx - ox) > bestScore) bestScore = back - 2.0 * std::abs(cx - ox), best = &t;
        }
    }
    if (best == nullptr && at == nullptr && !targets.empty()) best = &targets[0];  // (the pointer over nothing, nothing that way: the first)
    if (best == nullptr) return false;
    Rect r = best->rect;
    if (best->list != nullptr) {  // a row out of sight: scroll it in, and it moves by as much
        const int before = best->list->entryRect(static_cast<std::size_t>(best->entry)).y;
        best->list->scrollToEntry(best->entry);
        r.y += best->list->entryRect(static_cast<std::size_t>(best->entry)).y - before;
    }
    navigator_.pointAt(r.x + r.width / 2.0, r.y + r.height / 2.0);
    navigator_.playMenuSound("falcon:ui.focus");  // ponytail: the d-pad's moves only, not what a Remote points at (that needs every target looked at each frame)
    return true;
}

void Screen::charTyped(unsigned int codePoint) {
    for (auto& widget : widgets_) {
        if (widget->focused) widget->charTyped(codePoint);
    }
}

void Screen::addConsoleTabs(const Rect& frame, const std::vector<std::string>& labels, int current,
                            std::function<void(int)> open) {
    const int n = static_cast<int>(labels.size());
    for (int i = 0; i < n; ++i) {
        auto& tab = addWidget<ConsoleTab>(labels[static_cast<std::size_t>(i)], consoleTabRect(frame, n, i, secondScreen.roomy() ? std::min(30, frame.y) : 18), frame, i == current);
        if (i != current) tab.onPress = [open, i] { open(i); };
    }
}

Button& Screen::addButton(const std::string& label, const Rect& rect, std::function<void()> onPress) {
    Button& button = addWidget<Button>(label, rect.x, rect.y, rect.width, rect.height);
    button.onPress = std::move(onPress);
    return button;
}

IconButton& Screen::addIconButton(const std::string& sprite, int iconSize, const Rect& rect,
                                  std::function<void()> onPress) {
    IconButton& button = addWidget<IconButton>(sprite, iconSize, iconSize, rect.x, rect.y, rect.width);
    button.onPress = std::move(onPress);
    return button;
}

LockedButton& Screen::addLockedButton(const std::string& label, const Rect& rect) {
    return addWidget<LockedButton>(label, rect.x, rect.y, rect.width, rect.height);
}

LabelWidget& Screen::addLabel(const std::string& label, int x, int y, std::uint32_t rgb) {
    return addWidget<LabelWidget>(label, x, y, font().width(label), Font::kLineHeight, rgb);
}

LabelWidget& Screen::addCenteredLabel(const std::string& label, int centerX, int y, std::uint32_t rgb) {
    return addLabel(label, centerX - font().width(label) / 2, y, rgb);
}

CheckboxWidget& Screen::addCheckbox(const std::string& label, int x, int y, bool checked, std::function<void(bool)> onChange) {
    auto& box = addWidget<CheckboxWidget>(label, x, y, font().width(label), checked);
    box.onChange = std::move(onChange);
    return box;
}

EditBox& Screen::addEditBox(const Rect& rect, const std::string& hint, std::size_t maxLength) {
    return addWidget<EditBox>(font(), rect.x, rect.y, rect.width, rect.height, hint, maxLength);
}

SliderWidget& Screen::addSlider(const Rect& rect, double initial, std::function<std::string(double)> label,
                                std::function<void(double)> onChange) {
    SliderWidget& slider = addWidget<SliderWidget>(rect.x, rect.y, rect.width, rect.height, initial, std::move(label));
    slider.onValueChanged = std::move(onChange);
    return slider;
}

}  // namespace falcon
