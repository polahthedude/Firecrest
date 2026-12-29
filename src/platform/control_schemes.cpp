#include "falcon/platform/control_schemes.hpp"

#include "falcon/audio/ogg.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <span>
#include <utility>

namespace falcon {
namespace {

using enum PadAction;

constexpr PadBinding kClassic[] = {
    {pad::kClassicZR, 0, Attack},
    {pad::kClassicZL, 0, Use},
    {pad::kClassicR, 0, HotbarRight},
    {pad::kClassicL, 0, HotbarLeft},
    {pad::kClassicA, 0, Jump},
    {pad::kClassicB, 0, SneakToggle},
    {pad::kClassicX, 0, Inventory},
    {pad::kClassicY, 0, Crafting},
    // (LCE sneaks and changes the camera with the sticks' clicks, which a Classic Controller's sticks do not have)
    {pad::kClassicDown, 0, Drop},
    {pad::kClassicUp, 0, Camera},
    {pad::kClassicPlus, 0, Pause},
    {pad::kClassicMinus, 0, Players},
    // The Remote it is plugged into: enough to reach the Controls menu with nothing plugged in.
    {pad::kPlus, 0, Pause, false},
};

// The 3DS: its L and R lie under the forefingers and are pressed all day, where a Classic Controller has ZL and ZR: they mine and place, and the
// small ZL and ZR inside of them choose the item (Ty, 2026-12-25).
constexpr PadBinding kHandheld[] = {
    {pad::kClassicR, 0, Attack},
    {pad::kClassicL, 0, Use},
    {pad::kClassicZR, 0, HotbarRight},
    {pad::kClassicZL, 0, HotbarLeft},
    {pad::kClassicA, 0, Jump},
    {pad::kClassicB, 0, SneakToggle},
    {pad::kClassicX, 0, Inventory},
    {pad::kClassicY, 0, Crafting},
    {pad::kClassicDown, 0, Drop},
    {pad::kClassicUp, 0, Camera},
    {pad::kClassicPlus, 0, Pause},
    {pad::kClassicMinus, 0, Players},
};

constexpr PadBinding kStandard[] = {
    {pad::kB, 0, Attack},
    {pad::kZ, 0, Use},
    {pad::kA, 0, Jump},
    {pad::kC, 0, Sneak},
    {pad::kLeft, 0, HotbarLeft},
    {pad::kRight, 0, HotbarRight},
    {pad::kUp, 0, Inventory},
    {pad::kDown, 0, Drop},
    {pad::k1, 0, Camera},
    {pad::k2, 0, Crafting},
    {pad::kPlus, 0, Pause},
    {pad::kMinus, 0, Players},
    {pad::kA, pad::kMinus, Recentre},
};

// Without a Nunchuk the Remote has two buttons too few: dropping and the camera go behind -, and a jump button stays (swimming up and
// flying need it held, which no one can do by hopping). A Nunchuk gives sneak and jump a button each, and its stick walks too.
constexpr PadBinding kActive[] = {
    {pad::kB, 0, Attack},
    {pad::kA, 0, Use},
    {pad::kDown, 0, Jump},
    {pad::k1, 0, SneakToggle},
    {pad::kLeft, 0, HotbarLeft},
    {pad::kRight, 0, HotbarRight},
    {pad::kUp, 0, Inventory},
    {pad::k2, 0, Crafting},
    {pad::kPlus, 0, Pause},
    {pad::kMinus, 0, Players},
    {pad::kDown, pad::kMinus, Drop},
    {pad::kUp, pad::kMinus, Camera},
    {pad::kA, pad::kMinus, Recentre},
    {pad::kZ, 0, Jump, false},
    {pad::kC, 0, Sneak, false},
};

// (%s, %u, %a, %j, %d, %c, %i, %v, %p and %m: the button for sneaking, using, mining, jumping, dropping, crafting, the inventory, the camera, the players, the pause)
constexpr const char* kClassicTips[] = {
    "Push the left stick forward twice to sprint.",
    "Tap %s to sneak, and again to stand up.",
    "%u uses the item in your hand, %a mines.",
    "Press %c to craft from what you carry.",
    "Press %v to change the camera view.",
};
constexpr const char* kHandheldTips[] = {
    "Push the Circle Pad forward twice to sprint.",
    "Tap %s to sneak, and again to stand up.",
    "%u uses the item in your hand, %a mines.",
    "Press %c to craft from what you carry.",
    "Press %v to change the camera view.",
    "Tap a slot on the lower screen to hold that item.",
    "Every button can be changed: Options, Controls, Button Mapping.",
};
constexpr const char* kStandardTips[] = {
    "Point near the edge of the screen to turn.",
    "Push the Nunchuk stick all the way forward to sprint.",
    "%s sneaks, %u uses the item in your hand.",
    "Press %v to change the camera view.",
    "Press %p to see who is playing.",
    "Press %m to pause the game.",
    "Press %c to craft from what you carry.",
};
constexpr const char* kActiveTips[] = {
    "Stand still on the Balance Board for a moment when you step on.",
    "Lean to walk. Lean further forward to sprint.",
    "Hop on the board to jump. Hold %j to swim up.",
    "Tap %s to sneak, and again to stand up.",
    "Press %d to drop an item.",
    "A Nunchuk works beside the board: its stick walks too.",
};

}  // namespace

const char* controlSchemeName(ControlScheme scheme) {
    static constexpr const char* kNames[kControlSchemeCount] = {"Classic", "Standard", "Active"};
    return kNames[static_cast<std::size_t>(scheme)];
}

const char* padActionName(PadAction action) {
    switch (action) {
        case Jump: return "Jump";
        case Sneak: case SneakToggle: return "Sneak";
        case Attack: return "Mine, Attack";
        case Use: return "Use, Place";
        case HotbarLeft: return "Previous Item";
        case HotbarRight: return "Next Item";
        case Inventory: return "Inventory";
        case Crafting: return "Crafting";
        case Drop: return "Drop";
        case Camera: return "Camera";
        case Pause: return "Pause";
        case Players: return "Players";
        case Recentre: return "Recentre";
    }
    return "";
}

namespace {

std::span<const PadBinding> ownBindings(ControlScheme scheme) {
    switch (scheme) {
        case ControlScheme::Classic: return handheld ? std::span<const PadBinding>(kHandheld) : kClassic;
        case ControlScheme::Active: return kActive;
        case ControlScheme::Standard: break;
    }
    return kStandard;
}

constexpr std::uint32_t minusOf(ControlScheme scheme) { return scheme == ControlScheme::Classic ? pad::kClassicMinus : pad::kMinus; }

const char* oneButtonName(ControlScheme scheme, std::uint32_t button) {
    static constexpr std::pair<std::uint32_t, const char*> kClassicNames[] = {
        {pad::kClassicA, "A"}, {pad::kClassicB, "B"}, {pad::kClassicX, "X"}, {pad::kClassicY, "Y"}, {pad::kClassicL, "L"}, {pad::kClassicR, "R"}, {pad::kClassicZL, "ZL"}, {pad::kClassicZR, "ZR"},
        {pad::kClassicUp, "Up"}, {pad::kClassicDown, "Down"}, {pad::kClassicLeft, "Left"}, {pad::kClassicRight, "Right"}, {pad::kClassicPlus, "+"}, {pad::kClassicMinus, "-"}};
    static constexpr std::pair<std::uint32_t, const char*> kRemoteNames[] = {
        {pad::kA, "A"}, {pad::kB, "B"}, {pad::k1, "1"}, {pad::k2, "2"}, {pad::kUp, "Up"}, {pad::kDown, "Down"}, {pad::kLeft, "Left"}, {pad::kRight, "Right"}, {pad::kPlus, "+"}, {pad::kMinus, "-"},
        {pad::kC, "C"}, {pad::kZ, "Z"}};
    const std::span<const std::pair<std::uint32_t, const char*>> names = scheme == ControlScheme::Classic ? std::span<const std::pair<std::uint32_t, const char*>>(kClassicNames) : kRemoteNames;
    if (handheld && button == pad::kClassicPlus) return "START";
    if (handheld && button == pad::kClassicMinus) return "SELECT";
    for (const auto& [bit, name] : names)
        if (bit == button) return name;
    return "";
}

}  // namespace

PadBindingList padBindings(ControlScheme scheme, const ControlSettings& settings) {
    PadBindingList out;
    const auto& changed = settings.buttons[static_cast<std::size_t>(scheme)];
    for (PadBinding b : ownBindings(scheme)) {
        if (!b.shown) continue;
        if (const PadButton& c = changed[static_cast<std::size_t>(b.action)]; c.button != 0) b.button = c.button, b.with = c.with;
        out.rows[out.count++] = b;
    }
    const std::size_t shown = out.count;
    for (const PadBinding& b : ownBindings(scheme)) {
        if (!b.shown && std::none_of(out.begin(), out.begin() + shown, [&](const PadBinding& other) { return other.button == b.button; })) out.rows[out.count++] = b;
    }
    return out;
}

std::string padButtonName(ControlScheme scheme, PadButton button) {
    const std::string name = oneButtonName(scheme, button.button);
    if (name.empty() || button.with == 0) return name;
    const std::string with = oneButtonName(scheme, button.with);
    return with.empty() ? std::string() : with + " and " + name;
}

std::string padButtonGlyph(ControlScheme scheme, PadButton button) {
    std::string name = padButtonName(scheme, button);
    if (const std::size_t at = name.find(" and "); at != std::string::npos) name.replace(at, 5, "&");
    return name;
}

std::optional<PadAction> bindPad(ControlSettings& settings, ControlScheme scheme, PadAction action, PadButton button) {
    auto& changed = settings.buttons[static_cast<std::size_t>(scheme)];
    const PadBindingList now = padBindings(scheme, settings);
    PadButton old;
    for (const PadBinding& b : now)
        if (b.shown && b.action == action) old = {b.button, b.with};
    if (old.button == 0 || padButtonName(scheme, button).empty()) return std::nullopt;
    const auto give = [&](PadAction to, PadButton what) {
        for (const PadBinding& b : ownBindings(scheme))
            if (b.shown && b.action == to) changed[static_cast<std::size_t>(to)] = PadButton{b.button, b.with} == what ? PadButton{} : what;
    };
    std::optional<PadAction> other;
    for (const PadBinding& b : now)
        if (b.shown && b.action != action && PadButton{b.button, b.with} == button) other = b.action;
    if (other) give(*other, old);
    give(action, button);
    return other;
}

std::string padMapText(const ControlSettings& settings, ControlScheme scheme) {
    std::string out;
    const auto& changed = settings.buttons[static_cast<std::size_t>(scheme)];
    for (std::size_t i = 0; i < changed.size(); ++i)
        if (changed[i].button != 0) out += (out.empty() ? "" : ",") + std::to_string(i) + "/" + std::to_string(changed[i].button) + "/" + std::to_string(changed[i].with);
    return out;
}

void readPadMap(ControlSettings& settings, ControlScheme scheme, const std::string& text) {
    auto& changed = settings.buttons[static_cast<std::size_t>(scheme)];
    changed = {};
    for (std::size_t at = 0; at < text.size();) {
        unsigned action = 0, button = 0, with = 0;
        if (std::sscanf(text.c_str() + at, "%u/%u/%u", &action, &button, &with) == 3 && action < changed.size() && !padButtonName(scheme, {button, with}).empty()) changed[action] = {button, with};
        const std::size_t comma = text.find(',', at);
        at = comma == std::string::npos ? text.size() : comma + 1;
    }
    // (two actions on one button: a file changed by hand, or a scheme whose own buttons moved since)
    const PadBindingList now = padBindings(scheme, settings);
    for (const PadBinding& a : now)
        for (const PadBinding& b : now)
            if (&a != &b && a.button == b.button && a.with == b.with) changed = {};
}

std::optional<PadButton> PadCapture::update(ControlScheme scheme, std::uint32_t held, double dt) {
    time_ += dt;
    if (free_ < 0.15) {  // (the button that chose the row is still down)
        free_ = held == 0 ? free_ + std::min(dt, 0.05) : 0.0;
        return std::nullopt;
    }
    const std::uint32_t pressed = held & ~held_, minus = minusOf(scheme);
    const bool minusUp = minus_ && (held & minus) == 0;
    held_ = held;
    for (int i = 0; i < 32; ++i) {
        const std::uint32_t bit = 1u << i;
        if ((pressed & bit) == 0 || bit == minus || oneButtonName(scheme, bit)[0] == '\0') continue;
        return PadButton{bit, minus_ && !minusUp ? minus : 0};
    }
    if (minusUp) return PadButton{minus, 0};
    minus_ = (held & minus) != 0;
    return std::nullopt;
}

std::string buttonWords(ControlScheme scheme, std::string text) {
    const PadBindingList bindings = padBindings(scheme);
    const auto button = [&](char letter) -> std::string {
        for (const PadBinding& b : bindings) {
            const char is = b.action == Sneak || b.action == SneakToggle ? 's' : b.action == Use ? 'u' : b.action == Attack ? 'a' : b.action == Jump ? 'j' : b.action == Drop ? 'd'
                          : b.action == Crafting ? 'c' : b.action == Camera ? 'v' : b.action == Players ? 'p' : b.action == Pause ? 'm' : b.action == Inventory ? 'i' : ' ';
            if (b.shown && is == letter) return kTipGlyph + padButtonGlyph(scheme, {b.button, b.with});
        }
        return {};
    };
    for (std::size_t at = text.find('%'); at != std::string::npos && at + 1 < text.size(); at = text.find('%', at + 1)) text.replace(at, 2, button(text[at + 1]));
    return text;
}

std::vector<std::string> controlTips(ControlScheme scheme) {
    std::span<const char* const> own = kStandardTips;
    if (scheme == ControlScheme::Classic) own = handheld ? std::span<const char* const>(kHandheldTips) : kClassicTips;
    if (scheme == ControlScheme::Active) own = kActiveTips;
    std::vector<std::string> out(own.begin(), own.end());
    for (std::string& tip : out) tip = buttonWords(scheme, std::move(tip));
    return out;
}

bool promptsAreClassic() { return controlSettings.scheme == ControlScheme::Classic && controlStatus.classic; }

std::string controlPrompts(std::string_view prompts) {
    std::string out(prompts);
    if (!promptsAreClassic()) return out;
    for (std::size_t at = 0; at < out.size();) {  // (each prompt's first character is its button)
        out[at] = out[at] == '2' ? 'Y' : out[at] == '1' ? 'X' : out[at] == '-' ? 'R' : out[at];
        const std::size_t bar = out.find('|', at);
        if (bar == std::string::npos) break;
        at = bar + 1;
    }
    return out;
}

double pastDeadZone(double way, double deadZone) {
    return std::copysign(std::clamp((std::abs(way) - deadZone) / (1.0 - deadZone), 0.0, 1.0), way);
}

MenuStick::Out MenuStick::update(double x, double y, bool steps) {
    constexpr double kPush = 0.5, kRest = 0.35, kTurn = 1.3;  // (let go later than pushed, and the other way only when clearly that way: no doubled steps)
    const double ax = std::abs(x), ay = std::abs(y);
    if (std::exchange(steps_, steps) != steps && std::max(ax, ay) > kRest) waitForRest();
    if (waiting_) {
        if (std::max(ax, ay) > kRest) return {};
        waiting_ = false;
    }
    if (!steps) return {0, x, y};
    const bool across = key_ == 262 || key_ == 263;
    const bool sideways = key_ == 0 ? ax >= ay : across ? ay < ax * kTurn : ax > ay * kTurn;
    const double push = sideways ? ax : ay;
    const int way = sideways ? (x > 0.0 ? 262 : 263) : (y > 0.0 ? 265 : 264);
    key_ = push > kPush || (way == key_ && push > kRest) ? way : 0;
    return {key_, 0.0, 0.0};
}

std::uint32_t PadMapper::update(ControlScheme scheme, std::uint32_t held, const ControlSettings& settings) {
    const PadBindingList bindings = padBindings(scheme, settings);
    const std::uint32_t pressed = held & ~held_;
    held_ = held;
    combined_ &= held;
    for (const PadBinding& b : bindings)
        if (b.with != 0 && (pressed & b.button) != 0 && (held & b.with) != 0) combined_ |= b.button;
    std::uint32_t actions = 0;
    for (const PadBinding& b : bindings)
        if ((held & b.button) != 0 && (b.with != 0) == ((combined_ & b.button) != 0)) actions |= bit(b.action);
    return actions;
}

bool SneakLatch::update(bool down, double dt, bool onlyHeld) {
    if (onlyHeld) {  // (still down on landing: it goes on as a hold, and ends when it is let go)
        heldFor_ = 1.0;
        return down_ = on_ = down;
    }
    if (down && !down_) on_ = !on_, heldFor_ = 0.0;
    if (down) heldFor_ += dt;
    if (!down && down_ && heldFor_ > 0.35) on_ = false;
    down_ = down;
    return on_;
}

MotionPlusPacket decodeMotionPlus(const std::uint8_t (&b)[6]) {
    MotionPlusPacket p;
    p.gyro = (b[5] & 0x02) != 0;
    if (p.gyro) {
        // 14 bits each, 8063 about at rest; 8192 / 595 a degree a second in the sensor's slow range, 2000 / 440 times coarser in its fast one.
        const auto rate = [](int low, int high, bool slow) { return (((high & 0xFC) << 6 | low) - 8063) * (595.0 / 8192.0) * (slow ? 1.0 : 2000.0 / 440.0); };
        p.yaw = rate(b[0], b[3], (b[3] & 0x02) != 0);
        p.roll = rate(b[1], b[4], (b[4] & 0x02) != 0);
        p.pitch = rate(b[2], b[5], (b[3] & 0x01) != 0);
        return p;
    }
    // ponytail: the stick's usual middle and reach, not the Nunchuk's own calibration (the MotionPlus hides it); a dead zone covers the rest.
    const auto axis = [](int v) { return std::clamp((v - 128) / 95.0, -1.0, 1.0); };
    p.stickX = axis(b[0]), p.stickY = axis(b[1]);
    p.c = (b[5] & 0x08) == 0, p.z = (b[5] & 0x04) == 0;
    return p;
}

void GyroRest::update(double& pitch, double& yaw, double dt) {
    constexpr double kStill = 1.5, kFor = 0.75;  // (degrees a second between the least and the most, over this long)
    if (count_ == 0) pitchLow_ = pitchHigh_ = pitch, yawLow_ = yawHigh_ = yaw, pitchSum_ = yawSum_ = time_ = 0.0;
    pitchLow_ = std::min(pitchLow_, pitch), pitchHigh_ = std::max(pitchHigh_, pitch);
    yawLow_ = std::min(yawLow_, yaw), yawHigh_ = std::max(yawHigh_, yaw);
    pitchSum_ += pitch, yawSum_ += yaw, time_ += dt, ++count_;
    // (a resting offset is at most a few tens of degrees a second: a steady turn faster than that is a turn)
    if (pitchHigh_ - pitchLow_ > kStill || yawHigh_ - yawLow_ > kStill || std::abs(pitch) > 25.0 || std::abs(yaw) > 25.0) {
        count_ = 0;
    } else if (const double p = pitchSum_ / count_, y = yawSum_ / count_;
               time_ >= (known_ && std::hypot(p - pitchRest_, y - yawRest_) > 2.0 ? 4.0 : kFor)) {  // (far from the offset known: more likely a slow, steady turn)
        known_ = true;
        pitchRest_ = pitchSum_ / count_, yawRest_ = yawSum_ / count_;
        count_ = 0;
    }
    pitch -= pitchRest_, yaw -= yawRest_;
}

int remoteCue(std::string_view event, bool onPlayer, bool byHand) {
    if (byHand && event.starts_with("block.") && event.ends_with(".hit")) return 45;  // (digging: a tap every 4 ticks)
    if (!onPlayer && !(byHand && event.starts_with("item."))) return 0;
    // The first row an event starts with. The motor takes about 30 ms to be felt at all.
    static constexpr struct {
        std::string_view start;
        int rumble;
    } kCues[] = {
        {"ui.button.click", 30},
        {"ui.loom.select_pattern", 30},
        {"ui.stonecutter.select_recipe", 30},
        {"entity.generic.eat", 45},
        {"entity.generic.drink", 45},
        {"entity.player.burp", 80},
        {"entity.player.hurt", 180},
        {"entity.player.attack.weak", 45},
        {"entity.player.attack.", 90},
        {"entity.item.pickup", 30},
        {"entity.item.break", 150},
        {"entity.experience_orb.pickup", 30},
        {"entity.arrow.shoot", 90},
        {"entity.fishing_bobber.splash", 250},  // (a fish on the line: the tug)
        {"entity.fishing_bobber.", 45},
        {"entity.splash_potion.throw", 45},
        {"entity.ender_pearl.throw", 45},
        {"entity.snowball.throw", 45}, {"entity.ice_ball.throw", 45},
        {"entity.egg.throw", 45},
        {"entity.ender_eye.launch", 45},
        {"item.crossbow.shoot", 90},
        {"item.trident.", 90},
        {"item.shield.", 120},
        {"item.", 45},  // (buckets, flint and steel, bottles, brushes, armour put on, a honey bottle or stew with its own sound ...)
    };
    for (const auto& cue : kCues)
        if (event.starts_with(cue.start)) return cue.rumble;
    return 0;
}

std::vector<std::int16_t> remoteSamples(const PcmSound& sound, float gain, float pitch, std::size_t most) {
    std::vector<std::int16_t> out;
    const std::size_t frames = sound.frames(), channels = static_cast<std::size_t>(std::max(sound.channels, 0));
    if (frames == 0 || sound.sampleRate <= 0 || gain <= 0.0f || pitch <= 0.0f) return out;
    const double step = std::max(1e-3, static_cast<double>(sound.sampleRate) * static_cast<double>(pitch) / kRemoteSpeakerRate);  // source frames a sample
    const bool cut = static_cast<double>(frames) / step > static_cast<double>(most);
    const std::size_t count = cut ? most : static_cast<std::size_t>(static_cast<double>(frames) / step);
    // The game's quiet sounds (a click 0.25, digging about 0.25, a pickup 0.2) would not be heard from it: the square root brings them up,
    // and no further (more clipped full-volume sounds into noise).
    const float loud = std::sqrt(std::min(gain, 1.0f)) * 32767.0f / static_cast<float>(channels);
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        // The mean of the source frames it covers: enough of a low-pass for a speaker this size.
        const auto from = static_cast<std::size_t>(static_cast<double>(i) * step);
        const std::size_t to = std::min(frames, std::max(from + 1, static_cast<std::size_t>(static_cast<double>(i + 1) * step)));
        float sum = 0.0f;
        for (std::size_t s = from * channels; s < to * channels; ++s) sum += sound.samples.empty() ? static_cast<float>(sound.samples16[s]) / 32768.0f : sound.samples[s];
        float v = sum / static_cast<float>(to - from) * loud;
        if (cut && count - i < 600) v *= static_cast<float>(count - i) / 600.0f;  // (a sound cut short fades over its last 0.1 s)
        out.push_back(static_cast<std::int16_t>(std::clamp(v, -32767.0f, 32767.0f)));
    }
    return out;
}

double gyroHalfScreenDegrees(double speed) { return 32.0 * std::pow(0.25, std::clamp(speed, 0.0, 1.0)); }  // 32 .. 16 .. 8

BoardWalker::Move BoardWalker::update(double frontLeft, double frontRight, double backLeft, double backRight, double dt, double lean, bool hop) {
    const double total = frontLeft + frontRight + backLeft + backRight;
    const double x = total > 1.0 ? (frontRight + backRight - frontLeft - backLeft) / total : 0.0;
    const double y = total > 1.0 ? (frontLeft + frontRight - backLeft - backRight) / total : 0.0;
    if (!ready_) {
        // Weighing: a second with the weight steady, from stepping on.
        if (total < 15.0) {
            time_ = 0.0;
            return move_ = {};
        }
        if (time_ == 0.0) low_ = high_ = total, sumT_ = sumX_ = sumY_ = 0.0;
        low_ = std::min(low_, total), high_ = std::max(high_, total);
        if (high_ - low_ > 0.1 * high_) {
            time_ = 0.0;
            return move_ = {};
        }
        time_ += dt, sumT_ += total * dt, sumX_ += x * dt, sumY_ += y * dt;
        if (time_ >= 1.0) {
            weight_ = sumT_ / time_, middleX_ = sumX_ / time_, middleY_ = sumY_ / time_;
            ready_ = true, x_ = y_ = light_ = 0.0;
        }
        return move_ = {};
    }
    // In the air, or just leaving it: the weight goes. The walking goes on as it was, so a running jump carries.
    if (total < 0.45 * weight_) {
        light_ += dt;
        if (light_ > 1.0) {  // (stepped off)
            reset();
            return move_;
        }
        move_.jump = hop && light_ < 0.4;
        return move_;
    }
    light_ = 0.0;
    const double ease = 1.0 - std::exp(-dt / 0.08);
    x_ += (x - middleX_ - x_) * ease, y_ += (y - middleY_ - y_) * ease;
    const double walk = 0.30 - 0.22 * std::clamp(lean, 0.0, 1.0);
    const auto past = [&](double v, bool was) { return v > (was ? walk * 0.7 : walk); };  // (a step back under it before it lets go: no flicker at the edge)
    Move m;
    m.forward = past(y_, move_.forward), m.back = past(-y_, move_.back);
    m.right = past(x_, move_.right), m.left = past(-x_, move_.left);
    m.sprint = m.forward && y_ > (move_.sprint ? walk * 1.5 : walk * 2.0);
    return move_ = m;
}

}  // namespace falcon
