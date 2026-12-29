// The Wii's own versions of what the PC game gets from GLFW (src/platform/window.cpp, clipboard.cpp, key_names.cpp) and of the
// OpenGL loader (src/gfx/gl.cpp). The OpenGL entry points GX can draw are gx_gl.cpp's; every other one does nothing.
#include "falcon/util/frame_parts.hpp"
#include "frame_times.hpp"
#include "square_root.hpp"
#include "falcon/audio/ogg.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/platform/clipboard.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/platform/key_names.hpp"
#include "falcon/platform/system_info.hpp"
#include "falcon/platform/window.hpp"

#include <gccore.h>
#include <ogc/lwp_watchdog.h>
#include <tuxedo/thread.h>

#include "falcon/util/thread_local.hpp"
#include <bte/bte.h>
#include <ogc/lwp_queue.h>
#include <wiiuse/wpad.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

// ---- OpenGL: a table of entry points that do nothing ----
namespace falcon::wii {
void install();
void startVideo(int& width, int& height);
void present();
long takeSkippedDraws();
void memoryUse(double& textureMB, double& bufferMB);
bool loadingWorld = false;  // (client.cpp: a world is opening; its loading screen gets 10 frames a second, the worker the rest)
}  // namespace falcon::wii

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
const GLubyte* APIENTRY string(GLenum) { return reinterpret_cast<const GLubyte*>("3.3 Wii (nothing drawn)"); }
GLenum APIENTRY framebufferComplete(GLenum) { return 0x8CD5; }       // GL_FRAMEBUFFER_COMPLETE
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
    wii::install();                       // what GX draws (gx_gl.cpp) over the ones above
}

bool multiDrawIndirectAvailable() { return false; }

}  // namespace falcon::gl

namespace falcon {

// ---- clipboard and key names: the Wii has neither ----
std::string clipboardText() { return {}; }
void setClipboardText(const std::string&) {}
std::string layoutKeyName(int) { return {}; }

// ---- the window: the TV (640 x 480 in NTSC, 640 x 528 in PAL), drawn with GX ----
namespace {
int kWidth = 640;
int kHeight = 480;
bool closeRequested = false;
volatile u32 retraces = 0;  // the TV's retraces so far (VIDEO_SetPostRetraceCallback)
u32 lastFrameRetrace = 0;

// The GameCube controller in port 1, as the keyboard and mouse the game knows (vanilla has no controller support; its default keys):
//   playing  stick W A S D, C-stick looks, A jump (space), B sneak (shift), Z sprint (ctrl), R attack (left button), L use (right
//            button), X inventory (E), Y drop (Q), D-pad left/right the hotbar (the wheel), up the camera (F5), down swap hands (F),
//            Start pause (Escape)
//   menus    stick steps between buttons or, in item windows and with the Remote's schemes, moves the pointer; A clicks, Y right-clicks, Z holds shift (shift-click), B and Start back (Escape), X (E),
//            C-stick up/down the wheel
// The Wii Remote in port 1 and what is plugged into it play by the control scheme (platform/control_schemes.cpp has the buttons,
// ports/wii/docs/control-schemes.md the whole map): a Classic Controller, a Nunchuk, or the Balance Board.
//   menus    every scheme's: pointing moves the pointer (a stick does when it points off the screen), A clicks, 1 shift-clicks (quick
//            move), 2 right-clicks (half a stack), B and + back, the D-pad moves between buttons, rows and slots, - the next tab, C and Z
//            the wheel; on the Classic Controller A, X, Y, B the same four, L and R the tabs, the right stick the wheel
//   Home opens the HOME Menu (the Home key to the game). All controllers work at once; the GameCube pad's D-pad moves between buttons in menus too.
// Only what the pad changes is pressed or let go, so a key a scripted test holds (--key) stays held.
std::array<bool, 349> padKeys{};
std::array<bool, 8> padButtons{};
u16 padIgnored = 0;  // buttons held when the mode changed: they count once let go (an A that jumped does not click the menu that opens)
u32 remoteIgnored = 0;  // (the same for the Wii Remote and Nunchuk)
u32 remoteHeld = 0;     // last frame's, to tell what was pressed since
// The pointer was put somewhere by the D-pad, a stick or the game, not by pointing: it stays there until the Remote has clearly moved from where it
// pointed then (-1: it did not point), so a hand that presses A does not take it away.
bool pointerPlaced = false;
double irPlacedX = -1.0, irPlacedY = -1.0, irNowX = -1.0, irNowY = -1.0;
falcon::MenuStick menuStick;
double arrowHeld[4] = {};  // how long each arrow key has been held (they repeat after 350 ms, then every 70 ms)
bool padPlaying = false;
double cursorX = 320.0, cursorY = 240.0;  // the pointer, in TV pixels
double placedX = 320.0, placedY = 240.0;  // where the game last put it (a menu's first button), kept through the play frames that follow
double lookX = 0.0, lookY = 0.0;          // C-stick turning since takeCursorDelta, in "mouse" pixels
std::chrono::steady_clock::time_point padLast = std::chrono::steady_clock::now();

// A stick's push past its dead zone, -1 .. 1, squared so small pushes are fine.
double stickCurve(int v) {
    constexpr double kDead = 14.0, kFull = 90.0;  // (an official pad's stick reads about +-100 at its rim)
    const double a = std::clamp((std::abs(v) - kDead) / (kFull - kDead), 0.0, 1.0);
    return std::copysign(a * a, static_cast<double>(v));
}

// A stick as the Wii Remote's library gives it, -1 .. 1 each way (y up): the angle is from up, clockwise.
void stick(const joystick_t& js, double& x, double& y) {
    // (before libogc has read the stick's calibration, mag and ang are NaN: centred, not pushed all the way in no direction)
    const double mag = !std::isfinite(js.mag) || !std::isfinite(js.ang) || js.mag < 0.15f ? 0.0 : std::min(1.0, static_cast<double>(js.mag)), ang = js.ang * 3.14159265358979 / 180.0;
    x = mag * std::sin(ang), y = mag * std::cos(ang);
}

PadMapper padMapper;
SneakLatch sneakLatch;
BoardWalker boardWalker;
GyroRest gyroRest;
double gyroX = 0.0, gyroY = 0.0;  // where the gyro points while playing: 0 the middle of the screen, +-1 its edges

// ---- the Wii Remote's speaker and motor (remoteSpeaker, remoteRumble) ----
// The speaker takes 4-bit ADPCM in packets of 40 samples, at libogc's 6000 a second: remoteAlarm sends 150 packets a second (at 3000 it
// was muddy, nothing above 1500 Hz). The sounds of a frame are mixed here into what has
// not gone out yet, and that is encoded again from the state the Remote's decoder has after the last packet sent.
constexpr int kPacketSamples = 40, kPacketBytes = 20, kMostPackets = 225;  // (a second and a half; a longer sound fades out there)
std::int16_t remotePcm[kMostPackets * kPacketSamples];
alignas(32) u8 remoteData[2][kMostPackets * kPacketBytes];  // (the alarm reads one while the other is written)
alignas(4) WPADEncStatus remoteCoder[kMostPackets + 1];     // before each packet of remotePcm, and after the last
int remotePackets = 0, remoteBuffer = 0;
syswd_t remoteAlarm = 0;
volatile u8* streamAt = nullptr;  // the alarm's: the next packet to send, how many are left, and how many went since sendRemoteSound
volatile int streamLeft = 0, streamSent = 0;
bool remoteMixed = false;
bool remoteHeldUp = false, remoteSpeakerOn = false;  // a Remote is the controller in use (not a Classic Controller's); its speaker answers
syswd_t rumbleAlarm = 0;
u64 rumbleUntil = 0;

int packetsSent() { return streamSent; }

bool playOnRemote(const PcmSound& sound, float gain, float pitch) {
    if (!remoteSpeakerOn) return false;
    const int at = packetsSent() * kPacketSamples;
    const std::vector<std::int16_t> samples = remoteSamples(sound, gain * static_cast<float>(controlSettings.speaker), pitch, static_cast<std::size_t>(kMostPackets * kPacketSamples - at));
    // (two packets of silence after the end bring the decoder back to its middle)
    const int packets = std::min(kMostPackets, (at + static_cast<int>(samples.size()) + kPacketSamples - 1) / kPacketSamples + 2);
    if (packets > remotePackets) std::fill(remotePcm + remotePackets * kPacketSamples, remotePcm + packets * kPacketSamples, std::int16_t{0}), remotePackets = packets;
    for (std::size_t i = 0; i < samples.size(); ++i) {
        std::int16_t& s = remotePcm[static_cast<std::size_t>(at) + i];
        s = static_cast<std::int16_t>(std::clamp(s + samples[i], -32767, 32767));
    }
    remoteMixed = true;
    return true;
}

wiimote_t* speakerRemote = nullptr;  // (the Remote whose speaker was set up: __wrap_wiiuse_write_data)
volatile int remoteAnswers = 0, remoteRefusals = 0, refusedReport = 0, refusedWhy = 0;  // (the Remote's answers to commands: __wrap_parse_event)
// What a controller asking to join over Bluetooth got (the BTE_ wraps below): where a Balance Board that never shows stops.
volatile int queuesLent = 0;  // (controllers given their command queue by Falcon: __wrap_wiiuse_init_cmd_queue)
volatile u32 boardReports = 0;  // (report types the board sent, bit n for report 0x20 + n: __wrap_parse_event)
wiimote_t* boardRemote = nullptr;
volatile int boardStatus = -1;  // (the flags of the board's last status report: 2, an extension)
volatile int btEvents = 0, btRequests = 0, btLastClass = 0, btLastAnswer = 0, btKeyAsks = 0, btKeyRefused = 0, btNewKeys = 0, btDrops = 0, btLastDrop = 0;
wiimote_t* secondRemote = nullptr;  // (the same of the second player's)
wiimote_t* firstRemote = nullptr;  // (the first Remote's own, as libwiiuse sends to it: __wrap_wiiuse_io_write)
volatile int speakerSendsFailed = 0, commandSendsFailed = 0, lastSendError = 0;  // (__wrap_wiiuse_io_write: what Bluetooth refused)
extern "C" int wiiuse_io_write(wiimote_t* wm, ubyte* buf, int len);
extern "C" u8* hci_dev;  // (libogc's Bluetooth controller state, lwbt's struct hci_pcb)
volatile int speakerHeld = 0, speakerSentAll = 0, rumbleReports = 0;  // (speaker packets put off for want of room, and sent; motor reports sent)
// How many more reports the Bluetooth adapter takes now. libogc keeps no check of its own worth having: at 0 a report waits in one slot and
// the next is dropped (said to be sent), and the one that waits is sent at once anyway and the count, a u16, taken below 0 to 65535, after
// which nothing is held back and the adapter, flooded, stops sending anything to the Remote (Ty's 3rd-party Remote through passthrough,
// 2026-12-17: rumble and sound gone in play, buttons fine). ponytail: lwbt's hci_pcb read at its own offset (10, acl_max_pkt).
int bluetoothRoom() { return hci_dev != nullptr ? *reinterpret_cast<const volatile u16*>(hci_dev + 10) : 0; }
// Straight to Bluetooth, not through wiiuse_write_streamdata: that queues the packet behind libwiiuse's commands, which leave the queue only
// when the Remote acknowledges them, and the Remote never acknowledges speaker data. The first packet stuck there for good, and every command
// after it (the rest of the sound, the motor going on and off) with it.
void sendRemotePacket(syswd_t alarm, void*) {
    if (streamLeft <= 0 || speakerRemote == nullptr) {
        SYS_CancelAlarm(alarm);
        return;
    }
    if (bluetoothRoom() < 2) {  // (the last place left to the motor and libwiiuse's commands; the packet goes at the next tick, the sound late, not torn)
        speakerHeld = speakerHeld + 1;
        return;
    }
    static ubyte report[2 + kPacketBytes];
    report[0] = 0x18, report[1] = static_cast<ubyte>(kPacketBytes << 3 | ((speakerRemote->state & 0x80) != 0 ? 1 : 0));  // (the motor's bit rides along)
    std::memcpy(report + 2, const_cast<u8*>(streamAt), kPacketBytes);
    wiiuse_io_write(speakerRemote, report, sizeof report);
    speakerSentAll = speakerSentAll + 1;
    streamAt = streamAt + kPacketBytes, streamLeft = streamLeft - 1, streamSent = streamSent + 1;
}

void sendRemoteSound() {
    if (!remoteMixed) return;
    remoteMixed = false;
    const int sent = packetsSent();
    remotePackets -= sent;
    std::memmove(remotePcm, remotePcm + sent * kPacketSamples, static_cast<std::size_t>(remotePackets * kPacketSamples) * sizeof remotePcm[0]);
    remoteCoder[0] = remoteCoder[sent];
    remoteBuffer ^= 1;
    for (int p = 0; p < remotePackets; ++p) {
        remoteCoder[p + 1] = remoteCoder[p];
        WPAD_EncodeData(&remoteCoder[p + 1], WPAD_ENC_CONT, remotePcm + p * kPacketSamples, kPacketSamples, remoteData[remoteBuffer] + p * kPacketBytes);
    }
    // Packets the alarm sent while these were encoded are skipped, not sent again: sent again, from another decoder state, they put the
    // Remote's ADPCM decoder out of step with the encoder (crackle until it comes back).
    const u32 level = IRQ_Disable();
    const int late = std::min(static_cast<int>(streamSent) - sent, remotePackets);
    streamAt = remoteData[remoteBuffer] + late * kPacketBytes, streamLeft = remotePackets - late, streamSent = late;
    IRQ_Restore(level);
    if (remoteAlarm == 0) SYS_CreateAlarm(&remoteAlarm);
    static const timespec period = {0, 6666667};  // (150 a second: 40 samples at 6000)
    if (remotePackets > 0) SYS_SetPeriodicAlarm(remoteAlarm, &period, &period, sendRemotePacket, nullptr);
}

// Stopped by an alarm, not by the next frame: a click that opens a world holds the frame up for seconds.
void rumbleRemote(int milliseconds) {
    if (!remoteHeldUp || !controlSettings.rumble) return;
    const u64 until = gettime() + millisecs_to_ticks(milliseconds);
    if (until <= rumbleUntil) return;
    rumbleUntil = until;
    static const bool tell = std::getenv("FALCON_TEST_CONTROLS") != nullptr;
    if (tell) std::printf("[controls] rumble %d ms\n", milliseconds);
    if (rumbleAlarm == 0) SYS_CreateAlarm(&rumbleAlarm);
    const timespec after = {0, milliseconds * 1000000L};
    WPAD_Rumble(WPAD_CHAN_0, 1);
    SYS_SetAlarm(rumbleAlarm, &after, [](syswd_t, void*) { WPAD_Rumble(WPAD_CHAN_0, 0); }, nullptr);
}

// Every frame, `present`: a Remote answers, `inUse`: the selected scheme plays with it. The speaker on while it is wanted (a Remote that comes back, or one whose MotionPlus was switched, has it off again).
void tendRemote(bool present, bool inUse, double dt) {
    static double ask = 0.0;
    static int asked = 0;
    const bool want = inUse && controlSettings.speaker > 0.0;
    if (inUse != remoteHeldUp) ask = 0.0, asked = 0;
    remoteHeldUp = inUse;
    const bool on = WPAD_IsSpeakerEnabled(WPAD_CHAN_0) == WPAD_ERR_NONE;
    if (want && on && !remoteSpeakerOn) remoteCoder[0] = {}, remotePackets = 0, streamLeft = 0, remoteMixed = false;  // (its decoder starts afresh)
    if ((want && on) != remoteSpeakerOn) std::printf("[controls] Remote speaker %s\n", on ? "on" : "off");
    remoteSpeakerOn = want && on;
    if (want == on) {
        ask = 0.0, asked = 0;
    } else if (present && asked < 5 && (ask -= dt) <= 0.0) {
        ask = 2.0, ++asked;
        WPAD_ControlSpeaker(WPAD_CHAN_0, want ? 1 : 0);
    }
    sendRemoteSound();
    // What went wrong on the way to the Remote, as it does: sends Bluetooth refused, and a command at the head of libwiiuse's
    // queue that its answer has not taken away (nothing behind it, rumble included, goes out). ponytail: the queue's head read at
    // libwiiuse's own offsets (68 in the wiimote, 8 its report, 60 its state); move with libogc if it changes.
    static int failedSaid = 0;
    static const u8* headSaid = nullptr;
    static u64 lookedAt = 0;
    static bool stuckSaid = false;
    const int failed = speakerSendsFailed + commandSendsFailed;
    if (speakerRemote != nullptr && (failed != failedSaid || ticks_to_millisecs(gettime() - lookedAt) >= 2000)) {  // (a refusal at once; a stuck queue in 2 to 4 s)
        lookedAt = gettime();
        const u8* head = *reinterpret_cast<u8* const*>(reinterpret_cast<const u8*>(speakerRemote) + 68);
        const bool stuck = head != nullptr && head == headSaid && *reinterpret_cast<const int*>(head + 60) == 1;
        if (failed != failedSaid || stuck != stuckSaid)
            std::printf("[controls] Remote: Bluetooth refused %d speaker packets and %d commands (last error %d), room %d, %d packets held; queue %s %02x\n",
                        static_cast<int>(speakerSendsFailed), static_cast<int>(commandSendsFailed), static_cast<int>(lastSendError), bluetoothRoom(), static_cast<int>(speakerHeld),
                        stuck ? "stuck on report" : "moving, head", head ? head[8] : 0);
        failedSaid = failed, headSaid = head, stuckSaid = stuck;
        static int refusalsSaid = 0;
        if (remoteRefusals != refusalsSaid)
            refusalsSaid = remoteRefusals, std::printf("[controls] Remote: answered %d commands, refused %d (the last report %02x, error %d)\n", static_cast<int>(remoteAnswers),
                                                       refusalsSaid, static_cast<int>(refusedReport), static_cast<int>(refusedWhy));
        static bool lentSaid = false;
        if (!lentSaid) lentSaid = true, std::printf("[controls] %d of 6 controllers' command queues from Firecrest's heap\n", static_cast<int>(queuesLent));
        static int btSaid = 0;
        if (btEvents != btSaid)
            btSaid = btEvents, std::printf("[controls] Bluetooth: %d asked to join (last of class %06x, answer %d), %d keys asked, %d refused, %d new, %d dropped (last reason %02x)\n",
                                           static_cast<int>(btRequests), static_cast<int>(btLastClass), static_cast<int>(btLastAnswer), static_cast<int>(btKeyAsks),
                                           static_cast<int>(btKeyRefused), static_cast<int>(btNewKeys), static_cast<int>(btDrops), static_cast<int>(btLastDrop));
        // What went out, every 10 s that anything did: where a Remote that hears nothing loses it.
        static int sentSaid = 0, heldSaid = 0, rumbleSaid = 0, quiet = 0;
        if ((speakerSentAll != sentSaid || speakerHeld != heldSaid || falcon::rumbleReports != rumbleSaid) && ++quiet >= 5) {
            quiet = 0, sentSaid = speakerSentAll, heldSaid = speakerHeld, rumbleSaid = falcon::rumbleReports;
            std::printf("[controls] Remote: %d speaker packets sent, %d held, %d motor reports, room %d, %d commands answered\n", sentSaid, heldSaid, rumbleSaid, bluetoothRoom(),
                        static_cast<int>(remoteAnswers));
        }
    }
}

// ---- Wii MotionPlus, with a Nunchuk plugged into it ----
// libogc turns a MotionPlus on alone (mode 4): the Nunchuk behind it goes silent. Mode 5 sends both in turn. libogc's two calls that stand in
// the way are wrapped (--wrap, CMakeLists.txt): the write that picks the mode, with the check after it that only knows mode 4, and the
// reader of its packets, which cannot tell the two kinds apart. Kept as they come by the Bluetooth callback (an interrupt: no floating
// point there), taken apart once a frame.
std::uint8_t plusGyroBytes[6] = {}, plusNunchukBytes[6] = {};
bool plusGyroCame = false;
volatile u32 plusNunchukAt = 0;  // the retrace its last packet came at, plus 1 (0: none yet)
}  // namespace
volatile unsigned wiiFrames = 0;  // (frames begun: game.cpp's watchdog sees the game stop by it)
}  // namespace falcon
extern KThread* wiiGameThreads[16];
extern volatile int wiiGameThreadCount;

extern "C" {
// libogc's own Bluetooth callbacks, each passed through one of ours that counts what happened (said by tendRemote).
using ConnectionRequest = s8 (*)(void*, struct bd_addr*, u8*, u8);
using KeyRequest = s8 (*)(void*, struct bd_addr*);
using KeyNotification = s8 (*)(void*, struct bd_addr*, u8*);
using Disconnected = void (*)(struct bd_addr*, u8);
static ConnectionRequest connectionRequest;
static KeyRequest keyRequest;
static KeyNotification keyNotification;
static Disconnected disconnected;
static void btEvent() { falcon::btEvents = falcon::btEvents + 1; }
static s8 sawConnectionRequest(void* arg, struct bd_addr* who, u8* cod, u8 type) {
    const s8 answer = connectionRequest(arg, who, cod, type);
    falcon::btRequests = falcon::btRequests + 1, falcon::btLastClass = cod[0] | cod[1] << 8 | cod[2] << 16, falcon::btLastAnswer = answer, btEvent();
    return answer;
}
static s8 sawKeyRequest(void* arg, struct bd_addr* who) { return falcon::btKeyAsks = falcon::btKeyAsks + 1, btEvent(), keyRequest(arg, who); }
static s8 sawKeyNotification(void* arg, struct bd_addr* who, u8* key) { return falcon::btNewKeys = falcon::btNewKeys + 1, btEvent(), keyNotification(arg, who, key); }
static void sawDisconnect(struct bd_addr* who, u8 reason) {
    falcon::btDrops = falcon::btDrops + 1, falcon::btLastDrop = reason, btEvent();
    if (disconnected != nullptr) disconnected(who, reason);
}
void __real_BTE_SetConnectionRequestCallback(ConnectionRequest);
void __wrap_BTE_SetConnectionRequestCallback(ConnectionRequest cb) { connectionRequest = cb, __real_BTE_SetConnectionRequestCallback(cb != nullptr ? sawConnectionRequest : nullptr); }
void __real_BTE_SetLinkKeyRequestCallback(KeyRequest);
void __wrap_BTE_SetLinkKeyRequestCallback(KeyRequest cb) { keyRequest = cb, __real_BTE_SetLinkKeyRequestCallback(cb != nullptr ? sawKeyRequest : nullptr); }
void __real_BTE_SetLinkKeyNotificationCallback(KeyNotification);
void __wrap_BTE_SetLinkKeyNotificationCallback(KeyNotification cb) { keyNotification = cb, __real_BTE_SetLinkKeyNotificationCallback(cb != nullptr ? sawKeyNotification : nullptr); }
Disconnected __real_BTE_SetDisconnectCallback(Disconnected);
Disconnected __wrap_BTE_SetDisconnectCallback(Disconnected cb) { const Disconnected was = disconnected; disconnected = cb, __real_BTE_SetDisconnectCallback(sawDisconnect); return was; }
// libogc lets a controller join only if it is among the console's 10 registered ones, but Wii Fit keeps the Balance Board in
// its own slot: so the board is listed among them here, in memory only, and left out again whenever libogc saves the list.
s32 __real_CONF_GetPadDevices(conf_pads* pads);
s32 __wrap_CONF_GetPadDevices(conf_pads* pads) {
    const s32 result = __real_CONF_GetPadDevices(pads);
    const u8* board = pads->balance_board.bdaddr;
    bool listed = std::all_of(board, board + 6, [](u8 b) { return b == 0; });
    for (int i = 0; i < pads->num_registered && !listed; ++i) listed = std::memcmp(pads->registered[i].bdaddr, board, 6) == 0;
    if (result >= 0 && !listed && pads->num_registered < CONF_PAD_MAX_REGISTERED) pads->registered[pads->num_registered++] = pads->balance_board;
    return result;
}
s32 __real_CONF_SetPadDevices(const conf_pads* pads);
s32 __wrap_CONF_SetPadDevices(const conf_pads* pads) {
    conf_pads saved = *pads;
    saved.num_registered = 0;
    for (int i = 0; i < pads->num_registered; ++i)
        if (std::memcmp(pads->registered[i].bdaddr, pads->balance_board.bdaddr, 6) != 0) saved.registered[saved.num_registered++] = pads->registered[i];
    for (int i = saved.num_registered; i < CONF_PAD_MAX_REGISTERED; ++i) saved.registered[i] = {};
    return __real_CONF_SetPadDevices(&saved);
}
// libwiiuse takes an 18 KB command queue for each of the 6 controllers from libogc's 64 KB kernel heap, and leaves the queue unset
// when there is no room: from the 4th on (the Balance Board is the 5th) the first command read address 0 and the game froze, and an
// extension's handshake found no room for its 224 bytes either. Only the first Remote, whose speaker streams through its queue, keeps
// libwiiuse's; the others get a small one from Falcon's heap. ponytail: 32 commands, libwiiuse's is 256; more if one ever runs out.
void __real_wiiuse_init_cmd_queue(struct wiimote_t* wm);
void __wrap_wiiuse_init_cmd_queue(struct wiimote_t* wm) {
    if (wm->unid == WPAD_CHAN_0) return __real_wiiuse_init_cmd_queue(wm);
    constexpr u32 kCommands = 32, kCommandSize = 72;  // (libwiiuse's own command block)
    if (void* blocks = std::malloc(kCommands * kCommandSize))
        __lwp_queue_initialize(const_cast<lwp_queue*>(&wm->cmdq), blocks, kCommands, kCommandSize), falcon::queuesLent = falcon::queuesLent + 1;
}
s32 __real_BTE_LinkKeyRequestNegativeReply(struct bd_addr*);
s32 __wrap_BTE_LinkKeyRequestNegativeReply(struct bd_addr* who) { return falcon::btKeyRefused = falcon::btKeyRefused + 1, btEvent(), __real_BTE_LinkKeyRequestNegativeReply(who); }
void wiiuse_motion_plus_check(struct wiimote_t* wm, ubyte* data, uword len);
int __real_wiiuse_write_data(struct wiimote_t* wm, unsigned int address, ubyte* data, ubyte len, cmd_blk_cb done);
static int nunchukModeTries = 0;
static void nunchukModeCheck(struct wiimote_t* wm, ubyte* data, uword len) {
    if (data == nullptr) {  // (written: ask what is plugged in now)
        nunchukModeTries = 0;
    }
    // While it starts the MotionPlus answers zeros. libogc's check takes the first answer for a no, and shakes hands with the Nunchuk
    // instead, which turns the MotionPlus off again and leaves neither: ask until it has a name.
    if (data == nullptr || ((data[2] != 0xA4 || data[3] != 0x20 || (data[4] != 4 && data[4] != 5)) && ++nunchukModeTries < 400)) {
        wiiuse_read_data(wm, const_cast<ubyte*>(wm->motion_plus_id), 0x04A400FA, 6, nunchukModeCheck);
        return;
    }
    if (data[4] == 5) data[4] = 4;  // (the name of mode 5, as the check knows it)
    wiiuse_motion_plus_check(wm, data, len);
    if (nunchukModeTries >= 400) wiiuse_status(wm, nullptr);  // (none after all: what is plugged in is found again)
}
int __real_wiiuse_io_write(struct wiimote_t* wm, ubyte* buf, int len);
int wiiuse_io_write(struct wiimote_t* wm, ubyte* buf, int len);
int __wrap_wiiuse_io_write(struct wiimote_t* wm, ubyte* buf, int len) {
    if (wm != nullptr && wm->unid == WPAD_CHAN_0) falcon::firstRemote = wm;
    if (wm != nullptr && wm->unid == WPAD_CHAN_1) falcon::secondRemote = wm;
    const int r = __real_wiiuse_io_write(wm, buf, len);
    if (r < 0) {
        if (buf[0] == 0x18) falcon::speakerSendsFailed = falcon::speakerSendsFailed + 1;
        else falcon::commandSendsFailed = falcon::commandSendsFailed + 1;
        falcon::lastSendError = r;
    }
    return r;
}
// The motor straight to Bluetooth, asking no answer, as the speaker's packets go. libwiiuse queues it as a command that asks the Remote to
// answer, and every command behind it waits for that answer: a Remote that does not give one (Ty's 3rd-party Remote, 2026-12-17: the queue
// stuck on report 11 at the first rumble) had no rumble, and no speaker, from then on. The motor is a bit in every report, so this one is
// enough; libwiiuse's own reports carry it too (wiiuse_send_next_command, from the same state flag).
void __wrap_wiiuse_rumble(struct wiimote_t* wm, int status) {
    if (wm == nullptr) return;
    int& state = const_cast<int&>(wm->state);
    if (((state & 0x80) != 0) == (status != 0)) return;  // (0x80: the motor's flag)
    state ^= 0x80;
    if ((state & 0x18) != 0x18) return;  // (connected, and its handshake done, as libwiiuse's own checks)
    ubyte report[2] = {0x11, static_cast<ubyte>((wm->leds & 0xF0) | (status != 0 ? 1 : 0))};  // (the player lights as they are)
    wiiuse_io_write(wm, report, sizeof report);
    falcon::rumbleReports = falcon::rumbleReports + 1;
}
// The Remote's answer to a command (report 22: the report answered, then an error code, 0 for none), which libwiiuse does not look at:
// counted here, said by tendRemote. A speaker that takes its packets and plays nothing may have refused its setup.
void __real_parse_event(struct wiimote_t* wm);
void __wrap_parse_event(struct wiimote_t* wm) {
    const ubyte* event = reinterpret_cast<const ubyte*>(wm) + 708;  // ponytail: libwiiuse's event buffer at its own offset (the report, then its data)
    if (wm->unid == WPAD_BALANCE_BOARD && event[0] >= 0x20 && event[0] < 0x40) falcon::boardRemote = wm, falcon::boardReports = falcon::boardReports | 1u << (event[0] - 0x20);
    if (wm->unid == WPAD_BALANCE_BOARD && event[0] == 0x20) falcon::boardStatus = event[3];
    if (wm->unid == WPAD_CHAN_0 && event[0] == 0x22) {
        falcon::remoteAnswers = falcon::remoteAnswers + 1;
        if (event[4] != 0) falcon::remoteRefusals = falcon::remoteRefusals + 1, falcon::refusedReport = event[3], falcon::refusedWhy = event[4];
    }
    __real_parse_event(wm);
}
int __wrap_wiiuse_write_data(struct wiimote_t* wm, unsigned int address, ubyte* data, ubyte len, cmd_blk_cb done) {
    if ((address & 0xFFFFFF) == 0xA20001 && len == 7 && wm->unid == WPAD_CHAN_0) falcon::speakerRemote = wm;  // (the speaker's setup)
    if (address == 0x04A600FE && len == 1 && data[0] == 4) {
        ubyte mode = 5;
        return __real_wiiuse_write_data(wm, address, &mode, 1, nunchukModeCheck);
    }
    return __real_wiiuse_write_data(wm, address, data, len, done);
}
void __real_motion_plus_event(struct motion_plus_t* mp, ubyte* msg);
void __wrap_motion_plus_event(struct motion_plus_t* mp, ubyte* msg) {
    __real_motion_plus_event(mp, msg);
    const bool gyro = (msg[5] & 0x02) != 0;
    std::memcpy(gyro ? falcon::plusGyroBytes : falcon::plusNunchukBytes, msg, 6);
    if (gyro) falcon::plusGyroCame = true;
    else falcon::plusNunchukAt = falcon::retraces + 1;
}
}  // extern "C"

namespace falcon {
static_assert(pad::k2 == WPAD_BUTTON_2 && pad::k1 == WPAD_BUTTON_1 && pad::kB == WPAD_BUTTON_B && pad::kA == WPAD_BUTTON_A && pad::kMinus == WPAD_BUTTON_MINUS &&
              pad::kLeft == WPAD_BUTTON_LEFT && pad::kRight == WPAD_BUTTON_RIGHT && pad::kDown == WPAD_BUTTON_DOWN && pad::kUp == WPAD_BUTTON_UP && pad::kPlus == WPAD_BUTTON_PLUS &&
              pad::kZ == WPAD_NUNCHUK_BUTTON_Z && pad::kC == WPAD_NUNCHUK_BUTTON_C);
static_assert(pad::kClassicUp == WPAD_CLASSIC_BUTTON_UP && pad::kClassicLeft == WPAD_CLASSIC_BUTTON_LEFT && pad::kClassicZR == WPAD_CLASSIC_BUTTON_ZR &&
              pad::kClassicX == WPAD_CLASSIC_BUTTON_X && pad::kClassicA == WPAD_CLASSIC_BUTTON_A && pad::kClassicY == WPAD_CLASSIC_BUTTON_Y && pad::kClassicB == WPAD_CLASSIC_BUTTON_B &&
              pad::kClassicZL == WPAD_CLASSIC_BUTTON_ZL && pad::kClassicR == WPAD_CLASSIC_BUTTON_FULL_R && pad::kClassicPlus == WPAD_CLASSIC_BUTTON_PLUS &&
              pad::kClassicHome == WPAD_CLASSIC_BUTTON_HOME && pad::kClassicMinus == WPAD_CLASSIC_BUTTON_MINUS && pad::kClassicL == WPAD_CLASSIC_BUTTON_FULL_L &&
              pad::kClassicDown == WPAD_CLASSIC_BUTTON_DOWN && pad::kClassicRight == WPAD_CLASSIC_BUTTON_RIGHT);

// Never a "background" window (--capture asks for one on the PC): the picture is always on the TV and every swap already waits for
// the retrace, so the PC's 16 ms pacing of a hidden window would only add a retrace or two to each frame.
Window::Window(int, int, const std::string&, bool, bool, bool, GraphicsApi) : background_(false) {
    gl::load();
    wii::startVideo(kWidth, kHeight);
    VIDEO_SetPostRetraceCallback([](u32 count) { retraces = count; });
    PAD_Init();
    remoteSpeaker = playOnRemote, remoteRumble = rumbleRemote;
}
Window::~Window() {
    remoteSpeaker = nullptr, remoteRumble = nullptr;
    WPAD_Rumble(WPAD_CHAN_0, 0);
}
void Window::show() {}
bool Window::shouldClose() const { return closeRequested || SYS_ResetButtonDown(); }
void Window::requestClose() { closeRequested = true; }
// ---- what either player's controllers do while playing ----
struct PlayInput {
    u16 pad;           // the GameCube pad's buttons, its stick, and whether its triggers are pulled
    int sx, sy;
    bool r, l;
    double nx, ny;     // the Nunchuk's or the Classic Controller's stick
    bool classic;
};
static void playKeys(std::array<bool, 349>& keys, std::array<bool, 8>& buttons, const PlayInput& in, u32 acts, bool sneak, const BoardWalker::Move& walk) {
    const auto on = [&](u16 mask) { return (in.pad & mask) != 0; };
    const auto act = [&](PadAction a) { return (acts & PadMapper::bit(a)) != 0; };
    keys[87] = in.sy > 40 || in.ny > 0.4 || walk.forward;   // W
    keys[83] = in.sy < -40 || in.ny < -0.4 || walk.back;    // S
    keys[65] = in.sx < -40 || in.nx < -0.4 || walk.left;    // A
    keys[68] = in.sx > 40 || in.nx > 0.4 || walk.right;     // D
    keys[32] = on(PAD_BUTTON_A) || act(PadAction::Jump) || walk.jump;
    keys[340] = on(PAD_BUTTON_B) || act(PadAction::Sneak) || sneak;
    // (the Nunchuk has no stick click: pushed to the rim sprints. A Classic Controller sprints as LCE: forward twice, the game's own rule)
    keys[341] = on(PAD_TRIGGER_Z) || (!in.classic && in.ny > 0.92) || walk.sprint;
    keys[69] = on(PAD_BUTTON_X) || act(PadAction::Inventory);
    keys[81] = on(PAD_BUTTON_Y) || act(PadAction::Drop);
    keys[294] = on(PAD_BUTTON_UP) || act(PadAction::Camera);   // F5
    keys[67] = on(PAD_BUTTON_DOWN) || act(PadAction::Crafting);  // C: crafting (LCE has no offhand to swap to, which F was)
    keys[256] = on(PAD_BUTTON_START) || act(PadAction::Pause);
    keys[258] = act(PadAction::Players);  // Tab
    buttons[0] = in.r || act(PadAction::Attack);
    buttons[1] = in.l || act(PadAction::Use);
}
// Turning: about 270 degrees a second at the rim with the default sensitivity (0.15 degrees a pixel).
constexpr double kLookPixels = 1800.0;
static void turnBySticks(int cx, int cy, double lx, double ly, double dt, double& turnX, double& turnY) {
    turnX += (stickCurve(cx) + lx * std::abs(lx)) * kLookPixels * dt;
    turnY -= (stickCurve(cy) + ly * std::abs(ly)) * kLookPixels * dt;
}
// The Remote turns while it points outside the middle third, faster further out (squared, like the sticks): the
// pointer-at-the-edge turning of Wii shooters. ponytail: fixed box and speed; a setting when players want another.
static void turnByPointer(double x, double y, double dt, double& turnX, double& turnY) {
    const auto edge = [](double u) {  // u -1 .. 1 across the screen
        const double a = std::clamp((std::abs(u) - 0.33) / 0.62, 0.0, 1.0);
        return std::copysign(a * a, u);
    };
    turnX += edge(x / kWidth * 2.0 - 1.0) * kLookPixels * dt;
    turnY += edge(y / kHeight * 2.0 - 1.0) * kLookPixels * 0.6 * dt;
}

// Splitscreen's second player: the second Remote (with a Nunchuk, or a Classic Controller) and the GameCube pad in port 2. While playing it fills
// in secondPad; in a menu of theirs (secondPad.menu) pollEvents reads this in place of the first player's.
// ponytail: no gyro, Balance Board, speaker or motor for them, and a MotionPlus with a Nunchuk behind it is not read.
struct SecondHands {
    WPADData* remote = nullptr;
    bool nunchuk = false, classic = false;
    u16 pad = 0;
    u32 buttons = 0;
    double nx = 0.0, ny = 0.0, lx = 0.0, ly = 0.0;
};
static SecondHands readSecond(u32 padsThere, bool playing, double dt) {
    SecondHands now;
    u32 type = 0;
    now.remote = WPAD_Probe(WPAD_CHAN_1, &type) == WPAD_ERR_NONE ? WPAD_Data(WPAD_CHAN_1) : nullptr;
    // (the camera switched on as it connects, and its layout chosen again when what is plugged in changes: as the first Remote's in pollEvents)
    static bool was = false, layoutDue = false;
    if (now.remote != nullptr && !was) WPAD_SetDataFormat(WPAD_CHAN_1, WPAD_FMT_BTNS_ACC_IR), WPAD_SetVRes(WPAD_CHAN_1, kWidth, kHeight);
    was = now.remote != nullptr;
    static int extensionWas = -1;
    const int extension = now.remote != nullptr ? now.remote->exp.type : WPAD_EXP_NONE;
    if (extension != extensionWas || now.remote == nullptr) layoutDue = now.remote != nullptr;
    extensionWas = now.remote != nullptr ? extension : -1;
    if (layoutDue && secondRemote != nullptr && (secondRemote->state & 0x400) != 0 && ((secondRemote->state & 0x200) != 0) == (extension != WPAD_EXP_NONE))
        wiiuse_set_ir_mode(secondRemote), layoutDue = false;
    now.nunchuk = extension == WPAD_EXP_NUNCHUK, now.classic = extension == WPAD_EXP_CLASSIC;
    now.pad = PAD_ButtonsHeld(1);
    now.buttons = now.remote != nullptr ? now.remote->btns_h : 0;
    if (!now.nunchuk && !now.classic) now.buttons &= 0xFFFF;
    if (now.nunchuk) stick(now.remote->exp.nunchuk.js, now.nx, now.ny);
    if (now.classic) {
        stick(now.remote->exp.classic.ljs, now.nx, now.ny), stick(now.remote->exp.classic.rjs, now.lx, now.ly);
        if (now.remote->exp.classic.l_shoulder > 0.5f) now.buttons |= pad::kClassicL;
        if (now.remote->exp.classic.r_shoulder > 0.5f) now.buttons |= pad::kClassicR;
    }
    static PadMapper mapper;
    static SneakLatch latch;
    static bool playingWas = false;
    static u16 padIgnoredNow = 0;  // (held when play or a menu began: they count once let go)
    static u32 ignoredNow = 0, actsBefore = 0;
    static u16 padBefore = 0;
    if (playing != playingWas) playingWas = playing, padIgnoredNow = now.pad, ignoredNow = now.buttons, mapper.reset(), latch.reset();
    padIgnoredNow &= now.pad, ignoredNow &= now.buttons;
    now.pad &= static_cast<u16>(~padIgnoredNow), now.buttons &= ~ignoredNow;
    SecondPad& out = secondPad;
    out.present = now.remote != nullptr || (padsThere & 2) != 0;
    std::array<bool, 349> keys{};
    std::array<bool, 8> clicks{};
    if (playing) {
        const u32 acts = mapper.update(now.classic ? ControlScheme::Classic : ControlScheme::Standard, now.buttons);
        const u32 started = acts & ~std::exchange(actsBefore, acts);
        const u16 padStarted = now.pad & static_cast<u16>(~std::exchange(padBefore, now.pad));
        const bool sneakTap = (acts & PadMapper::bit(PadAction::SneakToggle)) != 0;
        const bool r = (now.pad & PAD_TRIGGER_R) != 0 || PAD_TriggerR(1) > 90, l = (now.pad & PAD_TRIGGER_L) != 0 || PAD_TriggerL(1) > 90;
        playKeys(keys, clicks, {now.pad, PAD_StickX(1), PAD_StickY(1), r, l, now.nx, now.ny, now.classic}, acts, sneakKeyToggles ? sneakTap : latch.update(sneakTap, dt), {});
        out.wheel += ((started & PadMapper::bit(PadAction::HotbarLeft)) != 0 || (padStarted & PAD_BUTTON_LEFT) != 0) -
                     ((started & PadMapper::bit(PadAction::HotbarRight)) != 0 || (padStarted & PAD_BUTTON_RIGHT) != 0);
        turnBySticks(PAD_SubStickX(1), PAD_SubStickY(1), now.lx, now.ly, dt, out.lookX, out.lookY);
        out.freeAim = now.remote != nullptr && !now.classic;
        if (out.freeAim && now.remote->ir.valid) {
            const double x = std::clamp<double>(now.remote->ir.x, 0.0, kWidth - 1.0);
            double y = std::clamp<double>(now.remote->ir.y, 0.0, kHeight - 1.0);
            if (splitHalves) y = inOwnHalf(y, kHeight, 1);
            turnByPointer(x, y, dt, out.lookX, out.lookY);
            out.aimX = x / (kWidth - 1) * 2.0 - 1.0, out.aimY = y / (kHeight - 1) * 2.0 - 1.0;
        }
        static const bool tell = std::getenv("FALCON_TEST_CONTROLS") != nullptr;
        for (std::size_t k = 0; k < keys.size(); ++k) {
            if (keys[k] == out.keys[k]) continue;
            if (keys[k] && out.pressed.size() < 16) out.pressed.push_back(static_cast<int>(k));
            if (tell) std::printf("[controls] second player: key %d %s\n", static_cast<int>(k), keys[k] ? "down" : "up");
        }
        for (std::size_t b = 0; tell && b < clicks.size(); ++b)
            if (clicks[b] != out.buttons[b]) std::printf("[controls] second player: button %d %s\n", static_cast<int>(b), clicks[b] ? "down" : "up");
    } else {
        out.lookX = out.lookY = 0.0, out.wheel = 0, out.pressed.clear();
    }
    out.keys = keys, out.buttons = clicks;
    return now;
}

void Window::pollEvents() {
    wiiFrames = wiiFrames + 1;
    WPAD_ScanPads();
    const u32 padsThere = PAD_ScanPads();
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::min(0.1, std::chrono::duration<double>(now - padLast).count());
    padLast = now;
    const bool playing = captured_;
    u16 held = PAD_ButtonsHeld(0);
    u32 type = 0;
    WPADData* remote = WPAD_Probe(WPAD_CHAN_0, &type) == WPAD_ERR_NONE ? WPAD_Data(WPAD_CHAN_0) : nullptr;
    // The pointer needs the camera's data. libogc keeps a data format only for a controller already connected, and gives one that connects
    // later buttons only, camera off: set each time one comes (a real Remote often connects after the game starts; Dolphin's emulated one
    // is there from boot, so it alone always pointed).
    static bool remoteWas = false;
    if (remote != nullptr && !remoteWas) WPAD_SetDataFormat(WPAD_CHAN_0, WPAD_FMT_BTNS_ACC_IR), WPAD_SetVRes(WPAD_CHAN_0, kWidth, kHeight);
    remoteWas = remote != nullptr;
    for (int i = 0; i < 4; ++i) {  // (the HOME Menu's: a full battery reads about 200)
        u32 kind = 0;
        remoteBattery[static_cast<std::size_t>(i)] = WPAD_Probe(i, &kind) == WPAD_ERR_NONE ? std::min(4, (WPAD_BatteryLevel(i) + 49) / 50) : -1;
    }
    const ControlScheme scheme = controlSettings.scheme;
    // What is plugged into the Remote. A MotionPlus that is on stands in front of the Nunchuk and speaks for it.
    const int extension = remote != nullptr ? remote->exp.type : WPAD_EXP_NONE;
    const bool motionPlus = extension == EXP_MOTION_PLUS;
    // The camera's data comes in one layout with an extension plugged in and another without, chosen as it is switched on. Switched on as the
    // Remote connects, before the Nunchuk has said what it is, it took the one without, and the pointer read the Nunchuk's reports wrong
    // (Ty's Remote Plus, 2026-12-17: jumpy until the Nunchuk was plugged in again). Chosen again whenever what is plugged in changes, once
    // the camera is on (libwiiuse ignores it before) and libwiiuse's own flag agrees on an extension (0x400 the camera, 0x200 an extension).
    static int extensionWas = -1;
    static bool layoutDue = false;
    if (extension != extensionWas || remote == nullptr) layoutDue = remote != nullptr;
    extensionWas = remote != nullptr ? extension : -1;
    if (layoutDue && firstRemote != nullptr && (firstRemote->state & 0x400) != 0 && ((firstRemote->state & 0x200) != 0) == (extension != WPAD_EXP_NONE))
        wiiuse_set_ir_mode(firstRemote), layoutDue = false;
    MotionPlusPacket plusGyro, plusNunchuk;
    if (motionPlus) {
        std::uint8_t g[6], n[6];
        const u32 level = IRQ_Disable();
        std::memcpy(g, plusGyroBytes, 6), std::memcpy(n, plusNunchukBytes, 6);
        const bool came = plusGyroCame;
        IRQ_Restore(level);
        if (came) plusGyro = decodeMotionPlus(g);
        plusNunchuk = decodeMotionPlus(n);
    } else {
        plusGyroCame = false, plusNunchukAt = 0;
    }
    const bool throughPlus = motionPlus && plusNunchukAt != 0 && retraces + 1 - plusNunchukAt < 30;
    bool nunchuk = extension == WPAD_EXP_NUNCHUK || throughPlus, classic = extension == WPAD_EXP_CLASSIC;
    tendRemote(remote != nullptr, remote != nullptr && !classic && scheme != ControlScheme::Classic, dt);
    u32 rHeld = remote != nullptr ? remote->btns_h : 0;
    if (throughPlus) rHeld = (rHeld & 0xFFFF) | (plusNunchuk.c ? pad::kC : 0) | (plusNunchuk.z ? pad::kZ : 0);
    if (!nunchuk && !classic) rHeld &= 0xFFFF;
    if (classic) {  // (the first Classic Controller's L and R travel: half way counts, not only the click at the end)
        if (remote->exp.classic.l_shoulder > 0.5f) rHeld |= pad::kClassicL;
        if (remote->exp.classic.r_shoulder > 0.5f) rHeld |= pad::kClassicR;
    }
    // The MotionPlus is on only while the scheme points with it: it takes the place of whatever else is plugged in. A Remote without one
    // never answers (the sensor bar points), and each asking drops the Nunchuk for a moment: three times, then not before a menu opens.
    const bool wantGyro = controlSettings.gyro && scheme != ControlScheme::Classic;
    static double gyroAsk = 0.0;
    static int gyroAsked = 0;
    static bool gyroWanted = false;
    if (remote == nullptr || wantGyro == motionPlus || wantGyro != gyroWanted || (padPlaying && !playing)) gyroAsk = 0.0, gyroAsked = 0;
    gyroWanted = wantGyro;
    if (remote != nullptr && wantGyro != motionPlus && gyroAsked < 3 && (gyroAsk -= dt) <= 0.0) {
        gyroAsk = 3.0, ++gyroAsked;
        WPAD_SetMotionPlus(WPAD_CHAN_0, wantGyro ? 1 : 0);
    }
    if (playing != padPlaying) {
        padPlaying = playing;
        padIgnored = held;
        remoteIgnored = rHeld;
        padMapper.reset(), sneakLatch.reset();
        gyroX = gyroY = 0.0;
        menuStick.waitForRest();
        if (!playing) cursorX = placedX, cursorY = placedY;  // (the menu's first button: focusFirst put it there while play still moved it)
    }
    if (padCaptureScheme >= 0) {  // (Controller Mapping takes the next button: no menu gets it, now or while it stays down)
        padHeld = (padCaptureScheme == static_cast<int>(ControlScheme::Classic) ? classic : nunchuk) ? rHeld : rHeld & 0xFFFF;
        padIgnored = held, remoteIgnored = rHeld;
    }
    padIgnored &= held;
    held &= static_cast<u16>(~padIgnored);
    remoteIgnored &= rHeld;
    rHeld &= ~remoteIgnored;
    const SecondHands second = readSecond(padsThere, playing, dt);
    const bool theirs = !playing && secondPad.menu;  // (the second player's menu: their controllers work it)
    if (theirs) held = second.pad, rHeld = second.buttons, nunchuk = second.nunchuk, classic = second.classic;
    const u32 rPressed = rHeld & ~remoteHeld;
    remoteHeld = rHeld;
    const auto rOn = [&](u32 mask) { return (rHeld & mask) != 0; };
    const auto nOn = [&](u32 mask) { return nunchuk && rOn(mask); };  // (the Nunchuk's and the Classic Controller's buttons share their bits)
    const auto cOn = [&](u32 mask) { return classic && rOn(mask); };
    // The walking stick (the Nunchuk's or the Classic Controller's left) and the looking one, and where the Remote points, in TV
    // pixels (-1: off the screen).
    double nx = 0.0, ny = 0.0, lx = 0.0, ly = 0.0;
    if (theirs) {
        nx = second.nx, ny = second.ny, lx = second.lx, ly = second.ly;
    } else if (throughPlus) {
        nx = plusNunchuk.stickX, ny = plusNunchuk.stickY;
        if (std::hypot(nx, ny) < 0.15) nx = ny = 0.0;
    } else if (extension == WPAD_EXP_NUNCHUK) {
        stick(remote->exp.nunchuk.js, nx, ny);
    } else if (classic) {
        stick(remote->exp.classic.ljs, nx, ny);
        stick(remote->exp.classic.rjs, lx, ly);
    }
    // The gyro, as a pointer: turning the Remote moves it, its sides and up first (the MotionPlus counts left and down as more).
    double turnX = 0.0, turnY = 0.0;  // of half the screen, this frame
    if (std::exchange(calibrateGyroRequested, false)) gyroRest.reset();  // (the Controls menu: learnt again the next time the Remote is held still)
    if (std::exchange(recentreGyroRequested, false)) gyroX = gyroY = 0.0;
    if (plusGyro.gyro && wantGyro) {
        double pitch = plusGyro.pitch, yaw = plusGyro.yaw;
        gyroRest.update(pitch, yaw, dt);
        const double half = gyroHalfScreenDegrees(controlSettings.gyroSpeed);
        turnX = -yaw * dt / half, turnY = pitch * dt / half;
        if (controlSettings.gyroMirror) turnX = -turnX;
        gyroX = std::clamp(gyroX + turnX, -1.0, 1.0), gyroY = std::clamp(gyroY + turnY, -1.0, 1.0);  // (pushed past the edge it stays: turning back is felt at once)
    }
    if (theirs) turnX = turnY = 0.0;
    const bool byGyro = motionPlus && wantGyro && !theirs;
    // The Balance Board, weighed whatever the screen shows, so it is ready when play starts.
    // Known as a board by libwiiuse's own word (WPAD_Probe's extension). It gets a data format as soon as it answers, as the Remote does
    // (the board's command queue is Falcon's: __wrap_wiiuse_init_cmd_queue).
    u32 boardType = 0;
    const s32 boardProbe = WPAD_Probe(WPAD_BALANCE_BOARD, &boardType);
    static bool boardWas = false;
    if (boardProbe == WPAD_ERR_NONE && !boardWas) WPAD_SetDataFormat(WPAD_BALANCE_BOARD, WPAD_FMT_BTNS_ACC_IR);
    boardWas = boardProbe == WPAD_ERR_NONE;
    WPADData* boardData = boardProbe == WPAD_ERR_NONE ? WPAD_Data(WPAD_BALANCE_BOARD) : nullptr;
    const bool board = boardData != nullptr && boardType == WPAD_EXP_WIIBOARD;
    static int boardSaid = 1 << 30;
    static u32 boardStateSaid = 0, boardReportsSaid = 0;
    static int boardStatusSaid = -1;
    const u32 boardState = boardRemote != nullptr ? boardRemote->state : 0;
    if (const int seen = boardProbe * 1000 + static_cast<int>(boardType) * 10 + (boardData != nullptr ? boardData->exp.type % 10 : 9);
        seen != boardSaid || boardState != boardStateSaid || boardReports != boardReportsSaid || boardStatus != boardStatusSaid)
        boardSaid = seen, boardStateSaid = boardState, boardReportsSaid = boardReports, boardStatusSaid = boardStatus,
        std::printf("[controls] board channel: probe %d, extension %u, data extension %d; state %x, reports %x, status %d\n", static_cast<int>(boardProbe),
                    static_cast<unsigned>(boardType), boardData != nullptr ? static_cast<int>(boardData->exp.type) : -1, static_cast<unsigned>(boardState),
                    static_cast<unsigned>(boardReportsSaid), boardStatusSaid);
    if (std::exchange(calibrateBoardRequested, false) || !board) boardWalker.reset();
    BoardWalker::Move walk;
    if (board && scheme == ControlScheme::Active) {
        const wii_board_t& w = boardData->exp.wb;
        walk = boardWalker.update(w.tl, w.tr, w.bl, w.br, dt, controlSettings.lean, controlSettings.hop);
    }
    const ControlStatus before = std::exchange(controlStatus, {nunchuk, classic, motionPlus, board, boardWalker.ready(), byGyro && !gyroRest.known()});
    static int schemeBefore = -1;
    if (schemeBefore != static_cast<int>(scheme) || std::memcmp(&before, &controlStatus, sizeof before) != 0) {
        schemeBefore = static_cast<int>(scheme);
        std::printf("[controls] %s: remote %d, nunchuk %d, classic %d, motionplus %d, board %d (weighed %d)\n", controlSchemeName(scheme), remote != nullptr, nunchuk, classic, motionPlus, board,
                    boardWalker.ready());
    }
    const WPADData* const points = theirs ? second.remote : remote;
    const bool pointing = points != nullptr && points->ir.valid && !byGyro && !(playing && scheme == ControlScheme::Classic);
    const double irX = pointing ? std::clamp<double>(points->ir.x, 0.0, kWidth - 1.0) : -1.0, irY = pointing ? std::clamp<double>(points->ir.y, 0.0, kHeight - 1.0) : -1.0;
    const int port = theirs ? 1 : 0;
    const u16 pressed = PAD_ButtonsDown(port) & held;
    const int sx = PAD_StickX(port), sy = PAD_StickY(port), cx = PAD_SubStickX(port), cy = PAD_SubStickY(port);
    const bool r = (held & PAD_TRIGGER_R) != 0 || PAD_TriggerR(0) > 90, l = (held & PAD_TRIGGER_L) != 0 || PAD_TriggerL(0) > 90;

    std::array<bool, 349> keys{};
    std::array<bool, 8> buttons{};
    int wheelBy = 0;  // (playing) the hotbar's slots to move by, up the wheel
    const auto on = [&](u16 mask) { return (held & mask) != 0; };
    if (playing) {
        // The scheme's extension only: a Classic Controller's bits would read as a Nunchuk's.
        const bool extends = scheme == ControlScheme::Classic ? classic : nunchuk;
        const u32 acts = padMapper.update(scheme, extends ? rHeld : rHeld & 0xFFFF);
        const auto act = [&](PadAction a) { return (acts & PadMapper::bit(a)) != 0; };
        if (!extends) nx = ny = lx = ly = 0.0;
        const bool sneakTap = act(PadAction::SneakToggle);
        const bool sneak = sneakKeyToggles ? sneakTap : sneakLatch.update(sneakTap, dt, sneakOnlyHeld);  // (with the game's own toggle on, a press is enough)
        static u32 actsBefore = 0;
        const u32 started = acts & ~actsBefore;
        actsBefore = acts;
        if (act(PadAction::Recentre)) gyroX = gyroY = 0.0;
        wheelBy = ((started & PadMapper::bit(PadAction::HotbarLeft)) ? 1 : 0) - ((started & PadMapper::bit(PadAction::HotbarRight)) ? 1 : 0);

        playKeys(keys, buttons, {held, sx, sy, r, l, nx, ny, classic}, acts, sneak, walk);
        turnBySticks(cx, cy, lx, ly, dt, lookX, lookY);
        cursorX = irX, cursorY = splitHalves && irY >= 0.0 ? inOwnHalf(irY, kHeight, 0) : irY;
        if (byGyro) cursorX = (gyroX * 0.5 + 0.5) * (kWidth - 1), cursorY = (gyroY * 0.5 + 0.5) * (kHeight - 1);
        if (cursorX >= 0.0) {
            turnByPointer(cursorX, cursorY, dt, lookX, lookY);
            aimX = cursorX / (kWidth - 1) * 2.0 - 1.0, aimY = cursorY / (kHeight - 1) * 2.0 - 1.0;
        }  // (the crosshair is where the cursor is, or stays where it was while the Remote points off the screen: -1)
        freeAim = scheme != ControlScheme::Classic;
    } else {
        constexpr double kPointer = 420.0;  // TV pixels a second at the rim
        const auto way = [](double curved) { return std::copysign(std::sqrt(std::abs(curved)), curved); };
        const MenuStick::Out push = menuStick.update(std::clamp(way(stickCurve(sx)) + nx, -1.0, 1.0), std::clamp(way(stickCurve(sy)) + ny, -1.0, 1.0),
                                                     (scheme == ControlScheme::Classic || classic) && !stickGlides);
        const double mx = push.x * std::abs(push.x), my = push.y * std::abs(push.y);
        stickPushed = std::hypot(mx, my) > 0.0;
        cursorX = std::clamp(cursorX + mx * kPointer * dt + turnX * kWidth / 2, 0.0, kWidth - 1.0);
        cursorY = std::clamp(cursorY - my * kPointer * dt + turnY * kHeight / 2, 0.0, kHeight - 1.0);
        if (stickPushed) pointerPlaced = true, irPlacedX = irX, irPlacedY = irY;
        if (pointing && pointerPlaced) {
            if (irPlacedX < 0.0) irPlacedX = irX, irPlacedY = irY;
            pointerPlaced = std::hypot(irX - irPlacedX, irY - irPlacedY) <= 24.0;
        }
        if (pointing && !pointerPlaced) cursorX = irX, cursorY = irY;
        const bool quick = rOn(pad::k1) || cOn(pad::kClassicX);
        buttons[0] = on(PAD_BUTTON_A) || rOn(pad::kA) || cOn(pad::kClassicA) || quick;
        buttons[1] = on(PAD_BUTTON_Y) || rOn(pad::k2) || cOn(pad::kClassicY);
        keys[340] = on(PAD_TRIGGER_Z) || quick || cOn(pad::kClassicL);  // (shift held while it clicks, a quick move; with Tab, the tab before)
        const bool start = on(PAD_BUTTON_START) || rOn(pad::kPlus) || cOn(pad::kClassicPlus), minus = rOn(pad::kMinus) || cOn(pad::kClassicMinus);
        keys[256] = on(PAD_BUTTON_B) || rOn(pad::kB) || cOn(pad::kClassicB) || (start && !padTyping);
        keys[257] = start && padTyping;  // (the keyboard's tick)
        keys[280] = minus && padTyping;  // (its Shift)
        keys[69] = on(PAD_BUTTON_X);
        keys[258] = on(PAD_TRIGGER_R) || (rOn(pad::kMinus) && !padTyping) || cOn(pad::kClassicR) || cOn(pad::kClassicL);  // Tab: the next tab of a menu (LCE's bumpers)
        keys[262] = on(PAD_BUTTON_RIGHT) || rOn(pad::kRight) || cOn(pad::kClassicRight) || push.key == 262;
        keys[263] = on(PAD_BUTTON_LEFT) || rOn(pad::kLeft) || cOn(pad::kClassicLeft) || push.key == 263;
        keys[264] = on(PAD_BUTTON_DOWN) || rOn(pad::kDown) || cOn(pad::kClassicDown) || push.key == 264;
        keys[265] = on(PAD_BUTTON_UP) || rOn(pad::kUp) || cOn(pad::kClassicUp) || push.key == 265;
    }
    keys[268] = rOn(WPAD_BUTTON_HOME) || cOn(pad::kClassicHome);  // HOME: the HOME Menu
    irNowX = irX, irNowY = irY;
    simKeys_[340] = keys[340] != padKeys[340] ? keys[340] : simKeys_[340];  // (shift first: the keys pressed with it carry it)
    for (std::size_t k = 0; k < keys.size(); ++k) {
        if (keys[k] == padKeys[k]) continue;
        padKeys[k] = keys[k];
        simKeys_[k] = keys[k];
        static const bool tell = std::getenv("FALCON_TEST_CONTROLS") != nullptr;  // (a test aid: what the controllers press, in game.txt)
        if (tell) std::printf("[controls] %s key %d %s\n", playing ? "play" : "menu", static_cast<int>(k), keys[k] ? "down" : "up");
        if (onKey) onKey(static_cast<int>(k), keys[k] ? 1 : 0, simKeys_[340] ? 1 : 0);  // (GLFW_MOD_SHIFT)
    }
    for (int k = 262; k <= 265; ++k) {  // a held arrow repeats (GLFW_REPEAT), as a keyboard's does
        double& t = arrowHeld[k - 262];
        const double before = t;
        t = keys[k] ? t + dt : 0.0;
        if (keys[k] && t >= 0.35 && onKey && std::floor((t - 0.35) / 0.07) != std::floor((before - 0.35) / 0.07)) onKey(k, 2, 0);
    }
    for (std::size_t b = 0; b < buttons.size(); ++b) {
        if (buttons[b] == padButtons[b]) continue;
        padButtons[b] = buttons[b];
        simButtons_[b] = buttons[b];
        if (std::getenv("FALCON_TEST_CONTROLS") != nullptr) std::printf("[controls] %s button %d %s at %.0f, %.0f\n", playing ? "play" : "menu", static_cast<int>(b), buttons[b] ? "down" : "up", cursorX, cursorY);
        if (onMouseButton) onMouseButton(static_cast<int>(b), buttons[b] ? 1 : 0);
    }
    if (static const bool tell = std::getenv("FALCON_TEST_CONTROLS") != nullptr; tell && retraces % 60 < 1)
        std::printf("[controls] pointer %.0f, %.0f, look %.0f, %.0f, gyro pitch %.1f yaw %.1f; camera %s %.0f, %.0f, dots %d, stick %.2f, %.2f\n", cursorX, cursorY, lookX, lookY, plusGyro.pitch,
                    plusGyro.yaw, remote == nullptr ? "none" : remote->ir.valid ? "on" : "off", remote ? remote->ir.x : 0.0f, remote ? remote->ir.y : 0.0f, remote ? remote->ir.num_dots : 0, nx, ny);
    if (onScroll) {
        if (playing) {  // (the wheel up is the slot to the left)
            if ((pressed & PAD_BUTTON_LEFT) || wheelBy > 0) onScroll(0.0, 1.0);
            if ((pressed & PAD_BUTTON_RIGHT) || wheelBy < 0) onScroll(0.0, -1.0);
        } else {
            static double wheel = 0.0;
            wheel += (stickCurve(cy) + ly * std::abs(ly)) * 8.0 * dt;  // up to 8 notches a second
            while (wheel >= 1.0) wheel -= 1.0, onScroll(0.0, 1.0);
            while (wheel <= -1.0) wheel += 1.0, onScroll(0.0, -1.0);
            if (nunchuk && (rPressed & pad::kC)) onScroll(0.0, 1.0);
            if (nunchuk && (rPressed & pad::kZ)) onScroll(0.0, -1.0);
        }
    }
}
// What the frames of the last 600 cost, by part (FramePart), and the slowest of them.
static void logFrames(const FramePart::Millis& now) {
    static FramePart::Millis total{}, slowest{};
    static float slowestMillis = 0.0f, slowestGui = 0.0f;  // (the screen's own worst: a menu that opens may not be in the slowest frame of all)
    float whole = 0.0f;
    for (std::size_t i = 0; i < now.size(); ++i) total[i] += now[i], whole += now[i];
    if (whole > slowestMillis) slowestMillis = whole, slowest = now;
    slowestGui = std::max(slowestGui, now[FramePart::kGui]);
    static int frames = 0;
    if (++frames % 600 != 0) return;
    const wii::FrameTimes t = wii::takeFrameTimes();
    const auto parts = [](const FramePart::Millis& m, float by) {
        std::string s;
        char one[48];
        for (std::size_t i = 0; i < m.size(); ++i)
            if (m[i] / by >= 0.05f) std::snprintf(one, sizeof one, " %s %.1f", FramePart::kNames[i], static_cast<double>(m[i] / by)), s += one;
        return s;
    };
    std::printf("[frames] on the TV for 1 retrace %d, 2: %d, 3: %d, 4: %d, 5: %d, 6+: %d; late for the CPU %d, the GPU %d\n", t.held[0], t.held[1], t.held[2], t.held[3], t.held[4],
                t.held[5], t.lateCpu, t.lateGpu);
    std::printf("[frames] ms each:%s; slowest %.0f:%s; the most gui in a frame %.1f\n", parts(total, 600.0f).c_str(), static_cast<double>(slowestMillis), parts(slowest, 1.0f).c_str(),
                static_cast<double>(slowestGui));
    total = slowest = {};
    slowestMillis = slowestGui = 0.0f;
}

void Window::swapBuffers() {
    {
        const FramePart part(FramePart::kWait);
        const u64 before = gettime();
        wii::present();  // (waits until the frame before is on the TV)
        // The main thread is above the game's threads (smooth frames), so they run only while it waits. A world being read gets most of the
        // time (its screen moves at 10 a second). In play frames come first, but a chunk worker with work is owed a quarter of the time: with
        // the CPU a frame ahead of the TV, frames that all come late never wait, and no chunk would be made again.
        bool busy = false;
        for (int i = 0; i < wiiGameThreadCount && !busy; ++i) busy = wiiGameThreads[i]->state == KTHR_STATE_RUNNING;
        if (busy && wii::loadingWorld)
            while (static_cast<s32>(retraces - lastFrameRetrace) < 6) VIDEO_WaitVSync();
        static u64 lastEnd = 0;
        static float owed = 0.0f;
        const u64 now = gettime();
        const float waited = static_cast<float>(ticks_to_microsecs(now - before)) / 1000.0f, frame = lastEnd != 0 ? static_cast<float>(ticks_to_microsecs(now - lastEnd)) / 1000.0f : 0.0f;
        owed = busy ? std::clamp(owed + frame * 0.25f - waited, -8.0f, 16.0f) : 0.0f;
        if (owed >= 4.0f) {
            KThreadSleepMs(static_cast<s32>(owed));
            owed = 0.0f;
        }
        lastEnd = gettime();
        lastFrameRetrace = retraces;
    }
    logFrames(FramePart::take());
    static int frames = 0;
    if (++frames % 600 == 0) {
        double textureMB = 0, bufferMB = 0;
        wii::memoryUse(textureMB, bufferMB);
        std::printf("[gx] %ld draws skipped in 600 frames (programs the Wii does not draw yet); textures %.1f MB, buffers %.1f MB\n", wii::takeSkippedDraws(), textureMB, bufferMB);
    }
}
void Window::framebufferSize(int& width, int& height) const {
    width = kWidth;
    height = kHeight;
}
void Window::windowSize(int& width, int& height) const { framebufferSize(width, height); }
void Window::cursorPosition(double& x, double& y) const {
    x = cursorX;
    y = cursorY;
}
void Window::setCursorPosition(double x, double y) {
    cursorX = placedX = std::clamp(x, 0.0, kWidth - 1.0);
    cursorY = placedY = std::clamp(y, 0.0, kHeight - 1.0);
    pointerPlaced = true, irPlacedX = irNowX, irPlacedY = irNowY;
}
void Window::setCursor(CursorType type) { currentCursor_ = type; }
void Window::setIcon(const std::vector<Image>&) {}
void Window::setIconFromExecutable() {}
void Window::setFullscreen(bool) {}
void Window::setVsync(bool vsync) { vsync_ = vsync; }
bool Window::shiftDown() const { return keyDown(340) || keyDown(344); }  // (GLFW_KEY_LEFT_SHIFT, GLFW_KEY_RIGHT_SHIFT)
bool Window::keyDown(int glfwKey) const {
    return glfwKey >= 0 && glfwKey < static_cast<int>(simKeys_.size()) && simKeys_[static_cast<std::size_t>(glfwKey)];
}
bool Window::mouseDown(int glfwButton) const {
    return glfwButton >= 0 && glfwButton < static_cast<int>(simButtons_.size()) && simButtons_[static_cast<std::size_t>(glfwButton)];
}
void Window::setCursorCaptured(bool captured) { captured_ = captured; }
void Window::takeCursorDelta(double& dx, double& dy) {
    dx = lookX;
    dy = lookY;
    lookX = lookY = 0.0;
}
bool Window::focused() const { return true; }
bool Window::minimized() const { return false; }
void Window::openFolder(const std::string&) {}

}  // namespace falcon

// ---- threads: above the main thread ----
// libogc runs threads strictly by priority (no time slices), and a KThread priority is higher the LOWER it is (0 the highest, 127
// the lowest: LWP_CreateThread's are the other way round). libogc makes every std::thread at 127, the lowest. The game's threads
// are put at 40 and the main thread below them (game.cpp: 45): a frame takes longer than the TV's, so the main thread never waits
// for one, and a chunk worker below it only ran while a frame waited for the GPU. The workers wait often enough (for jobs, for the
// card) to leave the main thread its frames. While a thread is made, the thread making it is lifted to 0, so the new thread cannot
// take over before it is lowered.
#include <tuxedo/thread.h>

// The game's threads, for game.cpp's sampler (sd:/falcon/sample).
KThread* wiiGameThreads[16];
volatile int wiiGameThreadCount = 0;

// Every sqrt() of the program (--wrap, CMakeLists.txt): square_root.hpp.
extern "C" double __real_sqrt(double x);
extern "C" double __wrap_sqrt(double x) {
    if (!(x > 1e-200 && x < 1e200)) return __real_sqrt(x);
    double estimate;
    asm("frsqrte %0,%1" : "=d"(estimate) : "d"(x));
    return falcon::wii::rootFromEstimate(x, estimate);
}
extern "C" float __wrap_sqrtf(float x) { return static_cast<float>(__wrap_sqrt(static_cast<double>(x))); }  // (rounded twice, still exact: a double has more than twice the bits)

void falcon::runAheadOfWorkers(bool soonest) { KThreadSetPrio(KThreadGetSelf(), soonest ? 34 : 35); }  // (the main thread 30, the others 40)

// A thread that ends lets go of its FALCON_THREAD_LOCAL copies (each world's workers left theirs, ~4.9 MB a world opened) and leaves
// the list (powerOff suspended threads already ended and freed).
struct ThreadStart {
    void* (*func)(void*);
    void* arg;
};
static void* runThread(void* p) {
    const ThreadStart start = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    void* result = start.func(start.arg);
    falcon::releaseThreadCopies();
    const falcon::PerThreadLock lock;
    for (int i = 0; i < wiiGameThreadCount; ++i)
        if (wiiGameThreads[i] == KThreadGetSelf()) wiiGameThreadCount = wiiGameThreadCount - 1, wiiGameThreads[i] = wiiGameThreads[wiiGameThreadCount];
    return result;
}

extern "C" int __real___syscall_thread_create(struct __pthread_t** thread, void* (*func)(void*), void* arg, void* stackAddr, size_t stackSize);
extern "C" int __wrap___syscall_thread_create(struct __pthread_t** thread, void* (*func)(void*), void* arg, void* stackAddr, size_t stackSize) {
    constexpr u16 kGameThreadPriority = 40;
    auto* start = new ThreadStart{func, arg};
    KThread* self = KThreadGetSelf();
    const u16 mine = self->baseprio;
    KThreadSetPrio(self, KTHR_MAX_PRIO);  // (KThread priorities: 0 is the highest, 127 the lowest; LWP_ ones are the other way round)
    const int result = __real___syscall_thread_create(thread, runThread, start, stackAddr, stackSize);
    if (result != 0) delete start;
    if (result == 0) {
        KThread* made = reinterpret_cast<KThread*>(*thread);  // (a __pthread_t begins with its KThread)
        KThreadSetPrio(made, kGameThreadPriority);
        if (wiiGameThreadCount < 16) wiiGameThreads[wiiGameThreadCount++] = made;
    }
    KThreadSetPrio(self, mine);
    return result;
}

// pthread_detach (std::thread::detach) calls this when it is there, and fails with ENOSYS when not; libogc has none.
// ponytail: a detached thread is never joined, so its block and stack (about 65 KB) stay taken after it ends; the Wii game detaches
// one (the recipes loading, once a run). A thread that joins detached ones would free them if more ever appear.
extern "C" int __syscall_thread_detach(struct __pthread_t*) { return 0; }
