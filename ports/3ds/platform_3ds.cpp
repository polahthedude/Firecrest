// The 3DS's own versions of what the PC game gets from GLFW (src/platform/window.cpp, clipboard.cpp, key_names.cpp) and of the OpenGL
// loader (src/gfx/gl.cpp), and where each thread runs. ports/wii/platform_wii.cpp is the template.
#include "platform_3ds.hpp"

#include "falcon/audio/audio_engine.hpp"
#include "thread_exit.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/ui/touch_panel.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/platform/key_names.hpp"
#include "falcon/platform/system_info.hpp"
#include "falcon/platform/window.hpp"
#include "falcon/util/frame_parts.hpp"
#include "falcon/util/slow_part.hpp"

#include <3ds.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <string>
#include <utility>

// ---- OpenGL: a table of entry points that do nothing ----
namespace falcon::gl {

namespace {
template <class R, class... A>
R APIENTRY nothing(A...) {
    return R();
}
std::atomic<GLuint> nextName{1};  // (objects get names, so code that checks for 0 sees them made)
void APIENTRY genNames(GLsizei n, GLuint* names) {
    for (GLsizei i = 0; i < n; ++i) names[i] = nextName++;
}
GLuint APIENTRY newName() { return nextName++; }
void APIENTRY succeeded(GLuint, GLenum, GLint* value) { *value = 1; }  // (GL_COMPILE_STATUS, GL_LINK_STATUS: TRUE; info log length 1)
void APIENTRY integers(GLenum, GLint* value) { value[0] = value[1] = value[2] = value[3] = 0; }
void APIENTRY noLog(GLuint, GLsizei size, GLsizei* length, GLchar* log) {
    if (length != nullptr) *length = 0;
    if (size > 0 && log != nullptr) log[0] = 0;
}
const GLubyte* APIENTRY string(GLenum) { return reinterpret_cast<const GLubyte*>("3.3 New 3DS"); }
GLenum APIENTRY framebufferComplete(GLenum) { return 0x8CD5; }                    // GL_FRAMEBUFFER_COMPLETE
GLenum APIENTRY alreadySignaled(GLsync, GLbitfield, GLuint64) { return 0x911A; }  // GL_ALREADY_SIGNALED
GLsync APIENTRY fence(GLenum, GLbitfield) { return reinterpret_cast<GLsync>(1); }
}  // namespace

#define FALCON_GL_DEFINE(ret, name, args) PFN_##name name = nothing;
FALCON_GL_FUNCTIONS(FALCON_GL_DEFINE)
FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GL_DEFINE)
#undef FALCON_GL_DEFINE

int contextMajor = 3;
int contextMinor = 3;

void load() {
    GenTextures = GenBuffers = GenVertexArrays = GenFramebuffers = GenQueries = genNames;
    CreateShader = [](GLenum) { return newName(); };
    CreateProgram = newName;
    GetShaderiv = GetProgramiv = succeeded;
    GetShaderInfoLog = GetProgramInfoLog = noLog;
    GetIntegerv = integers;
    GetString = string;
    CheckFramebufferStatus = framebufferComplete;
    FenceSync = fence;
    ClientWaitSync = alreadySignaled;
    MultiDrawElementsIndirect = nullptr;  // (multiDrawIndirectAvailable(): no)
    n3ds::install();                      // what the 3DS draws, over the ones above
}

bool multiDrawIndirectAvailable() { return false; }

}  // namespace falcon::gl

namespace falcon {

namespace n3ds {
volatile unsigned frames = 0;
volatile unsigned soundGaps = 0;
const void* volatile threadStacks[kThreadsSeen] = {};
bool sleepAllowed = true;
void setFloatMode() { __asm__ volatile("vmsr fpscr, %0" : : "r"(0x03000000)); }
}  // namespace n3ds

// ---- clipboard and key names: the 3DS has neither ----
std::string clipboardText() { return {}; }
void setClipboardText(const std::string&) {}
std::string layoutKeyName(int) { return {}; }

// ---- the window: the top screen; its input: the buttons, the sticks and the touch screen ----
// The buttons are the Classic Controller's of ports/wii/docs/control-schemes.md under the same names (the C-stick is its right stick), so its table in
// platform/control_schemes.cpp says what each does while playing, and Controller Mapping changes it. In menus: the D-pad moves between
// buttons, A clicks, X shift-clicks, Y right-clicks, B and START go back, L and R turn the tabs, the C-stick is the wheel, and a touch is the
// pointer and its left button. HOME is the system's.
namespace {
int kWidth = 400;
int kHeight = 240;
bool closeRequested = false;
bool left = false;              // the game was sent to the HOME Menu or to sleep: it pauses
aptHookCookie aptCookie;
std::array<bool, 349> padKeys{};  // (only what the pad changes is pressed or let go: a key a scripted test holds stays held)
std::array<bool, 8> padButtons{};
bool touchIgnored = false;        // (as padIgnored: a touch counts once the finger has been lifted)
std::uint32_t padIgnored = 0;     // buttons held when the mode changed: they count once let go (an A that jumped does not click the menu that opens)
double arrowHeld[4] = {};         // how long each arrow key has been held (they repeat after 350 ms, then every 70 ms)
bool padPlaying = false;
double cursorX = 200.0, cursorY = 120.0;
falcon::MenuStick menuStick;
double lookX = 0.0, lookY = 0.0;  // C-stick turning since takeCursorDelta, in "mouse" pixels
PadMapper padMapper;
SneakLatch sneakLatch;

// A stick's push past its dead zone, -1 .. 1 (a circle pad reads about +-150 at its rim, the C-stick about the same).
double stickOf(int v, double deadZone) { return pastDeadZone(v / 145.0, deadZone); }

void onApt(APT_HookType hook, void*) {
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP) left = true;
}

// FALCON_TEST_TOUCH=<x>,<y>@<seconds>;...: a finger there for 0.2 s, that long after the first frame (a test aid).
bool testTouch(touchPosition& at) {
    static const char* const script = std::getenv("FALCON_TEST_TOUCH");
    if (script == nullptr) return false;
    static const auto start = std::chrono::steady_clock::now();
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    for (const char* p = script; p != nullptr && *p != '\0'; p = std::strchr(p, ';'), p = p != nullptr ? p + 1 : p) {
        int x = 0, y = 0;
        double when = 0.0;
        if (std::sscanf(p, "%d,%d@%lf", &x, &y, &when) != 3 || now < when || now > when + 0.2) continue;
        at.px = static_cast<u16>(x), at.py = static_cast<u16>(y);
        return true;
    }
    return false;
}

std::uint32_t classicBits(u32 held) {
    static constexpr std::pair<u32, std::uint32_t> kSame[] = {
        {KEY_A, pad::kClassicA}, {KEY_B, pad::kClassicB}, {KEY_X, pad::kClassicX}, {KEY_Y, pad::kClassicY}, {KEY_L, pad::kClassicL}, {KEY_R, pad::kClassicR},
        {KEY_ZL, pad::kClassicZL}, {KEY_ZR, pad::kClassicZR}, {KEY_START, pad::kClassicPlus}, {KEY_SELECT, pad::kClassicMinus},
        {KEY_DUP, pad::kClassicUp}, {KEY_DDOWN, pad::kClassicDown}, {KEY_DLEFT, pad::kClassicLeft}, {KEY_DRIGHT, pad::kClassicRight}};
    std::uint32_t bits = 0;
    for (const auto& [key, button] : kSame)
        if ((held & key) != 0) bits |= button;
    return bits;
}
}  // namespace

// Never a "background" window: every swap already waits for the retrace.
Window::Window(int, int, const std::string&, bool, bool, bool, GraphicsApi) : background_(false) {
    gl::load();
    n3ds::startVideo(kWidth, kHeight);
    secondScreen.drawOn = n3ds::drawOnBottom;
    farWorld = n3ds::shareWithBothEyes;
    gpuPart = n3ds::endGpuPart;
    aptHook(&aptCookie, onApt, nullptr);
    controlStatus.classic = true;
}
Window::~Window() {
    n3ds::finishVideo();
    aptUnhook(&aptCookie);
}
void Window::show() {}
bool Window::shouldClose() const { return closeRequested; }
void Window::requestClose() { closeRequested = true; }
void Window::pollEvents() {
    n3ds::frames = n3ds::frames + 1;
    n3ds::threadStacks[0] = __builtin_frame_address(0);
    if (n3ds::frames == 600 && std::getenv("FALCON_TEST_STALL") != nullptr) svcSleepThread(7'000'000'000);  // (what the watchdog says of a stop)
    // (the HOME Menu, sleep and being closed are all in here: it comes back once the game is on the screen again, or false when it has to end,
    // and the game then leaves as by Quit Game, its world saved)
    if (!aptMainLoop()) closeRequested = true;
    if (std::exchange(left, false) && captured_ && onKey) onKey(256, 1, 0), onKey(256, 0, 0);  // (Escape: the game is paused when the player comes back)

    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::min(0.1, std::chrono::duration<double>(now - last).count());
    last = now;
    frustumMargin = n3ds::depthWanted() ? n3ds::kEyeMost : 0.0f;
    const bool playing = captured_;
    hidScanInput();
    const u32 hid = hidKeysHeld();
    std::uint32_t held = classicBits(hid);
    circlePosition walk{}, look{};
    hidCircleRead(&walk);
    hidCstickRead(&look);
    if (playing != padPlaying) {
        padPlaying = playing;
        padIgnored = held, touchIgnored = true;
        menuStick.waitForRest();
        padMapper.reset(), sneakLatch.reset();
    }
    if (padCaptureScheme >= 0) padHeld = held, padIgnored = held;  // (Controller Mapping takes the next button: no menu gets it, now or while it stays down)
    padIgnored &= held;
    touchPosition finger{};
    hidTouchRead(&finger);
    const bool down = (hid & KEY_TOUCH) != 0 || testTouch(finger);
    if (!down) touchIgnored = false;
    const bool touched = down && !touchIgnored;
    // (the pointer is on the second screen in a menu, on the first in the few that stay there)
    const double pointerW = secondScreen.menu ? secondScreen.width : kWidth, pointerH = secondScreen.menu ? secondScreen.height : kHeight;
    held &= ~padIgnored;
    const auto on = [&](std::uint32_t mask) { return (held & mask) != 0; };
    double wx = stickOf(walk.dx, controlSettings.padDeadZone), wy = stickOf(walk.dy, controlSettings.padDeadZone);
    double lx = stickOf(look.dx, controlSettings.stickDeadZone), ly = stickOf(look.dy, controlSettings.stickDeadZone);
    if (playing && controlSettings.swapSticks) std::swap(wx, lx), std::swap(wy, ly);

    std::array<bool, 349> keys{};
    std::array<bool, 8> buttons{};
    int wheelBy = 0;  // (playing) the hotbar's slots to move by, up the wheel
    if (playing) {
        const std::uint32_t acts = padMapper.update(ControlScheme::Classic, held);
        const auto act = [&](PadAction a) { return (acts & PadMapper::bit(a)) != 0; };
        static std::uint32_t actsBefore = 0;
        const std::uint32_t started = acts & ~std::exchange(actsBefore, acts);
        const bool sneakTap = act(PadAction::SneakToggle);
        const bool sneak = sneakKeyToggles || controlSettings.sneakByHolding ? sneakTap : sneakLatch.update(sneakTap, dt, sneakOnlyHeld);  // (with the game's own toggle on, a press is enough)
        wheelBy = ((started & PadMapper::bit(PadAction::HotbarLeft)) ? 1 : 0) - ((started & PadMapper::bit(PadAction::HotbarRight)) ? 1 : 0);
        keys[87] = wy > 0.4;   // W (sprinting is the game's own rule: forward twice)
        keys[83] = wy < -0.4;  // S
        keys[65] = wx < -0.4;  // A
        keys[68] = wx > 0.4;   // D
        keys[32] = act(PadAction::Jump);
        keys[340] = act(PadAction::Sneak) || sneak;
        keys[69] = act(PadAction::Inventory);
        keys[81] = act(PadAction::Drop);
        keys[294] = act(PadAction::Camera);   // F5
        keys[67] = act(PadAction::Crafting);  // C
        keys[256] = act(PadAction::Pause);
        keys[258] = act(PadAction::Players);  // Tab
        if (const int part = touched ? touch_panel::at(finger.px, finger.py) : touch_panel::kNothing; part >= 0) {  // the second screen's panel
            if (part < 9) keys[static_cast<std::size_t>(49 + part)] = true;  // 1 .. 9
            else keys[part == touch_panel::kInventory ? 69u : part == touch_panel::kCrafting ? 67u : 256u] = true;
        }
        buttons[0] = act(PadAction::Attack);
        buttons[1] = act(PadAction::Use);
        constexpr double kLookPixels = 1800.0;  // about 270 degrees a second at the rim with the default sensitivity
        lookX += lx * std::abs(lx) * kLookPixels * dt;
        lookY -= ly * std::abs(ly) * kLookPixels * dt;
    } else {
        cursorX = std::clamp(cursorX, 0.0, pointerW - 1.0), cursorY = std::clamp(cursorY, 0.0, pointerH - 1.0);  // (no pointer is drawn: it is where the finger was, or the D-pad stepped to)
        if (touched) cursorX = std::clamp(finger.px * pointerW / 320.0, 0.0, pointerW - 1.0), cursorY = std::clamp(finger.py * pointerH / 240.0, 0.0, pointerH - 1.0);
        const bool quick = on(pad::kClassicX);
        buttons[0] = on(pad::kClassicA) || quick || touched;
        buttons[1] = on(pad::kClassicY);
        keys[340] = quick || on(pad::kClassicL);  // (shift held while it clicks, a quick move; with Tab, the tab before)
        keys[256] = on(pad::kClassicB) || (on(pad::kClassicPlus) && !padTyping);
        keys[257] = on(pad::kClassicPlus) && padTyping;   // (the keyboard's tick)
        keys[280] = on(pad::kClassicMinus) && padTyping;  // (its Shift)
        keys[258] = on(pad::kClassicR | pad::kClassicL);  // Tab
        const int push = menuStick.update(wx, wy, true).key;  // (the Circle Pad steps as the D-pad does)
        keys[262] = on(pad::kClassicRight) || push == 262;
        keys[263] = on(pad::kClassicLeft) || push == 263;
        keys[264] = on(pad::kClassicDown) || push == 264;
        keys[265] = on(pad::kClassicUp) || push == 265;
    }

    static const bool tell = std::getenv("FALCON_TEST_CONTROLS") != nullptr;  // (a test aid: what the buttons press, in game.txt)
    simKeys_[340] = keys[340] != padKeys[340] ? keys[340] : simKeys_[340];    // (shift first: the keys pressed with it carry it)
    for (std::size_t k = 0; k < keys.size(); ++k) {
        if (keys[k] == padKeys[k]) continue;
        simKeys_[k] = padKeys[k] = keys[k];
        if (tell) std::printf("[controls] %s key %d %s\n", playing ? "play" : "menu", static_cast<int>(k), keys[k] ? "down" : "up");
        if (onKey) onKey(static_cast<int>(k), keys[k] ? 1 : 0, simKeys_[340] ? 1 : 0);  // (GLFW_MOD_SHIFT)
    }
    for (int k = 262; k <= 265; ++k) {  // a held arrow repeats (GLFW_REPEAT), as a keyboard's does
        double& t = arrowHeld[k - 262];
        const double before = t;
        t = keys[static_cast<std::size_t>(k)] ? t + dt : 0.0;
        if (t >= 0.35 && onKey && std::floor((t - 0.35) / 0.07) != std::floor((before - 0.35) / 0.07)) onKey(k, 2, 0);
    }
    for (std::size_t b = 0; b < buttons.size(); ++b) {
        if (buttons[b] == padButtons[b]) continue;
        simButtons_[b] = padButtons[b] = buttons[b];
        if (tell) std::printf("[controls] %s button %d %s at %.0f, %.0f\n", playing ? "play" : "menu", static_cast<int>(b), buttons[b] ? "down" : "up", cursorX, cursorY);
        if (onMouseButton) onMouseButton(static_cast<int>(b), buttons[b] ? 1 : 0);
    }
    if (onScroll) {
        static double wheel = 0.0;
        wheel = playing ? wheelBy : wheel + ly * std::abs(ly) * 8.0 * dt;  // up to 8 notches a second
        while (wheel >= 1.0) wheel -= 1.0, onScroll(0.0, 1.0);
        while (wheel <= -1.0) wheel += 1.0, onScroll(0.0, -1.0);
    }
}

void Window::swapBuffers() {
    {
        const FramePart part(FramePart::kWait);
        n3ds::present();
    }
    // What the frames of the last 600 cost, by part (FramePart), and the slowest of them.
    static FramePart::Millis total{}, slowest{};
    static float slowestMillis = 0.0f;
    static int count = 0, deep = 0;  // (deep: frames with the 3D slider up, whose GPU time is about double)
    if (osGet3DSliderState() > 0.0f) ++deep;
    const FramePart::Millis now = FramePart::take();
    float whole = 0.0f;
    for (std::size_t i = 0; i < now.size(); ++i) total[i] += now[i], whole += now[i];
    if (whole > slowestMillis) slowestMillis = whole, slowest = now;
    static const bool test = std::getenv("FALCON_GPU_TEST") != nullptr;  // (in the pause menu: the world stands still behind it)
    if (test) n3ds::testDrawing(secondScreen.menu);
    if (++count % 600 != 0) return;
    const auto parts = [](const FramePart::Millis& m, float by) {
        std::string s;
        char one[48];
        for (std::size_t i = 0; i < m.size(); ++i)
            if (m[i] / by >= 0.05f) std::snprintf(one, sizeof one, " %s %.1f", FramePart::kNames[i], static_cast<double>(m[i] / by)), s += one;
        return s;
    };
    std::printf("[frames] ms each:%s; slowest %.0f:%s\n", parts(total, 600.0f).c_str(), static_cast<double>(slowestMillis), parts(slowest, 1.0f).c_str());
    double textureMB = 0.0, bufferMB = 0.0;
    n3ds::memoryUse(textureMB, bufferMB);
    float gpuEach = 0.0f, gpuMost = 0.0f, gpuBelow = 0.0f;
    n3ds::takeGpuTime(gpuEach, gpuMost, gpuBelow);
    std::printf("[gfx] GPU %.1f ms each (%.1f of it the bottom screen), %.1f the most; %s; %ld draws skipped in 600 frames; textures %.1f MB, buffers %.1f MB, linear heap free %.1f MB; 3D in %d\n", static_cast<double>(gpuEach), static_cast<double>(gpuBelow), static_cast<double>(gpuMost), n3ds::drawFigures().c_str(), n3ds::takeSkippedDraws(), textureMB, bufferMB,
                static_cast<double>(linearSpaceFree()) / 1048576.0, std::exchange(deep, 0));
    std::printf("[3d] %s\n", n3ds::eyeTimes().c_str());
    std::printf("[sound] the chip ran dry %u times, music or a long sound broke off in %u blocks\n", n3ds::soundGaps, AudioEngine::lateFeeds());
    std::printf("[parts] ms a frame:%s\n", SlowPart::takeTotals(600).c_str());
    total = slowest = {};
    slowestMillis = 0.0f;
}
void Window::framebufferSize(int& width, int& height) const { width = kWidth, height = kHeight; }
void Window::windowSize(int& width, int& height) const {  // (what the pointer moves on)
    framebufferSize(width, height);
    if (secondScreen.menu) width = secondScreen.width, height = secondScreen.height;
}
void Window::cursorPosition(double& x, double& y) const { x = cursorX, y = cursorY; }
void Window::setCursorPosition(double x, double y) { cursorX = std::max(x, 0.0), cursorY = std::max(y, 0.0); }  // (pollEvents keeps it on its screen)
void Window::setCursor(CursorType type) { currentCursor_ = type; }
void Window::setIcon(const std::vector<Image>&) {}
void Window::setIconFromExecutable() {}
void Window::setFullscreen(bool) {}
void Window::setVsync(bool vsync) { vsync_ = vsync; }
std::vector<std::string> Window::videoModes() const { return {"400x240@60 (24bit)"}; }
bool Window::shiftDown() const { return keyDown(340) || keyDown(344); }  // (GLFW_KEY_LEFT_SHIFT, GLFW_KEY_RIGHT_SHIFT)
bool Window::keyDown(int glfwKey) const {
    return glfwKey >= 0 && glfwKey < static_cast<int>(simKeys_.size()) && simKeys_[static_cast<std::size_t>(glfwKey)];
}
bool Window::mouseDown(int glfwButton) const {
    return glfwButton >= 0 && glfwButton < static_cast<int>(simButtons_.size()) && simButtons_[static_cast<std::size_t>(glfwButton)];
}
void Window::setCursorCaptured(bool captured) { captured_ = captured; }
void Window::takeCursorDelta(double& dx, double& dy) { dx = std::exchange(lookX, 0.0), dy = std::exchange(lookY, 0.0); }
bool Window::focused() const { return true; }
bool Window::minimized() const { return false; }
void Window::openFolder(const std::string&) {}

// ---- threads ----
// The chunk workers go to core 2, which a New 3DS's game has to itself, and core 1, the system's, of which it gets a share (game.cpp asks for it);
// the sounds' decoder and the mesher of edits go to core 2 too, before the workers (on core 0, behind a main thread that no longer waits for the
// GPU, a block's sound and its new mesh came 0.2 to 2 s late at render distance 6, 2026-12-24); every other thread to core 0, below the main thread, where it runs while a frame waits for the screen.
void runAheadOfWorkers(bool soonest) { svcSetThreadPriority(CUR_THREAD_HANDLE, n3ds::kAheadPriority - (soonest ? 1 : 0)); }
void runBehindWorkers() { svcSetThreadPriority(CUR_THREAD_HANDLE, n3ds::kGamePriority + 1); }  // (pack_icons.cpp)
namespace {
thread_local int nextWorker = -1;
}
void nextThreadMakesChunks(unsigned index) { nextWorker = static_cast<int>(index); }

namespace {
constexpr std::size_t kStack = 128 * 1024;  // (30 KB was the most any used, 2026-12-24: FALCON_STACKS=1 says what each did)
constexpr u32 kPaint = 0x5AFE57ACu;
struct ThreadStart {
    void* (*func)(void*);
    void* arg;
    int core;
};
// How deep the stack ever went: the words below the painted ones' end that were written over.
std::size_t stackUsed(const u32* bottom, std::size_t words) {
    std::size_t i = 0;
    while (i < words && bottom[i] == kPaint) ++i;
    return (words - i) * 4;
}
void runThread(void* p) {
    const ThreadStart start = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    n3ds::setFloatMode();
    static const bool measure = std::getenv("FALCON_STACKS") != nullptr;
    u32* bottom = nullptr;
    std::size_t words = 0;
    if (measure) {
        const auto here = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
        bottom = reinterpret_cast<u32*>((here - kStack + 8 * 1024) & ~std::uintptr_t{3});  // (8 KB for what is above this frame, TLS and all)
        words = (here - 1024 - reinterpret_cast<std::uintptr_t>(bottom)) / 4;
        for (volatile u32* w = bottom; w != bottom + words; ++w) *w = kPaint;
    }
    int seen = 1;
    const void* const here = __builtin_frame_address(0);
    for (; seen < n3ds::kThreadsSeen; ++seen)
        if (const void* none = nullptr; __atomic_compare_exchange_n(&n3ds::threadStacks[seen], &none, here, false, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) break;
    start.func(start.arg);
    runThreadDestructors();
    if (seen < n3ds::kThreadsSeen) n3ds::threadStacks[seen] = nullptr;
    if (measure) std::printf("[thread] one of core %d ended: %u KB of its %u KB stack used\n", start.core, static_cast<unsigned>(stackUsed(bottom, words) / 1024), static_cast<unsigned>(kStack / 1024));
}
}  // namespace

}  // namespace falcon

// Every std::thread and std::async is made here (--wrap, CMakeLists.txt): libctru's own puts it on core 0 with 32 KB of stack, at a low priority.
extern "C" int __wrap___syscall_thread_create(struct __pthread_t** thread, void* (*func)(void*), void* arg, void*, size_t) {
    using namespace falcon;
    const int worker = std::exchange(nextWorker, -1);
    int core = worker < 0 ? 0 : worker % 2 == 0 ? 2 : 1;
    auto* start = new (std::nothrow) ThreadStart{func, arg, core};
    if (start == nullptr) return ENOMEM;
    Thread made = threadCreate(runThread, start, kStack, n3ds::kGamePriority, core, false);
    if (made == nullptr && core != 0) {
        std::printf("[thread] none on core %d: chunk worker %d goes to core 0\n", core, worker);
        start->core = core = 0;
        made = threadCreate(runThread, start, kStack, n3ds::kGamePriority, core, false);
    }
    if (made == nullptr) {
        delete start;
        return ENOMEM;
    }
    *thread = reinterpret_cast<struct __pthread_t*>(made);
    return 0;
}
