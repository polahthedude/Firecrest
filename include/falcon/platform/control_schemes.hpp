#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The console's control schemes (ports/wii/docs/control-schemes.md): which button does what in each, and what a gyro or a Balance Board means.
// Nothing here knows the Wii's libraries: ports/wii/platform_wii.cpp reads the controllers, game/control_scheme_screen.cpp is the menu,
// and tests/test_client_controls.cpp checks it on the PC.
namespace falcon {

enum class ControlScheme {
    Classic,   // a Classic Controller, as Legacy Console Edition
    Standard,  // Wii Remote and Nunchuk
    Active,    // Wii Remote and Balance Board (a Nunchuk, if one is plugged in, works beside the board)
};
constexpr int kControlSchemeCount = 3;

// A button, and the one that has to be held with it (0: none).
struct PadButton {
    std::uint32_t button = 0, with = 0;
    bool operator==(const PadButton&) const = default;
};
constexpr std::size_t kPadActionCount = 14;

// Kept in GameOptions.
struct ControlSettings {
#ifdef __3DS__
    ControlScheme scheme = ControlScheme::Classic;  // (its buttons are the Classic Controller's, whatever a Wii's options say: GameOptions)
#else
    ControlScheme scheme = ControlScheme::Standard;
#endif
    bool gyro = false;       // Standard and Active: point with the Remote's gyro (Wii MotionPlus), not the sensor bar
    double gyroSpeed = 0.5;  // 0..1
    bool gyroMirror = false;  // the gyro's left and right swapped (a Remote or an emulator that counts the turn the other way)
    double lean = 0.5;       // Active: 0..1, more needs a smaller lean
    bool hop = true;         // Active: a hop on the board jumps
    double speaker = 1.0;    // Standard and Active: the Wii Remote's speaker, 0 (its sounds stay on the TV) .. 1
    bool rumble = true;      // Standard and Active
    // The 3DS's sticks and its sneak button.
    static constexpr double kMostDeadZone = 0.5;
    double padDeadZone = 0.14, stickDeadZone = 0.14;  // how much of the Circle Pad's and the C-Stick's way does nothing, 0..kMostDeadZone
    bool swapSticks = false;                          // the C-Stick walks and the Circle Pad looks
    bool sneakByHolding = false;                      // sneaking only while its button is down; else a tap keeps it on
    // Controller Mapping: the button each PadAction was given in each scheme (button 0: the scheme's own). bindPad() writes it.
    std::array<std::array<PadButton, kPadActionCount>, kControlSchemeCount> buttons{};
};

// What is plugged in, for the menu (the platform keeps it up to date; nothing on the PC).
struct ControlStatus {
    bool nunchuk = false, classic = false, motionPlus = false, board = false;
    bool boardReady = false;  // the board knows the player's weight and middle
    bool gyroLearning = false;  // the gyro's resting offset is not known yet: hold the Remote still
};

inline ControlSettings controlSettings;       // the platform's copy, set from GameOptions every frame
inline ControlStatus controlStatus;
inline std::array<int, 4> remoteBattery{-1, -1, -1, -1};  // each Wii Remote's battery, 0..4 bars (-1: not connected); the platform's
inline bool sneakKeyToggles = false;          // GameOptions::toggleCrouch: the game turns each press into a toggle itself
inline bool sneakOnlyHeld = false;            // the game's: flying, swimming or riding, where a tap must not go on sinking (or sneaking once off)
inline bool calibrateBoardRequested = false;  // the menu's: forget the player's weight and middle (the platform takes it)
inline bool calibrateGyroRequested = false;   // the menu's: forget the gyro's resting offset and learn it again
inline bool recentreGyroRequested = false;    // the menu's: the gyro's pointer back to the middle
// The Wii Remote's speaker and motor, the platform's (null on the PC). The speaker says whether it took the sound: if not, the TV plays it.
struct PcmSound;
inline bool (*remoteSpeaker)(const PcmSound& sound, float gain, float pitch) = nullptr;
inline int padCaptureScheme = -1;             // Controller Mapping waits for a button of this scheme: the menus get none of them (-1: it does not)
inline std::uint32_t padHeld = 0;             // the platform's, while it waits: the buttons that are down
inline void (*remoteRumble)(int milliseconds) = nullptr;
// The platform's, while playing a scheme that points (Standard, Active): the crosshair is where the Remote points, -1..1 across the screen
// from its middle (y down), and the game aims through it (GameSession::aimLook). The camera turns only by the pointer's edge. Off on the PC.
inline bool freeAim = false;
inline double aimX = 0.0, aimY = 0.0;

// Splitscreen: the second player's controller, as the keys and buttons the first one's presses (their default codes). The platform fills it in while
// playing; nothing on the PC.
struct SecondPad {
    bool present = false;
    std::array<bool, 349> keys{};
    std::array<bool, 8> buttons{};
    std::vector<int> pressed;  // the keys that went down since the game last looked
    int wheel = 0;             // the hotbar's notches since then
    double lookX = 0.0, lookY = 0.0;
    double aimX = 0.0, aimY = 0.0;
    bool freeAim = false;
    bool menu = false;  // the game's: the menu that is up is theirs, and their controller works it
};
inline SecondPad secondPad;
inline bool splitHalves = false;  // the game's: two players, one above the other. Each points at their own half
// Where a pointer at `y` of a screen `height` high is in a player's (0, 1) own half of it, spread over the whole height; the edge when it is outside.
[[nodiscard]] constexpr double inOwnHalf(double y, double height, int player) {
    const double own = y * 2.0 - player * height;
    return own < 0.0 ? 0.0 : own > height - 1.0 ? height - 1.0 : own;
}

enum class PadAction : std::uint8_t { Jump, Sneak, SneakToggle, Attack, Use, HotbarLeft, HotbarRight, Inventory, Crafting, Drop, Camera, Pause, Players, Recentre };

// The controllers' buttons. The Remote's are the low half; the high half is the extension's, the Nunchuk's or the Classic Controller's
// by the scheme. (The values are libogc's WPAD_BUTTON_*, checked in platform_wii.cpp.)
namespace pad {
constexpr std::uint32_t k2 = 0x0001, k1 = 0x0002, kB = 0x0004, kA = 0x0008, kMinus = 0x0010, kLeft = 0x0100, kRight = 0x0200, kDown = 0x0400, kUp = 0x0800, kPlus = 0x1000;
constexpr std::uint32_t kZ = 0x0001u << 16, kC = 0x0002u << 16;
constexpr std::uint32_t kClassicUp = 0x0001u << 16, kClassicLeft = 0x0002u << 16, kClassicZR = 0x0004u << 16, kClassicX = 0x0008u << 16, kClassicA = 0x0010u << 16,
                        kClassicY = 0x0020u << 16, kClassicB = 0x0040u << 16, kClassicZL = 0x0080u << 16, kClassicR = 0x0200u << 16, kClassicPlus = 0x0400u << 16,
                        kClassicHome = 0x0800u << 16, kClassicMinus = 0x1000u << 16, kClassicL = 0x2000u << 16, kClassicDown = 0x4000u << 16, kClassicRight = 0x8000u << 16;
}  // namespace pad

struct PadBinding {
    std::uint32_t button;
    std::uint32_t with;  // this button has to be held too (0: none)
    PadAction action;
    bool shown = true;   // in the menus, where it can be changed (else a second way to do it, which goes when its button is given to something)
};
// A scheme's rows, by value: they are few, and change with the settings.
struct PadBindingList {
    std::array<PadBinding, 16> rows{};
    std::size_t count = 0;
    [[nodiscard]] const PadBinding* begin() const { return rows.data(); }
    [[nodiscard]] const PadBinding* end() const { return rows.data() + count; }
};

[[nodiscard]] const char* controlSchemeName(ControlScheme scheme);
[[nodiscard]] const char* padActionName(PadAction action);
// A scheme's buttons while playing, as Controller Mapping has them: the game, the menus, the hints and the tips all read this.
[[nodiscard]] PadBindingList padBindings(ControlScheme scheme, const ControlSettings& settings = controlSettings);
// A button's name ("ZR", "- and Down"); empty for one that cannot be used in the scheme (HOME, another controller's).
[[nodiscard]] std::string padButtonName(ControlScheme scheme, PadButton button);
// The same as drawPadGlyph takes it ("ZR", "-&Down").
[[nodiscard]] std::string padButtonGlyph(ControlScheme scheme, PadButton button);
// Gives an action a button. What had that button gets the action's old one, which is returned: so nothing is ever without a button.
std::optional<PadAction> bindPad(ControlSettings& settings, ControlScheme scheme, PadAction action, PadButton button);
// A scheme's changed buttons for the options file, and back (what does not make sense there is left at the scheme's own).
[[nodiscard]] std::string padMapText(const ControlSettings& settings, ControlScheme scheme);
void readPadMap(ControlSettings& settings, ControlScheme scheme, const std::string& text);

// Controller Mapping, waiting for a button: the first one pressed once all are let go, with - if that is held; - alone when it is let go.
class PadCapture {
public:
    static constexpr double kSeconds = 6.0;  // (every button can be chosen, so none can cancel: waiting does)
    [[nodiscard]] std::optional<PadButton> update(ControlScheme scheme, std::uint32_t held, double dt);
    [[nodiscard]] double left() const { return kSeconds - time_; }

private:
    double time_ = 0.0, free_ = 0.0;
    std::uint32_t held_ = 0;
    bool minus_ = false;
};
// Whether a sound belongs to the Wii Remote: what comes from the player's hands, mouth and pockets does, the world and its blocks breaking
// stay on the TV. 0: it does not, else how long the Remote rumbles with it, in ms. `onPlayer`: it plays at the player; `byHand`: it plays at
// a block, but by what the player is doing with the held item (a dispenser's flint and steel is the world's).
[[nodiscard]] int remoteCue(std::string_view event, bool onPlayer, bool byHand);
// A sound as the Remote's speaker plays it: mono, 6000 a second, the quiet ones lifted (it is a small speaker), at most `most` samples.
constexpr int kRemoteSpeakerRate = 6000;  // (libogc's setting of the speaker: 150 packets a second)
[[nodiscard]] std::vector<std::int16_t> remoteSamples(const PcmSound& sound, float gain, float pitch, std::size_t most);
// A line of advice for the loading screen. A word that starts with kTipGlyph is a button (padButtonGlyph).
constexpr char kTipGlyph = '\x01';
// While the on-screen keyboard is open a controller's + is Enter (257) to the menus and its - Caps Lock (280), instead of Escape and Tab.
inline bool padTyping = false;

[[nodiscard]] std::vector<std::string> controlTips(ControlScheme scheme);
// `text` with each %s, %u ... in it as that word (the letters: control_schemes.cpp).
[[nodiscard]] std::string buttonWords(ControlScheme scheme, std::string text);
// A screen's prompts ("A Take|2 Take Half", written for the Remote) with the Classic Controller's buttons when that is in use.
[[nodiscard]] std::string controlPrompts(std::string_view prompts);
[[nodiscard]] bool promptsAreClassic();  // whether it is

// A stick's way (-1 .. 1, or a little past) without its dead zone: 0 in it, then up to 1 at the rim.
[[nodiscard]] double pastDeadZone(double way, double deadZone);

// The left stick in the menus. A Classic Controller's (and a 3DS's) steps from one thing to the next as the D-pad does; in an item window it
// moves the pointer, which settles on the nearest slot once the stick is let go (Screen::settlesOn), and a Nunchuk's moves it everywhere.
inline bool stickGlides = false;  // the client's: the open menu is an item window
inline bool stickPushed = false;  // the platform's: the stick is moving the pointer
class MenuStick {
public:
    struct Out {
        int key = 0;              // the arrow it holds down (262 right, 263 left, 264 down, 265 up), 0 for none
        double x = 0.0, y = 0.0;  // or its push, for the pointer (y up)
    };
    [[nodiscard]] Out update(double x, double y, bool steps);
    void waitForRest() { waiting_ = true, key_ = 0; }  // (a menu opened while the stick still walked)

private:
    int key_ = 0;
    bool steps_ = false, waiting_ = false;
};

// The held buttons as held actions. A button pressed while another one changes its meaning (`with`) keeps that meaning until it is let go.
class PadMapper {
public:
    [[nodiscard]] std::uint32_t update(ControlScheme scheme, std::uint32_t held, const ControlSettings& settings = controlSettings);  // one bit per PadAction
    void reset() { *this = {}; }
    [[nodiscard]] static constexpr std::uint32_t bit(PadAction a) { return 1u << static_cast<unsigned>(a); }

private:
    std::uint32_t held_ = 0;
    std::uint32_t combined_ = 0;  // buttons pressed with their `with`, still down
};

// LCE's sneak button: a tap turns sneaking on or off, held it sneaks only as long as it is down.
class SneakLatch {
public:
    [[nodiscard]] bool update(bool down, double dt, bool onlyHeld = false);  // (onlyHeld: no tap stays on)
    void reset() { *this = {}; }

private:
    bool down_ = false, on_ = false;
    double heldFor_ = 0.0;
};

// The six bytes a Wii MotionPlus sends in its Nunchuk mode: in turn its own turning rates, and the Nunchuk plugged into it.
struct MotionPlusPacket {
    bool gyro = false;                          // else the Nunchuk's
    double pitch = 0.0, roll = 0.0, yaw = 0.0;  // degrees a second, as the sensor counts them, its resting offset still in
    double stickX = 0.0, stickY = 0.0;          // -1 .. 1, y up
    bool c = false, z = false;
};
[[nodiscard]] MotionPlusPacket decodeMotionPlus(const std::uint8_t (&bytes)[6]);

// The turning rates without the sensor's resting offset, learnt whenever the Remote lies or is held still.
class GyroRest {
public:
    void update(double& pitch, double& yaw, double dt);
    [[nodiscard]] bool known() const { return known_; }  // (false until the Remote was first held still; reset() to learn it again)
    void reset() { *this = {}; }

private:
    double pitchRest_ = 0.0, yawRest_ = 0.0;
    double pitchLow_ = 0.0, pitchHigh_ = 0.0, yawLow_ = 0.0, yawHigh_ = 0.0, pitchSum_ = 0.0, yawSum_ = 0.0, time_ = 0.0;
    int count_ = 0;
    bool known_ = false;
};
// How far the Remote turns, in degrees, to move its pointer from the middle of the screen to its edge.
[[nodiscard]] double gyroHalfScreenDegrees(double speed);

// The Balance Board: leaning walks, leaning further forward sprints, a hop jumps.
class BoardWalker {
public:
    struct Move {
        bool forward = false, back = false, left = false, right = false, sprint = false, jump = false;
    };
    // The four corners' weights in kg.
    [[nodiscard]] Move update(double frontLeft, double frontRight, double backLeft, double backRight, double dt, double lean, bool hop);
    [[nodiscard]] bool ready() const { return ready_; }
    void reset() { *this = {}; }  // (the player stands still again, to be weighed)

private:
    bool ready_ = false;
    double weight_ = 0.0, middleX_ = 0.0, middleY_ = 0.0;              // the player's, from standing still
    double time_ = 0.0, low_ = 0.0, high_ = 0.0, sumT_ = 0.0, sumX_ = 0.0, sumY_ = 0.0;  // the weighing
    double x_ = 0.0, y_ = 0.0, light_ = 0.0;
    Move move_;
};

}  // namespace falcon
