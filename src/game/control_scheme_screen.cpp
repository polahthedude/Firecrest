#include "falcon/game/control_scheme_screen.hpp"

#include "falcon/ui/widgets.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace falcon {

namespace {

// What a scheme needs and whether it is plugged in, or what happens without it.
std::string schemeStatus(ControlScheme scheme, const ControlSettings& c) {
    const ControlStatus& s = controlStatus;
    const bool inUse = scheme == c.scheme, noGyro = c.gyro && !s.motionPlus;  // (the MotionPlus is on, and seen, only for the scheme in use)
    switch (scheme) {
        case ControlScheme::Classic:
            return s.classic ? "Connected" : "Plug in a Classic Controller";
        case ControlScheme::Standard:
            if (!s.nunchuk) return "Plug a Nunchuk into the Wii Remote";
            if (inUse && noGyro) return "No Wii MotionPlus: using the sensor bar";
            return inUse && c.gyro && s.gyroLearning ? "Calibrating: hold the Wii Remote still" : "Connected";
        case ControlScheme::Active:
            if (!s.board) return s.nunchuk ? "No Balance Board: walk with the Nunchuk" : "Turn on the Wii Balance Board";
            if (!s.boardReady) return "Step on the board and stand still";
            if (inUse && noGyro) return "No Wii MotionPlus: using the sensor bar";
            return inUse && c.gyro && s.gyroLearning ? "Calibrating: hold the Wii Remote still" : "Connected: lean to walk";
    }
    return {};
}

const char* schemeNeeds(ControlScheme scheme) {
    static constexpr const char* kNeeds[kControlSchemeCount] = {"Classic Controller", "Wii Remote + Nunchuk", "Wii Remote + Balance Board"};
    return kNeeds[static_cast<std::size_t>(scheme)];
}

// A scheme to choose: its name with a mark when it is the one in use, what it is held with, and what is plugged in.
class SchemeRow : public Button {
public:
    SchemeRow(ControlScheme scheme, const ControlSettings& settings, const Rect& r)
        : Button(controlSchemeName(scheme), r.x, r.y, r.width, r.height), scheme_(scheme), settings_(settings) {}

protected:
    void renderContents(GuiGraphics& g) override {
        const bool inUse = settings_.scheme == scheme_;
        drawBackground(g);
        const int bx = x + 10, by = y + height / 2 - 6;
        g.fill(bx, by, bx + 12, by + 12, isHovered() ? 0xFFFFFF40u : 0xFF000000u);
        g.fill(bx + 1, by + 1, bx + 11, by + 11, 0xFF303030u);
        if (inUse) g.fill(bx + 3, by + 3, bx + 9, by + 9, 0xFF80FF20u);
        const std::uint32_t name = isHovered() ? 0xFFFFFF40u : 0xFFFFFFFFu;
        const std::string right = inUse ? "In Use" : schemeNeeds(scheme_);
        g.textIn(message_, static_cast<float>(x + 32), static_cast<float>(y + 6), width - 48 - g.textWidth(right), name, isHovered());
        g.text(right, static_cast<float>(x + width - 10 - g.textWidth(right)), static_cast<float>(y + 6), inUse ? 0xFF80FF20u : 0xFFD0D0D0u);
        g.textIn(schemeStatus(scheme_, settings_), static_cast<float>(x + 32), static_cast<float>(y + height - 15), width - 40, 0xFFD0D0D0u, isHovered());
    }

private:
    ControlScheme scheme_;
    const ControlSettings& settings_;
};

// An action and its button, or "..." while it waits for one.
class BindingRow : public Button {
public:
    BindingRow(std::string action, std::string glyph, bool classic, bool waiting, const Rect& r)
        : Button(std::move(action), r.x, r.y, r.width, r.height), glyph_(std::move(glyph)), classic_(classic), waiting_(waiting) {}

protected:
    void renderContents(GuiGraphics& g) override {
        drawBackground(g);
        const float ty = static_cast<float>(y + (height - 8) / 2);
        g.textIn(message_, static_cast<float>(x + 6), ty, width - 18 - (waiting_ ? g.textWidth("...") : padGlyphWidth(glyph_, classic_)), isHovered() ? 0xFFFFFF40u : 0xFFFFFFFFu, isHovered());
        if (waiting_) g.text("...", static_cast<float>(x + width - 6 - g.textWidth("...")), ty, 0xFFFFFF40u);
        else drawPadGlyph(g, glyph_, x + width - 5 - padGlyphWidth(glyph_, classic_), y + (height - 1) / 2, classic_);
    }

private:
    std::string glyph_;
    bool classic_, waiting_;
};

}  // namespace

Rect ControlSchemeScreen::frame() const {
    const int w = std::min(340, width_ - 4), top = tabbed() && !handheld ? 24 : 6;
    const int h = std::min(page_ == Page::Schemes ? 154 : handheld ? 228 : 190, height_ - top - 4);
    return {width_ / 2 - w / 2, tabbed() ? top : std::max(top, (height_ - h) / 2), w, h};
}

void ControlSchemeScreen::init() {
    const ControlSettings& c = services_.options.controls;
    shown_ = c.scheme, shownGyro_ = c.gyro;
    if (page_ == Page::Schemes) return initSchemes();
    if (page_ == Page::Settings) return initSettings();
    if (handheld) return initMapping();  // (one set of buttons: no tabs)
    std::vector<std::string> names;
    for (int i = 0; i < kControlSchemeCount; ++i) names.emplace_back(controlSchemeName(static_cast<ControlScheme>(i)));
    addConsoleTabs(frame(), names, static_cast<int>(viewed_), [this](int i) { viewed_ = static_cast<ControlScheme>(i), said_.clear(), relayout(); });
    if (page_ == Page::Mapping) return initMapping();
    const Rect f = frame();
    if (viewed_ != c.scheme)
        addButton(std::string("Use ") + controlSchemeName(viewed_), {f.x + f.width / 2 - 75, f.y + f.height - 28, 150, 20}, [this] { services_.options.controls.scheme = viewed_; });
}

void ControlSchemeScreen::initMapping() {
    ControlSettings& c = services_.options.controls;
    const Rect f = frame();
    const PadBindingList bindings = padBindings(viewed_, c);
    const int count = static_cast<int>(std::count_if(bindings.begin(), bindings.end(), [](const PadBinding& b) { return b.shown; })), rows = (count + 1) / 2, w = (f.width - 20) / 2;
    const int step = std::min(handheld ? 27 : 20, (f.height - 24 - (handheld ? 30 : 24)) / std::max(1, rows));  // (a 3DS's are for fingers)
    int i = 0;
    for (const PadBinding& b : bindings) {
        if (!b.shown) continue;
        const PadAction action = b.action;
        addWidget<BindingRow>(padActionName(action), padButtonGlyph(viewed_, {b.button, b.with}), viewed_ == ControlScheme::Classic, capture_ && waiting_ == action,
                              Rect{f.x + 8 + i / rows * (w + 4), f.y + 23 + i % rows * step, w, step - 2})
            .onPress = [this, action] {
            capture_.emplace();
            waiting_ = action, lastMillis_ = 0.0;
            padCaptureScheme = static_cast<int>(viewed_), padHeld = 0;
            relayout();
        };
        ++i;
    }
    const int tall = handheld ? 24 : 18;
    addButton("Reset These Buttons", {f.x + f.width / 2 - 75, f.y + f.height - tall - 5, 150, tall}, [this, &c] {
        c.buttons[static_cast<std::size_t>(viewed_)] = {};
        said_ = handheld ? "Every button is as it was" : "Back to the scheme's own buttons";
        relayout();
    });
}

void ControlSchemeScreen::takeButton(double millis) {
    const double dt = lastMillis_ > 0.0 ? std::clamp((millis - lastMillis_) / 1000.0, 0.0, 0.25) : 0.0;
    lastMillis_ = millis;
    const std::optional<PadButton> button = capture_->update(viewed_, padHeld, dt);
    if (!button && capture_->left() > 0.0) return;
    said_.clear();
    if (button) {
        const std::optional<PadAction> other = bindPad(services_.options.controls, viewed_, waiting_, *button);
        said_ = std::string(padActionName(waiting_)) + (other ? std::string(" swapped with ") + padActionName(*other) : " is now " + padButtonName(viewed_, *button));
    }
    capture_.reset();
    padCaptureScheme = -1;
    relayout();
}

void ControlSchemeScreen::initSchemes() {
    ControlSettings& c = services_.options.controls;
    const Rect f = frame();
    for (int i = 0; i < kControlSchemeCount; ++i) {
        const auto scheme = static_cast<ControlScheme>(i);
        addWidget<SchemeRow>(scheme, c, Rect{f.x + 8, f.y + 8 + i * 38, f.width - 16, 34}).onPress = [&c, scheme] { c.scheme = scheme; };
    }
    const int w = (f.width - 24) / 3, y = f.y + f.height - 28;
    const auto open = [this](Page page) { navigator_.push(std::make_unique<ControlSchemeScreen>(navigator_, services_, page)); };
    addButton("Buttons", {f.x + 8, y, w, 20}, [open] { open(Page::Buttons); });
    addButton("Mapping", {f.x + 12 + w, y, w, 20}, [open] { open(Page::Mapping); });
    addButton("Settings", {f.x + 16 + 2 * w, y, w, 20}, [open] { open(Page::Settings); });
}

// The scheme in use is where the pointer starts.
bool ControlSchemeScreen::focusFirst() {
    if (page_ != Page::Schemes) return Screen::focusFirst();
    const Rect f = frame();
    navigator_.pointAt(f.x + f.width / 2, f.y + 8 + static_cast<int>(shown_) * 38 + 17);
    return true;
}

void ControlSchemeScreen::initSettings() {
    ControlSettings& c = services_.options.controls;
    const Rect f = frame();
    const bool classic = c.scheme == ControlScheme::Classic, active = c.scheme == ControlScheme::Active;
    const int w = (f.width - 20) / 2;
    int placed = 0;
    const auto next = [&] {  // (two to a row, under the scheme's name and what is plugged in)
        const int i = placed++;
        return Rect{f.x + 8 + (i % 2) * (w + 4), f.y + 38 + i / 2 * 24, w, 20};
    };
    const auto percent = [](const char* name) {
        return [name](double v) { return std::string(name) + ": " + std::to_string(std::lround(v * 100.0)) + "%"; };
    };
    const auto choice = [&](bool on, const std::string& name, const char* yes, const char* no, std::function<void(bool)> change) {
        const Rect r = next();
        auto& button = addWidget<CycleButton>(
            r.x, r.y, r.width, r.height, 2, on ? 0 : 1, [name, yes, no](int i) { return name + ": " + (i == 0 ? yes : no); }, [] { return false; });
        button.onChange = [change = std::move(change)](int i) { change(i == 0); };
        return &button;
    };
    GameOptions& o = services_.options;
    addSlider(next(), o.mouseSensitivity, [](double v) { return "Look Speed: " + std::to_string(std::lround(v * 200.0)) + "%"; }, [&o](double v) { o.mouseSensitivity = v; });
    choice(o.invertYMouse, "Invert Look", "On", "Off", [&o](bool on) { o.invertYMouse = on; })->tickCaption = "Invert Look";
    if (!classic) {
        addSlider(next(), c.speaker, [](double v) { return v <= 0.0 ? std::string("Remote Speaker: Off") : "Remote Speaker: " + std::to_string(std::lround(v * 100.0)) + "%"; }, [&c](double v) { c.speaker = v; });
        choice(c.rumble, "Rumble", "On", "Off", [&c](bool on) { c.rumble = on; })->tickCaption = "Rumble";
        choice(!c.gyro, "Point With", "Sensor Bar", "Gyro", [&c](bool bar) { c.gyro = !bar; });
        if (c.gyro) {  // (the gyro's calibration: hold still to learn its resting offset, centre the pointer, its speed and which way is right)
            addSlider(next(), c.gyroSpeed, percent("Gyro Speed"), [&c](double v) { c.gyroSpeed = v; });
            choice(c.gyroMirror, "Mirror Gyro", "On", "Off", [&c](bool on) { c.gyroMirror = on; })->tickCaption = "Mirror Gyro";
            addButton("Calibrate Gyro", next(), [] { calibrateGyroRequested = true; });
            addButton("Recentre Pointer", next(), [] { recentreGyroRequested = true; });
        }
    }
    if (active) {
        addSlider(next(), c.lean, percent("Lean Sensitivity"), [&c](double v) { c.lean = v; });
        choice(c.hop, "Hop to Jump", "On", "Off", [&c](bool on) { c.hop = on; })->tickCaption = "Hop to Jump";
        addButton("Weigh Me Again", next(), [] { calibrateBoardRequested = true; });
    }
}

bool ControlSchemeScreen::keyPressed(int key, int mods) {
    if (capture_) return true;
    if (key == 258 && tabbed() && !handheld) {  // Tab (the console's tab button): the next scheme's buttons, with shift the ones before
        viewed_ = static_cast<ControlScheme>((static_cast<int>(viewed_) + ((mods & 1) != 0 ? kControlSchemeCount - 1 : 1)) % kControlSchemeCount);
        said_.clear();
        relayout();
        return true;
    }
    return Screen::keyPressed(key, mods);
}

void ControlSchemeScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    const ControlSettings& c = services_.options.controls;
    if (capture_) takeButton(time.millis);
    if (c.scheme != shown_ || c.gyro != shownGyro_) relayout();
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    const Rect f = frame();
    consolePanel(graphics, f.x, f.y, f.width, f.height);
    const auto centred = [&](const std::string& line, int y) { graphics.text(line, static_cast<float>(width_ / 2 - graphics.textWidth(line) / 2), static_cast<float>(y), 0xFF404040u, false); };
    if (page_ == Page::Buttons) {
        centred(std::string(schemeNeeds(viewed_)) + (viewed_ == c.scheme ? " (in use)" : ""), f.y + 9);
        drawButtons(graphics);
    } else if (page_ == Page::Mapping) {
        const bool missing = viewed_ == ControlScheme::Classic && !controlStatus.classic;
        centred(capture_ ? missing ? std::string("Plug in a Classic Controller")
                                   : std::string("Press a button for ") + padActionName(waiting_) + " (" + std::to_string(static_cast<int>(std::ceil(std::max(0.0, capture_->left())))) + ")"
                : !said_.empty() ? said_
                : handheld ? std::string("Choose an action, then press its button")
                                 : std::string(schemeNeeds(viewed_)) + (viewed_ == c.scheme ? " (in use)" : ""),
                f.y + 9);
    } else if (page_ == Page::Settings) {
        centred(std::string(controlSchemeName(c.scheme)) + ": " + schemeNeeds(c.scheme), f.y + 9);
        centred(schemeStatus(c.scheme, c), f.y + 22);
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

// The buttons: two columns, each the button and what it does.
void ControlSchemeScreen::drawButtons(GuiGraphics& graphics) {
    const Rect f = frame();
    int shown = 0;
    for (const PadBinding& b : padBindings(viewed_, services_.options.controls)) shown += b.shown;
    const int rows = (shown + 1) / 2;
    int i = 0;
    for (const PadBinding& b : padBindings(viewed_, services_.options.controls)) {
        if (!b.shown) continue;
        const std::string glyph = padButtonGlyph(viewed_, {b.button, b.with});
        const bool classic = viewed_ == ControlScheme::Classic;
        const int x = f.x + 12 + i / rows * (f.width / 2 - 4), y = f.y + 26 + i % rows * 16;
        const int room = std::max(17, padGlyphWidth(glyph, classic));  // (the names in line, unless it takes two buttons)
        drawPadGlyph(graphics, glyph, x + (room - padGlyphWidth(glyph, classic)) / 2, y + 5, classic, 0xFF404040u);
        graphics.text(padActionName(b.action), static_cast<float>(x + room + 5), static_cast<float>(y + 2), 0xFF404040u, false);
        ++i;
    }
}

}  // namespace falcon
