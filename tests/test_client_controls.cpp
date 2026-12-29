// Client tests: the console's control schemes (platform/control_schemes.hpp).
#include "test_support.hpp"

#include "falcon/game/game_options.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/util/console.hpp"

#include <cmath>
#include <cstdint>
#include <utility>

void test_control_schemes() {
    // splitscreen: each player points across their own half, one above the other, and stops at its edge
    CHECK(falcon::inOwnHalf(120.0, 480.0, 0) == 240.0 && falcon::inOwnHalf(360.0, 480.0, 1) == 240.0);
    CHECK(falcon::inOwnHalf(300.0, 480.0, 0) == 479.0 && falcon::inOwnHalf(200.0, 480.0, 1) == 0.0);
    using namespace falcon;
    const auto bit = [](PadAction a) { return PadMapper::bit(a); };

    // Every scheme can do everything (the scheme itself changes only in the Controls menu), and has no button with two meanings.
    for (int s = 0; s < kControlSchemeCount; ++s) {
        const auto bindings = padBindings(static_cast<ControlScheme>(s));
        std::uint32_t can = 0;
        for (const PadBinding& b : bindings) {
            can |= bit(b.action);
            for (const PadBinding& other : bindings) CHECK(&b == &other || b.button != other.button || b.with != other.with);
        }
        for (const PadAction a : {PadAction::Jump, PadAction::Attack, PadAction::Use, PadAction::HotbarLeft, PadAction::HotbarRight, PadAction::Inventory, PadAction::Crafting,
                                  PadAction::Drop, PadAction::Camera, PadAction::Pause, PadAction::Players})
            CHECK((can & bit(a)) != 0);
        CHECK((can & (bit(PadAction::Sneak) | bit(PadAction::SneakToggle))) != 0);
    }

    // A button held with - keeps its other meaning when - is let go first, and never does both.
    PadMapper map;
    CHECK(map.update(ControlScheme::Standard, pad::kA) == bit(PadAction::Jump));
    CHECK(map.update(ControlScheme::Standard, pad::kA | pad::kMinus) == (bit(PadAction::Jump) | bit(PadAction::Players)));
    CHECK(map.update(ControlScheme::Standard, pad::kMinus) == bit(PadAction::Players));
    CHECK(map.update(ControlScheme::Standard, pad::kMinus | pad::kA) == (bit(PadAction::Recentre) | bit(PadAction::Players)));
    CHECK(map.update(ControlScheme::Standard, pad::kA) == bit(PadAction::Recentre));
    CHECK(map.update(ControlScheme::Standard, 0) == 0);
    CHECK(map.update(ControlScheme::Standard, pad::kA) == bit(PadAction::Jump));

    // Controller Mapping. A button taken from another action leaves it the old one; the hints, the layout and the game read the same rows.
    ControlSettings own;
    const auto of = [&](ControlScheme scheme, PadAction action) {
        for (const PadBinding& b : padBindings(scheme, own))
            if (b.shown && b.action == action) return padButtonName(scheme, {b.button, b.with});
        return std::string();
    };
    CHECK(of(ControlScheme::Classic, PadAction::SneakToggle) == "B" && of(ControlScheme::Classic, PadAction::Drop) == "Down");
    CHECK(bindPad(own, ControlScheme::Classic, PadAction::Jump, {pad::kClassicB, 0}) == PadAction::SneakToggle);
    CHECK(of(ControlScheme::Classic, PadAction::Jump) == "B" && of(ControlScheme::Classic, PadAction::SneakToggle) == "A");
    CHECK(PadMapper().update(ControlScheme::Classic, pad::kClassicB, own) == bit(PadAction::Jump) && of(ControlScheme::Standard, PadAction::Jump) == "A");
    CHECK(!bindPad(own, ControlScheme::Classic, PadAction::Drop, {pad::kClassicLeft, pad::kClassicMinus}) && of(ControlScheme::Classic, PadAction::Drop) == "- and Left");
    CHECK(!bindPad(own, ControlScheme::Classic, PadAction::Drop, {pad::kClassicHome, 0}) && of(ControlScheme::Classic, PadAction::Drop) == "- and Left");
    CHECK(PadMapper().update(ControlScheme::Active, pad::kZ, own) == bit(PadAction::Jump));  // (the Nunchuk's, beside the Remote's Down)
    CHECK(!bindPad(own, ControlScheme::Active, PadAction::Drop, {pad::kZ, 0}) && PadMapper().update(ControlScheme::Active, pad::kZ, own) == bit(PadAction::Drop));
    ControlSettings loaded;
    for (int i = 0; i < kControlSchemeCount; ++i) readPadMap(loaded, static_cast<ControlScheme>(i), padMapText(own, static_cast<ControlScheme>(i)));
    CHECK(loaded.buttons == own.buttons && padMapText(own, ControlScheme::Standard).empty());
    readPadMap(loaded, ControlScheme::Classic, "0/" + std::to_string(pad::kClassicY) + "/0,junk,99/1/0");
    CHECK(padMapText(loaded, ControlScheme::Classic).empty());  // (Jump on Crafting's button: not taken)
    bindPad(own, ControlScheme::Classic, PadAction::Jump, {pad::kClassicA, 0});
    CHECK(own.buttons[0][static_cast<std::size_t>(PadAction::Jump)] == PadButton{} && own.buttons[0][static_cast<std::size_t>(PadAction::SneakToggle)] == PadButton{});
    const auto take = [](std::initializer_list<std::uint32_t> frames) {
        PadCapture capture;
        std::optional<PadButton> got;
        for (int i = 0; i < 5; ++i) got = capture.update(ControlScheme::Classic, pad::kClassicA, 0.05);  // (the A that chose the row)
        for (int i = 0; i < 5; ++i) got = capture.update(ControlScheme::Classic, 0, 0.05);
        for (const std::uint32_t held : frames)
            if (!got) got = capture.update(ControlScheme::Classic, held, 0.05);
        return got.value_or(PadButton{});
    };
    CHECK((take({pad::kClassicA}) == PadButton{pad::kClassicA, 0}) && (take({pad::kClassicHome, 0}) == PadButton{}));
    CHECK((take({pad::kClassicMinus, 0}) == PadButton{pad::kClassicMinus, 0}));
    CHECK((take({pad::kClassicMinus, pad::kClassicMinus | pad::kClassicX}) == PadButton{pad::kClassicX, pad::kClassicMinus}));

    // The 3DS: its own names for the buttons, everywhere, and its sticks' dead zones and other settings kept.
    CHECK(padButtonName(ControlScheme::Classic, {pad::kClassicPlus, 0}) == "+");
    handheld = true;
    CHECK(padButtonName(ControlScheme::Classic, {pad::kClassicPlus, 0}) == "START");
    CHECK(padButtonGlyph(ControlScheme::Classic, {pad::kClassicLeft, pad::kClassicMinus}) == "SELECT&Left");
    CHECK(controlTips(ControlScheme::Classic).front().find("Circle Pad") != std::string::npos);
    CHECK(of(ControlScheme::Classic, PadAction::Attack) == "R" && of(ControlScheme::Classic, PadAction::Use) == "L" && of(ControlScheme::Classic, PadAction::HotbarRight) == "ZR");
    for (const PadBinding& a : padBindings(ControlScheme::Classic, {}))
        for (const PadBinding& b : padBindings(ControlScheme::Classic, {})) CHECK(a.action == b.action || a.button != b.button);
    handheld = false;
    CHECK(pastDeadZone(0.14, 0.14) == 0.0 && pastDeadZone(-0.1, 0.14) == 0.0 && pastDeadZone(1.0, 0.14) == 1.0 && pastDeadZone(-1.2, 0.5) == -1.0);
    CHECK(pastDeadZone(0.57, 0.14) > 0.49 && pastDeadZone(0.57, 0.14) < 0.51 && pastDeadZone(0.3, 0.0) == 0.3);
    GameOptions kept, read;
    kept.controls.padDeadZone = 0.25, kept.controls.stickDeadZone = 0.125, kept.controls.swapSticks = true, kept.controls.sneakByHolding = true;
    OptionsFile written;
    kept.save(written), read.load(written);
    CHECK(read.controls.padDeadZone == 0.25 && read.controls.stickDeadZone == 0.125 && read.controls.swapSticks && read.controls.sneakByHolding);

    SneakLatch sneak;
    CHECK(sneak.update(true, 0.1) && sneak.update(false, 0.1) && sneak.update(false, 5.0));  // a tap stays
    CHECK(!sneak.update(true, 0.1) && !sneak.update(false, 0.1));                            // the next ends it
    CHECK(sneak.update(true, 0.1) && sneak.update(true, 0.5) && !sneak.update(false, 0.1));  // held: only as long
    CHECK(sneak.update(true, 0.1, true) && !sneak.update(false, 0.1, true) && !sneak.update(false, 0.1));   // in flight a tap sinks only while it is down
    CHECK(sneak.update(true, 0.1, true) && sneak.update(true, 0.1) && !sneak.update(false, 0.1));           // landing with it down: until it is let go
    CHECK(sneak.update(true, 0.1) && sneak.update(false, 0.1) && !sneak.update(false, 0.1, true) && !sneak.update(false, 0.1));  // taking off ends what a tap began

    // MotionPlus: at rest, yaw a slow 10 degrees a second, and the Nunchuk between its packets.
    const auto packet = [](int yaw, int roll, int pitch) {
        MotionPlusPacket p;
        const std::uint8_t b[6] = {static_cast<std::uint8_t>(yaw), static_cast<std::uint8_t>(roll), static_cast<std::uint8_t>(pitch),
                                   static_cast<std::uint8_t>((yaw >> 8) << 2 | 3), static_cast<std::uint8_t>((roll >> 8) << 2 | 2), static_cast<std::uint8_t>((pitch >> 8) << 2 | 2)};
        return p = decodeMotionPlus(b);
    };
    CHECK(packet(8063, 8063, 8063).gyro && packet(8063, 8063, 8063).yaw == 0.0);
    CHECK(std::abs(packet(8063 + 138, 8063, 8063 - 138).yaw - 10.0) < 0.1 && std::abs(packet(8063 + 138, 8063, 8063 - 138).pitch + 10.0) < 0.1);
    const std::uint8_t stick[6] = {223, 128, 0, 0, 0, 0x04};  // right, C down, Z up
    const MotionPlusPacket n = decodeMotionPlus(stick);
    CHECK(!n.gyro && n.stickX == 1.0 && n.stickY == 0.0 && n.c && !n.z);

    GyroRest rest;
    double pitch = 0.0, yaw = 0.0;
    for (int i = 0; i < 120; ++i) pitch = 3.0, yaw = -5.0, rest.update(pitch, yaw, 1.0 / 60.0);
    CHECK(std::abs(pitch) < 0.01 && std::abs(yaw) < 0.01);  // (the resting offset is gone)
    for (int i = 0; i < 120; ++i) pitch = 3.0, yaw = 55.0, rest.update(pitch, yaw, 1.0 / 60.0);
    for (int i = 0; i < 120; ++i) pitch = 3.0, yaw = 1.0, rest.update(pitch, yaw, 1.0 / 60.0);
    CHECK(std::abs(yaw - 6.0) < 0.01);  // (nor a slow one)
    for (int i = 0; i < 60; ++i) pitch = 3.0, yaw = 55.0, rest.update(pitch, yaw, 1.0 / 60.0);
    CHECK(std::abs(yaw - 60.0) < 0.01);  // (a steady fast turn is not taken for rest)
    // Calibrate Gyro (the Controls menu): forgotten, and learnt again from the next still second.
    CHECK(rest.known());
    rest.reset();
    CHECK(!rest.known());
    for (int i = 0; i < 60; ++i) pitch = -2.0, yaw = 4.0, rest.update(pitch, yaw, 1.0 / 60.0);
    CHECK(rest.known() && std::abs(pitch) < 0.01 && std::abs(yaw) < 0.01);

    // The Remote's speaker and rumble: the player's own sounds, not the world's.
    CHECK(remoteCue("block.stone.hit", false, true) > 0 && remoteCue("block.stone.break", false, true) == 0 && remoteCue("block.stone.place", false, true) == 0);
    CHECK(remoteCue("item.flintandsteel.use", false, true) > 0 && remoteCue("item.flintandsteel.use", false, false) == 0);  // (the player's, a dispenser's)
    CHECK(remoteCue("entity.generic.eat", true, false) > 0 && remoteCue("entity.generic.eat", false, true) == 0);
    CHECK(remoteCue("ui.button.click", true, false) > 0 && remoteCue("ambient.cave", true, false) == 0 && remoteCue("entity.player.splash", true, false) == 0);
    PcmSound tone;
    tone.sampleRate = 48000, tone.channels = 2, tone.samples16.assign(48000, 8192);  // half a second at a quarter
    std::vector<std::int16_t> heard = remoteSamples(tone, 1.0f, 1.0f, 9000);
    CHECK(heard.size() == 3000 && std::abs(heard[1500] - 8192) < 4);
    CHECK(std::abs(remoteSamples(tone, 0.25f, 2.0f, 9000).at(700) - 4096) < 4 && remoteSamples(tone, 1.0f, 2.0f, 9000).size() == 1500);
    heard = remoteSamples(tone, 1.0f, 1.0f, 1000);
    CHECK(heard.size() == 1000 && heard.back() < 100 && remoteSamples(tone, 0.0f, 1.0f, 9000).empty());

    // The board: 80 kg standing a little back of the middle.
    BoardWalker board;
    const auto stand = [&](double x, double y, double kg, double seconds) {  // x, y: where the weight is, -1 .. 1
        BoardWalker::Move m;
        for (double t = 0.0; t < seconds; t += 1.0 / 60.0)
            m = board.update(kg / 4 * (1 - x + y), kg / 4 * (1 + x + y), kg / 4 * (1 - x - y), kg / 4 * (1 + x - y), 1.0 / 60.0, 0.5, true);
        return m;
    };
    stand(0.0, 0.0, 0.0, 1.0);
    CHECK(!board.ready());
    stand(0.0, -0.1, 80.0, 1.2);
    CHECK(board.ready());
    BoardWalker::Move m = stand(0.0, -0.1, 80.0, 0.5);
    CHECK(!m.forward && !m.back && !m.left && !m.right && !m.jump);  // (that middle is the player's)
    m = stand(0.0, 0.2, 80.0, 0.5);
    CHECK(m.forward && !m.sprint && !m.left && !m.right);
    m = stand(0.0, 0.4, 80.0, 0.5);
    CHECK(m.forward && m.sprint);
    m = stand(0.0, 0.0, 5.0, 0.2);
    CHECK(m.jump && m.forward);  // (a running hop)
    m = stand(-0.3, -0.1, 80.0, 0.5);
    CHECK(m.left && !m.right && !m.forward && !m.jump);
    m = stand(0.0, 0.0, 0.0, 1.5);
    CHECK(!board.ready() && !m.left && !m.jump);  // (stepped off)

    GameOptions options;
    options.controls.scheme = ControlScheme::Active, options.controls.gyro = true, options.controls.lean = 0.25, options.controls.speaker = 0.5, options.controls.rumble = false;
    CHECK(!options.smallText);
    options.smallText = true;
    CHECK(options.interfaceOpacity == 0.8);
    options.interfaceOpacity = 0.35;
    OptionsFile file;
    options.save(file);
    GameOptions back;
    back.load(file);
    CHECK(back.smallText && std::abs(back.interfaceOpacity - 0.35) < 1e-6);
    CHECK(back.controls.scheme == ControlScheme::Active && back.controls.gyro && back.controls.lean == 0.25 && back.controls.hop && back.controls.speaker == 0.5 && !back.controls.rumble);

    controlSettings.scheme = ControlScheme::Classic, controlStatus.classic = true;
    CHECK(controlPrompts("A Take|B Exit|2 Take Half|1 Quick Move") == "A Take|B Exit|Y Take Half|X Quick Move");
    controlSettings = {}, controlStatus = {};
    CHECK(controlPrompts("A Take|2 Take Half") == "A Take|2 Take Half");

    // The left stick in the menus: one arrow at a time, no second step from a wobble, nothing of a push from before the menu; else the pointer's.
    MenuStick menuStick;
    CHECK(menuStick.update(0.0, 0.0, true).key == 0);
    CHECK(menuStick.update(0.4, 0.0, true).key == 0 && menuStick.update(0.6, 0.1, true).key == 262 && menuStick.update(0.4, 0.1, true).key == 262 && menuStick.update(0.3, 0.0, true).key == 0);
    CHECK(menuStick.update(0.1, 0.9, true).key == 265 && menuStick.update(0.75, 0.7, true).key == 265 && menuStick.update(0.9, 0.3, true).key == 262 && menuStick.update(0.0, -0.9, true).key == 264);
    CHECK(menuStick.update(0.0, -0.9, false).y == 0.0 && menuStick.update(0.0, 0.1, false).y == 0.1 && menuStick.update(0.8, 0.0, false).x == 0.8 && menuStick.update(0.8, 0.0, false).key == 0);
    menuStick.waitForRest();
    CHECK(menuStick.update(0.8, 0.0, false).x == 0.0 && menuStick.update(0.0, 0.0, false).x == 0.0 && menuStick.update(0.8, 0.0, false).x == 0.8);

    // The free crosshair: the look through a point of the picture is drawn at that point by the renderer's own matrices.
    for (const Look cam : {Look{0.0f, 0.0f}, Look{130.0f, 35.0f}, Look{-400.0f, -80.0f}}) {
        CHECK(std::abs(lookThrough(cam, 0.0, 0.0, 70.0f, 1.5f).yaw - cam.yaw) < 1e-3f && std::abs(lookThrough(cam, 0.0, 0.0, 70.0f, 1.5f).pitch - cam.pitch) < 1e-3f);
        const Matrix4f m = perspective(70.0f, 4.0f / 3.0f, 0.05f, 100.0f) * viewRotation(cam);
        for (const auto [x, y] : {std::pair{0.6, -0.4}, std::pair{-0.9, 0.9}}) {
            const auto d = lookThrough(cam, x, y, 70.0f, 4.0f / 3.0f).forward();
            float c[4] = {};
            for (int row = 0; row < 4; ++row)
                for (int k = 0; k < 3; ++k) c[row] += m.m[static_cast<std::size_t>(k * 4 + row)] * static_cast<float>(d[static_cast<std::size_t>(k)]);
            CHECK(c[3] > 0.0f && std::abs(c[0] / c[3] - x) < 1e-3 && std::abs(-c[1] / c[3] - y) < 1e-3);  // (the picture's y is down)
        }
    }
    CHECK(std::abs(lookThrough(Look{0.0f, 0.0f}, 1.0, 0.0, 90.0f, 1.0f).yaw - 45.0f) < 1e-3f);  // right is a turn to the right
    CHECK(std::abs(lookThrough(Look{0.0f, 0.0f}, 0.0, 1.0, 90.0f, 1.0f).pitch - 45.0f) < 1e-3f);  // down is down
}
