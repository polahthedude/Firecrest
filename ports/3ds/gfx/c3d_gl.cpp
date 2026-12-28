// The game's OpenGL calls drawn with the 3DS's PICA200 through citro3d (phase 2 of the port), as ports/wii/gx_gl.cpp does with GX: these
// functions take the places of OpenGL's in the gl:: table (install()), and do what each call does in OpenGL as far as the GPU can.
//
// A program is known by the "// vk: <name>" line of its shaders. gui, lines, cracks, entity, arm and the sky's parts share basic.v.pica, the
// world has world.v.pica, the title's panorama cube.v.pica; the colours are mixed by fixed stages (texenv), since the PICA has no fragment
// shaders. A draw with another program, or into a frame buffer object, is skipped and counted.
//
// The screen lies on its side in memory: 240 across, 400 down. Everything drawn is turned with it (Clip), and so are the viewport and the scissor.
// Pictures are kept bottom row first, so that OpenGL's texture coordinates work as they are.
//
// Frames: the CPU writes one frame's commands while the GPU draws the one before (Frame, two of them). citro3d keeps the state and makes the
// commands, but not the frames: its own begin only once the GPU is done, and wait for the next retrace each time. present() hands the frame to
// a thread of its own (presenter), which has the GPU draw it and puts it on the screens.
//
// 3D: the commands of the top screen's frame are run a second time for the right eye. All that differs is one number (the shaders' `eye`), set
// ahead of each run, so the other eye costs the CPU nothing.
//
// Memory: the GPU reads everything from linear memory where it lies. What the frame on its way still uses is known by its number (inUse): memory
// let go is given back once that frame is done, a small buffer written over gets new memory, and a write into the world's big one waits only
// if the frame draws that very part of it. Pictures are written where they are: at worst a moving texture changes a frame early.
// The CPU's cache is flushed for the whole linear heap as a frame goes out, so no write here does.
//
// Threads: the calls that touch pictures and buffers may come from any thread (each with its own bindings, as a shared context has). A write
// into what the GPU is reading is kept, on another thread than the drawing one, and done as the next frame opens.
#include "c3d_gl.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/render/stereo.hpp"
#include "falcon/util/frame_parts.hpp"

#include "basic_shbin.h"
#include "cube_shbin.h"
#include "world_shbin.h"

#include <3ds.h>
#include <citro3d.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <span>
#include <new>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" u32 __ctru_linear_heap, __ctru_linear_heap_size;

extern "C" void gxCmdQueueInterrupt(GSPGPU_Event what);  // (libctru's own, in no header: an answer has come)
extern "C" Result __real_svcMapMemoryBlock(Handle block, u32 at, MemPerm mine, MemPerm others);

namespace falcon::n3ds {
using namespace gl;

namespace {

constexpr int kWidth = 400, kHeight = 240;

RecursiveLock lock;
struct Locked {
    Locked() { RecursiveLock_Lock(&lock); }
    ~Locked() { RecursiveLock_Unlock(&lock); }
    Locked(const Locked&) = delete;
};
void* drawingThread = nullptr;
bool onDrawingThread() { return drawingThread == getThreadLocalStorage(); }

// ---- frames ----
struct Block {
    u8* data;
    std::size_t size;
};
struct Range {
    const u8 *from, *to;
};
struct Frame {
    u32* commands = nullptr;
    std::vector<gxCmdEntry_s> lists[2];  // what the GPU does for the top and the bottom screen, in turn: fills and lists of commands
    std::vector<Block> scratch;          // its own corners and index lists: linear memory used from the start again each time
    std::vector<Range> read;             // the parts of big buffers it draws
    std::size_t copies = 0;              // of the top's list: the first entries, which are the pictures' (once for both eyes)
    std::size_t shared = 0;              // not 0: that many of the top's first entries are drawn once for both eyes (shareWithBothEyes)
    std::vector<std::pair<std::size_t, const char*>> marks;  // of the top's list: where each part named by gpuPart ends (one frame in 32)
    float eye = 0.0f;                    // how far each eye's picture is moved (0: one picture for both)
    int depth = 0;                       // how far the 3D slider is up, 0 to kEyesApart
};
constexpr u32 kFrames = 3;  // one being made, and up to two sent: a frame with a game tick in it takes twice as long to make as the next, which then need not wait
Frame ring[kFrames];
constexpr u32 kCommandBytes = 512 * 1024;
bool frameOpen = false;
u32 frameNumber = 1;             // counted up as a frame opens
volatile u32 sentFrame = 1;      // the last one handed to the presenter
volatile u32 doneFrame = 1;      // the last one the GPU is through with
Frame& numbered(u32 number) { return ring[number % kFrames]; }
Frame& frame() { return numbered(frameNumber); }
struct Freed {
    void* memory;
    u32 drawn;
};
std::vector<Freed> trash;                    // linear memory a frame on its way still uses
struct Write {
    GLuint buffer;
    std::size_t at, size;
    std::function<void()> put;
};
std::vector<Write> waiting;  // other threads' writes into what the GPU is reading
bool stateChanged = true;                    // since the last draw's set-up
FrameFigures figures, shownFigures;
int fills = 0;                               // (the GPU's clears this frame)

C3D_RenderTarget* targets[2] = {nullptr, nullptr};
Screen drawnOn = Screen::Top;
int screenWidth() { return drawnOn == Screen::Top ? kWidth : 320; }

bool inUse(u32 lastDrawn) { return lastDrawn > doneFrame; }                                             // by the frame being made, or one on its way
bool beingRead(u32 lastDrawn) { return sentFrame > doneFrame && lastDrawn > doneFrame; }  // (or may be: the frame being made hides the ones before)

constexpr std::size_t kScratchFirst = 256 * 1024;  // (the test's scenes take up to 174 KB)
std::size_t scratchBlock = 0, scratchAt = 0;

float gpuTotal = 0.0f, gpuBelow = 0.0f, gpuMost = 0.0f;  // milliseconds the GPU drew, since takeGpuTime()
int gpuFrames = 0;
float eyeParts[4] = {}, commandsMost = 0.0f;  // the same, for the parts of a frame in 3D (eyeTimes); the most of the command buffer a frame took
int eyeFrames = 0;
struct PartTime {
    const char* name = nullptr;
    float ms = 0.0f;
};
std::array<PartTime, 10> partTimes;  // of the frames with marks
int partFrames = 0;
float waited = 0.0f;                    // milliseconds, of this frame

// ---- the presenter: a thread above the main one, which nearly always waits ----
LightEvent frameSent, frameDone, listsDone;
gxCmdQueue_s gxQueue;
u32* eyeCommands[3] = {};  // set `eye` for the left eye, the right one, none (written by the presenter: the GPU is idle then)
u32 eyeWords = 0;
int eyeRegister = -1;
constexpr u32 kEyeRoom = 256;  // bytes

gxCmdEntry_s runCommands(const u32* list, u32 words) { return {{0x01000101, reinterpret_cast<u32>(list), words * 4, 0, 0, 0, 0, 0}}; }
void writeEye(int which, float by) {  // (floats of 32 bits, the last of the four first)
    const float four[4] = {0.0f, 0.0f, 0.0f, by};
    u32 v[4];
    std::memcpy(v, four, sizeof v);
    u32* c = eyeCommands[which];
    c[0] = 0x80000000u | static_cast<u32>(eyeRegister), c[1] = 0x000F0000u | GPUREG_VSH_FLOATUNIFORM_CONFIG;
    c[2] = v[0], c[3] = 0x000F0000u | 3u << 20 | GPUREG_VSH_FLOATUNIFORM_DATA;
    c[4] = v[1], c[5] = v[2], c[6] = v[3], c[7] = 0;
    // (a list ends with the interrupt that says so: GPUCMD_Split's)
    c[8] = 0x12345678, c[9] = 0x000F0000u | GPUREG_FINALIZE, c[10] = 0x12345678, c[11] = 0x000F0000u | GPUREG_FINALIZE;
    eyeWords = 12;
    GSPGPU_FlushDataCache(c, kEyeRoom);
}
// The GPU is asked, and its answer never comes: closing Rosalina's menu over the running game does that (Ty's 3DS, 2026-12-26: the first list sent after it
// was never done, and the game stood still for good). Luma stops the graphics service with the game while that menu is open. What helps is tried here, the
// least first; the log says what state it was in and what helped.
volatile bool listsThrough = true;
bool throughIn(int ms) {
    for (; ms > 0 && !listsThrough; ms -= 5) svcSleepThread(5'000'000);
    return listsThrough;
}
u8* gspShared = nullptr;  // (the memory shared with the service: __wrap_svcMapMemoryBlock)
void sayGpu(const char* when) {
    const auto reg = [](u32 at) { u32 v = 0xDEAD; GSPGPU_ReadHWRegs(at, &v, 4); return static_cast<unsigned long>(v); };
    std::printf("[c3d] %s: %d of %d commands done, %d sent", when, gxQueue.lastEntry, gxQueue.numEntries, gxQueue.curEntry);
    const u32 retraces = C3D_FrameCounter(0);
    svcSleepThread(100'000'000);
    std::printf("; %lu retraces in 0.1 s", static_cast<unsigned long>(C3D_FrameCounter(0) - retraces));
    std::printf("; lists %08lx %08lx %08lx, state %08lx, fills %08lx %08lx, copy %08lx, answer %08lx wanted %08lx mask %08lx %08lx\n", reg(0x4018E0), reg(0x4018E8), reg(0x4018F0), reg(0x400034), reg(0x40001C), reg(0x40002C),
                reg(0x400C18), reg(0x401040), reg(0x401080), reg(0x4010A0), reg(0x4010C0));
    if (gspShared == nullptr) return;
    std::printf("[c3d] with the service:");
    for (int t = 0; t < 4; ++t) {
        const u32 waiting = *reinterpret_cast<volatile u32*>(gspShared + t * 0x40), sent = *reinterpret_cast<volatile u32*>(gspShared + 0x800 + t * 0x200);
        std::printf(" %08lx/%08lx", static_cast<unsigned long>(waiting), static_cast<unsigned long>(sent));
    }
    std::printf("\n");
}
// From the first command again, whatever became of the ones sent.
void sendAgain() {
    if (!listsThrough) gxCmdQueueStop(&gxQueue), gxCmdQueueInterrupt(GSPGPU_EVENT_P3D);  // (stopped at the next answer: this one)
    gxQueue.curEntry = gxQueue.lastEntry = 0;
    gxCmdQueueRun(&gxQueue);
}
void restartService() {
    gspExit();
    gspShared = nullptr;
    const Result r = gspInit();
    std::printf("[c3d] the graphics service started again: %08lx\n", static_cast<unsigned long>(r));
    if (eyeRegister >= 0) writeEye(2, 0.0f);  // (FALCON_TEST_GPU_STOP)
    sendAgain();
}
void waitForLists() {
    const u64 from = svcGetSystemTick();
    if (LightEvent_WaitTimeout(&listsDone, 1'000'000'000) == 0 || listsThrough) return;
    if (svcGetSystemTick() - from < static_cast<u64>(SYSCLOCK_ARM11) / 2) {  // (Azahar calls every wait timed out)
        if (throughIn(1000)) return;
    }
    if (throughIn(300)) return;  // (the game stood still, not the GPU: the answer was on its way)
    sayGpu("the GPU does not answer");
    const char* helped = nullptr;
    GSPGPU_TriggerCmdReqQueue();
    if (throughIn(300)) helped = "asking the service again";
    if (helped == nullptr) {
        const u32 none = 0;
        GSPGPU_WriteHWRegs(0x401040, &none, 4);  // (the last answer, taken: the same one twice is no new one)
        GSPGPU_TriggerCmdReqQueue();
        if (throughIn(300)) helped = "taking the last answer";
    }
    for (int i = 0; helped == nullptr && i < 3; ++i) {
        restartService();
        if (throughIn(1000)) helped = "starting the service again";
        else sayGpu("still nothing");
    }
    std::printf("[c3d] %s\n", helped != nullptr ? helped : "nothing helped: the game stands still");
    if (helped == nullptr) LightEvent_Wait(&listsDone);
    else for (const gfxScreen_t screen : {GFX_TOP, GFX_BOTTOM}) gfxScreenSwapBuffers(screen, false), gspWaitForVBlank(), gfxScreenSwapBuffers(screen, false);  // (the service has to be told what to show)
}
void runLists(int eye, std::initializer_list<std::span<const gxCmdEntry_s>> parts) {
    gxCmdQueueStop(&gxQueue);
    gxCmdQueueClear(&gxQueue);
    LightEvent_Clear(&listsDone);
    listsThrough = false;
    const gxCmdEntry_s first = runCommands(eyeCommands[eye], eyeWords);
    if (eyeRegister >= 0) gxCmdQueueAdd(&gxQueue, &first);
    for (const auto& part : parts)
    for (const gxCmdEntry_s& e : part)
        if (gxQueue.numEntries < gxQueue.maxEntries) gxCmdQueueAdd(&gxQueue, &e);
    if (gxQueue.numEntries == 0) return static_cast<void>(listsThrough = true);
    if (static int runs = 0; ++runs == 1500 && std::getenv("FALCON_TEST_GPU_STOP") != nullptr) {  // (a test aid: a list that does not end with its answer, as good as a GPU that says nothing)
        eyeCommands[2][9] = eyeCommands[2][11] = 0;
        GSPGPU_FlushDataCache(eyeCommands[2], kEyeRoom);
    }
    gxCmdQueueRun(&gxQueue);
    waitForLists();
}
// The picture just made to a screen's memory that is not shown: once the last one put there has taken its place (at a retrace).
// `along`: moved by so many (up to 7) of the turned screen's columns, for the 3D slider (sliderDepth); the ends show what was there unmoved.
void toScreen(Screen screen, gfx3dSide_t side, void* from = nullptr, int along = 0) {
    const gfxScreen_t out = screen == Screen::Top ? GFX_TOP : GFX_BOTTOM;
    while (gspIsPresentPending(out)) out == GFX_TOP ? gspWaitForVBlank0() : gspWaitForVBlank1();
    const C3D_FrameBuf& f = targets[static_cast<int>(screen)]->frameBuf;
    constexpr u32 kToScreen = GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0) | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |
                              GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO);
    const u32 picture = reinterpret_cast<u32>(from != nullptr ? from : f.colorBuf), shown = reinterpret_cast<u32>(gfxGetFramebuffer(out, side, nullptr, nullptr));
    const auto copy = [&](int first, int to, int columns) {  // (from every 8th column, 8 at a time, and no fewer than 64: the console's own rules)
        const u32 part = GX_BUFFER_DIM(static_cast<u32>(f.width), static_cast<u32>(columns));
        const gxCmdEntry_s e = {{0x01000103, picture + static_cast<u32>(first * f.width * 4), shown + static_cast<u32>(to * f.width * 3), part, part, kToScreen, 0, 0}};
        gxCmdQueueAdd(&gxQueue, &e);
    };
    gxCmdQueueStop(&gxQueue);
    gxCmdQueueClear(&gxQueue);
    LightEvent_Clear(&listsDone);
    listsThrough = false;
    if (along == 0) {
        copy(0, 0, f.height);
    } else {
        copy(0, 0, 64), copy(f.height - 64, f.height - 64, 64);
        copy(along > 0 ? 0 : 8, along > 0 ? along : 8 + along, f.height - 8);
    }
    gxCmdQueueRun(&gxQueue);
    waitForLists();
}
// 3D: the far world is drawn once, for the left eye; the right eye has the same picture 8 pixels along (what is 16 blocks off is half a pixel out),
// colours and depths, so that what is near and moves can be drawn over it for each eye. 8, because 8 columns of the turned screen lie together in
// memory: moving them is a copy. The right eye has a picture of its own (a second copy, to bring the far world back into the first one's, was
// 3.5 ms on the console, 2026-12-25), which its commands are turned to. Its first 8 columns, of which the left eye has nothing, are the left eye's own.
constexpr int kEyesApart = 8;
constexpr u32 kTopBytes = static_cast<u32>(kWidth) * kHeight * 4, kStrip = kEyesApart * kHeight * 4;
constexpr u32 kCopyTo = 8192, kRightDepths = (kCopyTo + kTopBytes + 8191) & ~8191u, kRightBytes = kRightDepths + kCopyTo + kTopBytes;  // (the big copies land on whole 8 KB)
u8* rightEye = nullptr;  // (video memory: colours, then depths)
u32 rightAt(int k) { return reinterpret_cast<u32>(rightEye) + (k == 0 ? 0 : kRightDepths) + kCopyTo - kStrip; }  // (0 the colours, 1 the depths)
volatile bool lastWasRight = false;  // the last top screen drawn is there (readPixels)
void copiesOfFar(std::vector<gxCmdEntry_s>& out) {
    out.clear();
    const C3D_FrameBuf& f = targets[0]->frameBuf;
    const auto copy = [&](u32 from, u32 to, u32 size) { out.push_back({{0x01000104, from, to, size, 0, 0, 8, 0}}); };
    for (int k = 0; k < 2; ++k) {
        const u32 left = reinterpret_cast<u32>(k == 0 ? f.colorBuf : f.depthBuf), right = rightAt(k);
        copy(left, right + kStrip, kTopBytes), copy(left, right, kStrip);
    }
}
// The left eye's entries once more for the right one: each list of commands says where the picture is as its first draw begins (citro3d's
// C3Di_FrameBufBind: depths, header, colours), and is changed there. The GPU is through with them for the left eye.
void turnToRightEye(std::span<const gxCmdEntry_s> from, std::vector<gxCmdEntry_s>& out) {
    out.assign(from.begin(), from.end());
    const C3D_FrameBuf& f = targets[0]->frameBuf;
    const u32 colours = reinterpret_cast<u32>(f.colorBuf), depths = reinterpret_cast<u32>(f.depthBuf);
    const u32 was[2] = {osConvertVirtToPhys(f.depthBuf) >> 3, osConvertVirtToPhys(f.colorBuf) >> 3};
    const auto physical = [](u32 at) { return osConvertVirtToPhys(reinterpret_cast<void*>(at)) >> 3; };
    for (gxCmdEntry_s& e : out) {
        if ((e.data[0] & 0xFF) == 0x02) {  // a fill: up to two ranges, each {from, value, to}
            for (const int k : {1, 4}) {
                const u32 at = e.data[k];
                if (at == colours || at == depths) e.data[k] = rightAt(at == colours ? 0 : 1), e.data[k + 2] += e.data[k] - at;
            }
        } else if ((e.data[0] & 0xFF) == 0x01) {
            u32* const words = reinterpret_cast<u32*>(e.data[1]);
            const u32 n = std::min<u32>(e.data[2] / 4, 1024);
            for (u32 i = 0; i + 2 < n; ++i) {
                if (words[i] != was[0] || (words[i + 1] & 0xFFFF) != GPUREG_DEPTHBUFFER_LOC || words[i + 2] != was[1]) continue;
                words[i] = physical(rightAt(1)), words[i + 2] = physical(rightAt(0));
                GSPGPU_FlushDataCache(words + i, 12);
                break;
            }
        }
    }
}
void presenter(void*) {
    std::vector<gxCmdEntry_s> copies, again;
    for (;;) {
        while (doneFrame == sentFrame) LightEvent_Wait(&frameSent);
        const Frame& f = numbered(doneFrame + 1);
        const bool both = f.eye != 0.0f;
        TickCounter clock;
        float took = 0.0f, below = 0.0f;
        const auto drawn = [&](int eye, std::initializer_list<std::span<const gxCmdEntry_s>> list) {
            osTickCounterStart(&clock);
            runLists(eye, list);
            osTickCounterUpdate(&clock);
            const float ms = static_cast<float>(osTickCounterRead(&clock));
            took += ms;
            return ms;
        };
        const auto inParts = [&](int eye, std::size_t from) {  // the rest of the top's list, each part timed when it has marks
            const std::span<const gxCmdEntry_s> all(f.lists[0]);
            if (f.marks.empty()) return drawn(eye, {all.subspan(from)});
            float sum = 0.0f;
            const auto part = [&](std::size_t to, const char* name) {
                if (to <= from) return;
                const float ms = drawn(eye, {all.subspan(from, to - from)});
                sum += ms, from = to;
                for (PartTime& p : partTimes) {
                    if (p.name == nullptr) p.name = name;
                    if (p.name != name) continue;
                    p.ms += ms;
                    break;
                }
            };
            for (const auto& [to, name] : f.marks) part(to, name);
            part(all.size(), "HUD");
            ++partFrames;
            return sum;
        };
        if (!f.lists[0].empty()) {
            if (both) writeEye(0, f.eye), writeEye(1, -f.eye);
            gfxSet3D(both);
            const std::span<const gxCmdEntry_s> all(f.lists[0]);
            if (both && f.shared != 0) {
                copiesOfFar(copies);
                eyeParts[0] += drawn(0, {all.first(f.shared)}), eyeParts[1] += drawn(0, {copies}), eyeParts[2] += inParts(0, f.shared), ++eyeFrames;
            } else {
                inParts(both ? 0 : 2, 0);
            }
            const int together = both ? kEyesApart - f.depth : 0;  // (columns the two pictures are moved towards each other)
            toScreen(Screen::Top, GFX_LEFT, nullptr, together / 2);
            lastWasRight = both && f.shared != 0;
            if (lastWasRight) {
                turnToRightEye(all.subspan(f.shared), again);
                eyeParts[3] += drawn(1, {again});
                toScreen(Screen::Top, GFX_RIGHT, reinterpret_cast<void*>(rightAt(0)), together / 2 - together);
            } else if (both) {
                drawn(1, {all.subspan(f.copies)});
                toScreen(Screen::Top, GFX_RIGHT, nullptr, together / 2 - together);
            }
            gfxScreenSwapBuffers(GFX_TOP, both);
        }
        if (!f.lists[1].empty()) {
            const float before = took;
            drawn(2, {f.lists[1]});
            below = took - before;
            toScreen(Screen::Bottom, GFX_LEFT);
            gfxScreenSwapBuffers(GFX_BOTTOM, false);
        }
        gpuTotal += took, gpuBelow += below, gpuMost = std::max(gpuMost, took), ++gpuFrames;
        doneFrame = doneFrame + 1;
        LightEvent_Signal(&frameDone);
    }
}

void takeOut() {  // (what no frame uses any more)
    std::erase_if(trash, [](const Freed& f) {
        if (inUse(f.drawn)) return false;
        linearFree(f.memory);
        return true;
    });
}
void waitForGpu(u32 number = sentFrame) {  // (until it is through with this frame)
    // (one not sent never ends: "wait for doneFrame + 1" is that when the GPU gets through between the caller's look and this. The game then stood
    // still for good, 2026-12-25)
    number = std::min(number, static_cast<u32>(sentFrame));
    if (doneFrame < number) {
        const FramePart part(FramePart::kWait);
        const u64 from = svcGetSystemTick();
        while (doneFrame < number) LightEvent_Wait(&frameDone);
        waited += static_cast<float>(static_cast<double>(svcGetSystemTick() - from) / CPU_TICKS_PER_MSEC);
    }
    takeOut();
}

// Each screen's commands set all the state they need, whatever ran before them (the other eye, or the other screen): citro3d writes down only what
// changed. This is what it does itself when the game comes back from the HOME Menu (its APTHOOK_ONRESTORE).
struct ContextStart {  // (of citro3d's C3D_Context, which its headers do not show: startVideo sees that it still is this)
    gxCmdQueue_s queue;
    u32* commands;
    std::size_t words;
    float used;
    u32 flags;
};
extern "C" ContextStart __C3D_Context;
extern "C" void C3Di_DirtyUniforms(GPU_SHADER_TYPE type);
void startList() {
    constexpr u32 kAll = 0x3Fu << 26 | 7u << 23 | 1u << 17 | 1u << 14 | 0x1FFCu;  // the pictures, the stages, the fog's table, bits 2-12
    __C3D_Context.flags |= kAll;
    C3Di_DirtyUniforms(GPU_VERTEX_SHADER);
    C3D_RenderTarget& t = *targets[static_cast<int>(drawnOn)];
    C3D_SetFrameBuf(&t.frameBuf);
    C3D_SetViewport(0, 0, t.frameBuf.width, t.frameBuf.height);
    stateChanged = true;
}
std::vector<gxCmdEntry_s>& list() { return frame().lists[static_cast<int>(drawnOn)]; }
void endList() {  // what is written so far, as an entry of its own
    if (gpuCmdBufOffset == 0) return;
    GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_FLUSH, 1);
    GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_INVALIDATE, 1);
    GPUCMD_AddWrite(GPUREG_EARLYDEPTH_CLEAR, 1);
    u32 *at = nullptr, words = 0;
    GPUCMD_Split(&at, &words);
    list().push_back(runCommands(at, words));
    figures.commands += static_cast<float>(words) * 4.0f / static_cast<float>(kCommandBytes);
    commandsMost = std::max(commandsMost, figures.commands);
}
void release(void* memory, u32 lastDrawn);
bool commandsFull = false;  // the frame being made has no room for another draw
// (a test aid: FALCON_FEW_COMMANDS=1 starts each frame with 64 KB, 2 gives it no more than that)
int fewCommands() {
    static const int few = [] { const char* e = std::getenv("FALCON_FEW_COMMANDS"); return e != nullptr ? std::atoi(e) : 0; }();
    return few;
}
// After every draw: citro3d stops the program when the buffer is full (a frame on the console took more than the 512 KB, 2026-12-25). The frame
// goes on in another block; without memory for one what it draws from here on is lost.
void roomForADraw() {
    constexpr u32 kDraw = 4096;  // words: more than one draw with all of the state takes
    if (gpuCmdBufSize - gpuCmdBufOffset >= kDraw) return;
    constexpr std::size_t kMore = 128 * 1024;
    if (void* more = fewCommands() > 1 ? nullptr : linearMemAlign(kMore, 16); more != nullptr) {
        endList();
        GPUCMD_SetBuffer(static_cast<u32*>(more), kMore / 4, 0);
        release(more, frameNumber);  // (once the GPU is through with this frame)
        startList();
        return;
    }
    static bool said = false;
    if (!std::exchange(said, true)) std::printf("[c3d] a frame's commands do not fit, and there is no memory for more\n");
    commandsFull = true;
}

void putWaiting();
// How far the 3D slider is up, 0 to kEyesApart. The far world both eyes share is always kEyesApart columns apart (copiesOfFar), so the slider cannot
// bring the eyes together: instead all that is nearer is drawn less far from it (setDeep), and at the end the two pictures are moved towards each other
// (toScreen), which leaves what is flat on the screen where it was and everything else at that part of its depth.
int sliderDepth() {
    static const char* forced = std::getenv("FALCON_3D");  // (a test aid: 0 to 1 as the slider; less than 0 is the left eye in both, all the way up)
    const float up = (forced != nullptr ? std::abs(std::strtof(forced, nullptr)) : osGet3DSliderState()) * static_cast<float>(kEyesApart);
    static int now = 0;
    if (up <= 0.0f) now = 0;
    else if (now == 0 || std::abs(up - static_cast<float>(now)) > 0.7f) now = std::clamp(static_cast<int>(std::lround(up)), 1, kEyesApart);  // (0.7: resting between two steps it stays on one)
    return now;
}
float eyeShift();
void openFrame() {
    if (frameOpen) return;
    takeOut();
    frameOpen = true;
    ++frameNumber;
    Frame& f = frame();
    f.lists[0].clear(), f.lists[1].clear(), f.read.clear(), f.marks.clear();
    f.copies = f.shared = 0;
    f.depth = sliderDepth();
    f.eye = eyeRegister >= 0 ? eyeShift() : 0.0f;
    commandsFull = false;
    GPUCMD_SetBuffer(f.commands, (fewCommands() > 0 ? 64 * 1024 : kCommandBytes) / 4, 0);
    scratchBlock = scratchAt = 0;
    fills = 0;
    figures = {};
    startList();
    putWaiting();
}
// How far each eye's picture is moved, for what is far off, in halves of the screen's width: as the shared picture has it, or not at all.
float eyeShift() {
    static const char* const forced = std::getenv("FALCON_3D");
    constexpr float kApart = static_cast<float>(kEyesApart) / static_cast<float>(kWidth);
    return frame().depth == 0 ? 0.0f : forced != nullptr && forced[0] == '-' ? -kApart : kApart;
}
void copyAtlas(std::vector<gxCmdEntry_s>& list);
void closeFrame() {
    endList();
    if (!frame().lists[0].empty()) {
        const std::size_t before = frame().lists[0].size();
        copyAtlas(frame().lists[0]);
        frame().copies = frame().lists[0].size() - before;
        if (frame().shared != 0) frame().shared += frame().copies;
        for (auto& mark : frame().marks) mark.first += frame().copies;
    }
    GPUCMD_SetBuffer(nullptr, 0, 0);
    frameOpen = false;
    waitForGpu(sentFrame - (kFrames - 2));
    // (the other threads of core 0 run while this one waits: where the GPU never holds a frame up, one in four still leaves them a little)
    static int unheld = 0;
    if (waited >= 1.0f) unheld = 0;
    else if (++unheld % 4 == 0) svcSleepThread(1'000'000);
    waited = 0.0f;
    GSPGPU_FlushDataCache(reinterpret_cast<void*>(__ctru_linear_heap), __ctru_linear_heap_size);
    sentFrame = frameNumber;
    LightEvent_Signal(&frameSent);
}
void release(void* memory, u32 lastDrawn) {
    if (memory == nullptr) return;
    if (inUse(lastDrawn)) trash.push_back({memory, lastDrawn});
    else linearFree(memory);
}
// Tries again when linear memory is short, with what the GPU was still reading given back. (In the middle of a frame that shows it half drawn:
// better than failing.)
template <typename Make> bool withRoom(const Make& make) {
    if (make()) return true;
    if (!onDrawingThread() || drawingThread == nullptr) return false;
    waitForGpu();
    if (make()) return true;
    if (frameOpen && !trash.empty()) closeFrame(), waitForGpu(), openFrame();
    return make();
}
void* linear(std::size_t bytes) {
    void* p = nullptr;
    if (!withRoom([&] { return (p = linearMemAlign(bytes, 16)) != nullptr; })) {
        std::printf("[c3d] no linear memory for a buffer of %lu KB (%lu KB free)\n", static_cast<unsigned long>(bytes / 1024), static_cast<unsigned long>(linearSpaceFree() / 1024));
        throw std::bad_alloc();
    }
    return p;
}
template <typename T> T* scratch(std::size_t count) {
    const std::size_t bytes = (count * sizeof(T) + 15) & ~static_cast<std::size_t>(15);
    figures.scratchBytes += static_cast<int>(bytes);
    std::vector<Block>& scratchBlocks = frame().scratch;
    while (scratchBlock < scratchBlocks.size() && scratchAt + bytes > scratchBlocks[scratchBlock].size) ++scratchBlock, scratchAt = 0;
    if (scratchBlock == scratchBlocks.size()) {
        const std::size_t size = std::max<std::size_t>(bytes, 64 * 1024);
        void* block = linearMemAlign(size, 16);  // (not linear(): a frame ended here would take the lists made so far)
        if (block == nullptr) return nullptr;
        scratchBlocks.push_back({static_cast<u8*>(block), size});
    }
    T* at = reinterpret_cast<T*>(scratchBlocks[scratchBlock].data + scratchAt);
    scratchAt += bytes;
    return at;
}

// ---- pictures: 8 x 8 tiles, the texels in each in Morton order ----
constexpr std::array<u8, 64> kMorton = [] {
    std::array<u8, 64> t{};
    for (unsigned y = 0; y < 8; ++y)
        for (unsigned x = 0; x < 8; ++x)
            t[y * 8 + x] = static_cast<u8>((x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2 | (y & 4) << 3);
    return t;
}();
bool isSoft(u8 alpha) { return alpha >= 16 && alpha < 240; }  // (neither clear nor opaque: one bit of alpha will not do)

void putTexel(C3D_Tex& t, void* data, std::size_t at, const u8* c) {
    switch (t.fmt) {
        case GPU_RGBA8: static_cast<u32*>(data)[at] = static_cast<u32>(c[0]) << 24 | static_cast<u32>(c[1]) << 16 | static_cast<u32>(c[2]) << 8 | c[3]; break;
        case GPU_RGBA5551: static_cast<u16*>(data)[at] = static_cast<u16>((c[0] >> 3) << 11 | (c[1] >> 3) << 6 | (c[2] >> 3) << 1 | c[3] >> 7); break;
        case GPU_RGB565: static_cast<u16*>(data)[at] = static_cast<u16>((c[0] >> 3) << 11 | (c[1] >> 2) << 5 | c[2] >> 3); break;
        case GPU_RGBA4: static_cast<u16*>(data)[at] = static_cast<u16>((c[0] >> 4) << 12 | (c[1] >> 4) << 8 | (c[2] >> 4) << 4 | c[3] >> 4); break;
        default: static_cast<u16*>(data)[at] = static_cast<u16>(c[0] << 8 | c[3]); break;  // GPU_LA8
    }
}
void getTexel(const C3D_Tex& t, const void* data, std::size_t at, u8* c) {
    const auto wide = [](int v, int bits) { return static_cast<u8>(v << (8 - bits) | v >> (2 * bits - 8)); };
    if (t.fmt == GPU_RGBA8) {
        const u32 v = static_cast<const u32*>(data)[at];
        c[0] = static_cast<u8>(v >> 24), c[1] = static_cast<u8>(v >> 16), c[2] = static_cast<u8>(v >> 8), c[3] = static_cast<u8>(v);
    } else if (t.fmt == GPU_RGBA5551) {
        const int v = static_cast<const u16*>(data)[at];
        c[0] = wide(v >> 11, 5), c[1] = wide(v >> 6 & 31, 5), c[2] = wide(v >> 1 & 31, 5), c[3] = (v & 1) != 0 ? 255 : 0;
    } else if (t.fmt == GPU_RGBA4) {
        const int v = static_cast<const u16*>(data)[at];
        c[0] = wide(v >> 12, 4), c[1] = wide(v >> 8 & 15, 4), c[2] = wide(v >> 4 & 15, 4), c[3] = wide(v & 15, 4);
    } else {
        const int v = static_cast<const u16*>(data)[at];
        c[0] = c[1] = c[2] = static_cast<u8>(v >> 8), c[3] = static_cast<u8>(v);
    }
}
// Texel (x, y) of a level, y from OpenGL's first row.
std::size_t texelAt(const C3D_Tex& t, int level, int x, int y) {
    const int width = t.width >> level, row = (t.height >> level) - 1 - y;
    return static_cast<std::size_t>(((row >> 3) * (width >> 3) + (x >> 3)) * 64 + kMorton[static_cast<std::size_t>((row & 7) * 8 + (x & 7))]);
}
// w x h texels of RGBA8 at (x0, y0) of a level; `texel(x, y)` gives each.
template <typename Texel> void putRect(C3D_Tex& t, void* data, int level, int x0, int y0, int w, int h, const Texel& texel) {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) putTexel(t, data, texelAt(t, level, x0 + x, y0 + y), texel(x, y));
}

struct Texture {
    C3D_Tex tex{};
    int width = 0, height = 0;  // as OpenGL has it
    int shift = 0;              // kept at half the size (a quarter ...): the GPU takes 1024 x 1024 at most
    u32 drawn = 0;
    GLenum smaller = NEAREST, larger = NEAREST, across = REPEAT, down = REPEAT;
    int keptWidth() const { return std::max(1, width >> shift); }
    int keptHeight() const { return std::max(1, height >> shift); }
};
struct CubeMap {
    C3D_Tex tex{};
    C3D_TexCube faces{};
    u32 drawn = 0;
};
// The block pictures: the PICA has no texture arrays, so the layers lie side by side in one picture, 64 to a row, with the game's own mip levels.
// It has one bit of alpha. A layer that needs more (water, ice, glass), or that a merged face repeats, is drawn from a picture of its own:
// 64 x 64, the layer 4 times across and down, so that three mip levels are left above the GPU's smallest level of 8 x 8.
constexpr int kTile = 16, kPerRow = 64, kOwnRepeat = 4, kOwnSize = kTile * kOwnRepeat, kLevels = 5, kOwnLevels = 4;
struct TextureArray {
    Texture atlas;
    C3D_Tex fast{};  // the atlas as the GPU reads it, in video memory (atlasRoom), once the first copy is on its way: `atlas` is what the CPU writes
    int depth = 0;
    int maxLevel = kLevels - 1;
    std::unordered_map<int, std::vector<u8>> soft;  // the soft layers' texels as they came (RGBA8), every level after the other
    std::unordered_map<int, C3D_Tex> own;
};
std::unordered_map<GLuint, Texture> textures;
std::unordered_map<GLuint, CubeMap> cubeMaps;
std::unordered_map<GLuint, TextureArray> textureArrays;

struct Bindings {
    GLuint buffer, copyRead, copyWrite, vertexArray, unit;
    GLuint flat[8], array[8], cube[8];
};
thread_local Bindings bound{};

// The room in video memory for the block pictures (one array's), taken before anything else: the targets fit into the other half.
constexpr std::size_t kAtlasRoom = 1024 * 1024 * 2 / 3 * 4 + 4096;  // (1024 x 1024 of 2 bytes, and its smaller levels)
u8* atlasRoom = nullptr;
TextureArray* roomOf = nullptr;
std::vector<std::pair<u32, u32>> toRoom;  // bytes [from, to) of the atlas written since the last frame
// Ahead of all the frame draws: what was written is copied. (GX_TextureCopy, as an entry of the frame's list.)
void copyAtlas(std::vector<gxCmdEntry_s>& list) {
    if (roomOf == nullptr || toRoom.empty()) return;
    std::sort(toRoom.begin(), toRoom.end());
    constexpr std::size_t kMost = 12;  // (the queue the presenter fills has 64 places)
    std::vector<std::pair<u32, u32>> pieces;
    for (u32 gap = 1024;; gap *= 4) {
        pieces.clear();
        for (const auto& [from, to] : toRoom) {
            if (!pieces.empty() && from <= pieces.back().second + gap) pieces.back().second = std::max(pieces.back().second, to);
            else pieces.push_back({from, to});
        }
        if (pieces.size() <= kMost) break;
    }
    toRoom.clear();
    std::vector<gxCmdEntry_s> copies;
    const u32 source = reinterpret_cast<u32>(roomOf->atlas.tex.data), room = reinterpret_cast<u32>(atlasRoom);
    for (const auto& [from, to] : pieces) copies.push_back({{0x01000104, source + from, room + from, to - from, 0, 0, 8, 0}});
    list.insert(list.begin(), copies.begin(), copies.end());
    if (roomOf->fast.data == nullptr) {
        roomOf->fast = roomOf->atlas.tex;
        roomOf->fast.data = atlasRoom;
    }
}

C3D_Tex* onUnit[3] = {nullptr, nullptr, nullptr};  // what citro3d has a pointer to
void useTexture(int unit, C3D_Tex* t) {
    // (C3D_TexBind looks into a picture for any unit but the first, so there it must have one: a console stops at the null, Azahar does not)
    static C3D_Tex blank;
    if (t == nullptr && unit != 0) {
        if (blank.data == nullptr && !C3D_TexInit(&blank, 8, 8, GPU_A4)) return;
        t = &blank;
    }
    onUnit[unit] = t;
    C3D_TexBind(unit, t);
}
void release(C3D_Tex& t, u32 drawn) {
    for (int unit = 0; unit < 3; ++unit)
        if (onUnit[unit] == &t) useTexture(unit, nullptr);
    release(t.data, drawn);
    t.data = nullptr;
}
bool allocate(C3D_Tex& t, C3D_TexCube* cube, int width, int height, int maxLevel, GPU_TEXCOLOR format) {
    const C3D_TexInitParams p{static_cast<u16>(width), static_cast<u16>(height), static_cast<u8>(maxLevel), format, cube != nullptr ? GPU_TEX_CUBE_MAP : GPU_TEX_2D, false};
    if (withRoom([&] { return C3D_TexInitWithParams(&t, cube, p); })) return true;
    t.data = nullptr;
    std::printf("[c3d] no linear memory for a picture of %d x %d (%lu KB free)\n", width, height, static_cast<unsigned long>(linearSpaceFree() / 1024));
    return false;
}
int powerOfTwo(int v) {
    int p = 8;
    while (p < v) p *= 2;
    return p;
}

// The caller's pixels as RGBA8, whatever they came as.
struct Pixels {
    const u8* data;
    GLenum format, type;
    int width;
    u8 out[4];
    const u8* operator()(int x, int y) {
        const std::size_t at = static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x);
        if (type == FLOAT) {
            const float* v = reinterpret_cast<const float*>(data) + at * 4;
            for (int i = 0; i < 4; ++i) out[i] = static_cast<u8>(std::clamp(v[i], 0.0f, 1.0f) * 255.0f + 0.5f);
            return out;
        }
        if (format == RED) {
            out[0] = out[1] = out[2] = data[at], out[3] = 255;
            return out;
        }
        return data + at * 4;
    }
};

// The smallest format that holds the picture: 2 bytes a texel where one bit of alpha will do, or where it is a big soft one.
GPU_TEXCOLOR formatFor(Pixels& pixels, int width, int height) {
    if (width * height <= 32 * 32 || height == 9 * width) return GPU_RGBA8;  // (the second: the sun and the moon's faces, whose glow showed its steps)
    bool soft = false, grey = true;
    for (int y = 0; y < height && !(soft && !grey); ++y) {
        for (int x = 0; x < width; ++x) {
            const u8* c = pixels(x, y);
            soft = soft || isSoft(c[3]);
            grey = grey && (c[3] == 0 || (c[0] == c[1] && c[1] == c[2]));
        }
    }
    if (!soft) return GPU_RGBA5551;
    return width * height <= 128 * 128 ? GPU_RGBA8 : grey ? GPU_LA8 : GPU_RGBA4;
}
void upload(Texture& t, int width, int height, GLenum format, GLenum type, const void* data) {
    release(t.tex, t.drawn);
    t.width = width, t.height = height, t.shift = 0;
    if (width <= 0 || height <= 0) return;
    while (std::max(width, height) >> t.shift > 1024) ++t.shift;
    Pixels pixels{static_cast<const u8*>(data), format, type, width, {}};
    const int w = t.keptWidth(), h = t.keptHeight(), step = 1 << t.shift;
    const GPU_TEXCOLOR kind = data != nullptr ? formatFor(pixels, width, height) : w * h <= 128 * 128 ? GPU_RGBA8 : GPU_RGBA5551;  // (an empty one is widened if soft texels come)
    if (!allocate(t.tex, nullptr, powerOfTwo(w), powerOfTwo(h), 0, kind)) return;
    if (data == nullptr) {
        std::memset(t.tex.data, 0, t.tex.size);
        return;
    }
    // (past its edge the picture goes on with its last texel, for the filter)
    putRect(t.tex, t.tex.data, 0, 0, 0, t.tex.width, t.tex.height, [&](int x, int y) { return pixels(std::min(x, w - 1) * step, std::min(y, h - 1) * step); });
}
// A picture of one bit of alpha made RGBA8, when soft texels come.
void widen(Texture& t) {
    C3D_Tex wide{};
    if (!allocate(wide, nullptr, t.tex.width, t.tex.height, 0, GPU_RGBA8)) return;
    for (std::size_t i = 0; i < static_cast<std::size_t>(t.tex.width) * t.tex.height; ++i) {
        u8 c[4];
        getTexel(t.tex, t.tex.data, i, c);
        putTexel(wide, wide.data, i, c);
    }
    release(t.tex, t.drawn);
    t.tex = wide;
}
void subImage(Texture& t, int x0, int y0, int w, int h, GLenum format, GLenum type, const void* data) {
    if (t.tex.data == nullptr) return;
    Pixels pixels{static_cast<const u8*>(data), format, type, w, {}};
    if (t.tex.fmt == GPU_RGBA5551) {
        bool soft = false;
        for (int y = 0; y < h && !soft; ++y)
            for (int x = 0; x < w && !soft; ++x) soft = isSoft(pixels(x, y)[3]);
        if (soft) widen(t);
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int px = x0 + x, py = y0 + y, mask = (1 << t.shift) - 1;
            if (px < 0 || py < 0 || px >= t.width || py >= t.height || (px & mask) != 0 || (py & mask) != 0) continue;
            putTexel(t.tex, t.tex.data, texelAt(t.tex, 0, px >> t.shift, py >> t.shift), pixels(x, y));
        }
    }
}
// A face of the panorama, averaged down to 256 x 256 (6 x 1024 x 1024 would be 12 MB).
void uploadFace(CubeMap& cube, int face, int size, GLenum format, GLenum type, const void* data) {
    const int kept = std::min(256, powerOfTwo(size)), step = std::max(1, size / kept);
    if (cube.tex.data == nullptr && !allocate(cube.tex, &cube.faces, kept, kept, 0, GPU_RGB565)) return;
    Pixels pixels{static_cast<const u8*>(data), format, type, size, {}};
    u8 c[4] = {0, 0, 0, 255};
    putRect(cube.tex, cube.faces.data[face], 0, 0, 0, cube.tex.width, cube.tex.height, [&](int x, int y) {
        int sum[3] = {0, 0, 0};
        for (int j = 0; j < step; ++j) {
            for (int i = 0; i < step; ++i) {
                const u8* p = pixels(std::min(x * step + i, size - 1), std::min(y * step + j, size - 1));
                for (int k = 0; k < 3; ++k) sum[k] += p[k];
            }
        }
        for (int k = 0; k < 3; ++k) c[k] = static_cast<u8>(sum[k] / (step * step));
        return static_cast<const u8*>(c);
    });
}
void release(CubeMap& cube) {
    if (cube.tex.data == nullptr) return;
    for (int unit = 0; unit < 3; ++unit)
        if (onUnit[unit] == &cube.tex) useTexture(unit, nullptr);
    for (void* face : cube.faces.data) release(face, cube.drawn);
    cube.tex.data = nullptr;
}

constexpr std::array<int, kLevels + 1> kLevelStart = {0, 256, 320, 336, 340, 341};  // (texels of a layer before each level)

// The layer's own picture's levels, from its soft texels or from the atlas.
void fillOwn(TextureArray& a, int layer, C3D_Tex& own, int from, int to) {
    const auto soft = a.soft.find(layer);
    for (int level = from; level < to; ++level) {
        const int size = kTile >> level;
        u8 c[4];
        // (the layer once, or the 8 x 8 texels that lie together where it is smaller; the others are copies of those)
        void* const data = C3D_Tex2DGetImagePtr(&own, level, nullptr);
        const int once = std::max(size, 8), across = (kOwnSize >> level) / 8;
        const std::size_t block = 64 * (own.fmt == GPU_RGBA8 ? 4 : 2);
        const auto copyBlocks = [&] {
            for (int y = 0; y < across; ++y)
                for (int x = 0; x < across; ++x) {
                    const int fromX = x % (once / 8), fromY = across - once / 8 + y % (once / 8);  // (OpenGL's first rows are the last)
                    if (x != fromX || y != fromY) std::memcpy(static_cast<u8*>(data) + static_cast<std::size_t>(y * across + x) * block, static_cast<u8*>(data) + static_cast<std::size_t>(fromY * across + fromX) * block, block);
                }
        };
        putRect(own, data, level, 0, 0, once, once, [&](int x, int y) -> const u8* {
            x &= size - 1, y &= size - 1;
            if (soft != a.soft.end()) return soft->second.data() + (kLevelStart[static_cast<std::size_t>(level)] + y * size + x) * 4;
            const C3D_Tex& t = a.atlas.tex;
            getTexel(t, C3D_Tex2DGetImagePtr(&a.atlas.tex, level, nullptr), texelAt(t, level, layer % kPerRow * size + x, layer / kPerRow * size + y), c);
            return c;
        });
        copyBlocks();
    }
}
C3D_Tex* ownPicture(TextureArray& a, int layer) {
    if (const auto it = a.own.find(layer); it != a.own.end()) return &it->second;
    if (layer < 0 || layer >= a.depth || a.atlas.tex.data == nullptr) return nullptr;
    C3D_Tex t{};
    // (not allocate(): in the middle of the world's draws no frame may be ended for room)
    const GPU_TEXCOLOR format = a.soft.count(layer) != 0 ? GPU_RGBA8 : GPU_RGBA5551;
    if (!C3D_TexInitWithParams(&t, nullptr, {kOwnSize, kOwnSize, kOwnLevels - 1, format, GPU_TEX_2D, false})) return nullptr;
    fillOwn(a, layer, t, 0, kOwnLevels);
    C3D_TexSetFilter(&t, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetFilterMipmap(&t, GPU_LINEAR);
    C3D_TexSetWrap(&t, GPU_REPEAT, GPU_REPEAT);
    return &a.own.emplace(layer, t).first->second;
}
void releaseArray(TextureArray& a) {
    if (roomOf == &a) {
        roomOf = nullptr, toRoom.clear();
        for (int unit = 0; unit < 3; ++unit)
            if (onUnit[unit] == &a.fast) useTexture(unit, nullptr);
    }
    a.fast = {};
    release(a.atlas.tex, a.atlas.drawn);
    for (auto& [layer, t] : a.own) release(t, a.atlas.drawn);
    a.own.clear();
    a.soft.clear();
}
void forgetQuads();  // (buffers: which quads want a picture of their own is looked at again)

void subLayer(TextureArray& a, int level, int layer, const u8* rgba) {
    if (a.atlas.tex.data == nullptr || layer < 0 || layer >= a.depth || level < 0 || level >= kLevels) return;
    const int size = kTile >> level;
    if (level == 0) {
        bool soft = false;
        for (int i = 0; i < kTile * kTile; ++i) soft = soft || isSoft(rgba[i * 4 + 3]);
        if (soft && a.soft.count(layer) == 0) {
            a.soft[layer].resize(static_cast<std::size_t>(kLevelStart[kLevels]) * 4);
            if (const auto it = a.own.find(layer); it != a.own.end()) release(it->second, a.atlas.drawn), a.own.erase(it);
            forgetQuads();
        }
    }
    if (const auto it = a.soft.find(layer); it != a.soft.end()) std::memcpy(it->second.data() + kLevelStart[static_cast<std::size_t>(level)] * 4, rgba, static_cast<std::size_t>(size * size * 4));
    putRect(a.atlas.tex, C3D_Tex2DGetImagePtr(&a.atlas.tex, level, nullptr), level, layer % kPerRow * size, layer / kPerRow * size, size, size,
            [&](int x, int y) { return rgba + (y * size + x) * 4; });
    if (roomOf == &a) {  // (8 x 8 texels lie together)
        const auto start = static_cast<u32>(static_cast<u8*>(C3D_Tex2DGetImagePtr(&a.atlas.tex, level, nullptr)) - static_cast<u8*>(a.atlas.tex.data));
        for (int y = 0; y < std::max(size, 1); y += 8) {
            for (int x = 0; x < std::max(size, 1); x += 8) {
                const auto tile = static_cast<u32>(texelAt(a.atlas.tex, level, layer % kPerRow * size + x, layer / kPerRow * size + y) / 64 * 128);
                toRoom.push_back({start + tile, start + tile + 128});
            }
        }
    }
    if (const auto it = a.own.find(layer); it != a.own.end() && level < kOwnLevels) fillOwn(a, layer, it->second, level, level + 1);
}

std::size_t pixelBytes(GLenum format, GLenum type) { return static_cast<std::size_t>(format == RED ? 1 : 4) * (type == FLOAT ? 4 : 1); }

void APIENTRY texImage2D(GLenum target, GLint level, GLint, GLsizei width, GLsizei height, GLint, GLenum format, GLenum type, const void* pixels) {
    if (level != 0) return;  // ponytail: a flat picture's own mip levels are not kept
    const Locked l;
    stateChanged = true;
    if (target >= TEXTURE_CUBE_MAP_POSITIVE_X && target < TEXTURE_CUBE_MAP_POSITIVE_X + 6) {
        if (pixels != nullptr && width == height && width > 0) uploadFace(cubeMaps[bound.cube[bound.unit]], static_cast<int>(target - TEXTURE_CUBE_MAP_POSITIVE_X), width, format, type, pixels);
    } else if (target == TEXTURE_2D) {
        upload(textures[bound.flat[bound.unit]], width, height, format, type, pixels);
    }
}
void APIENTRY texSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, const void* pixels) {
    if (level != 0 || target != TEXTURE_2D || pixels == nullptr) return;
    const Locked l;
    const GLuint name = bound.flat[bound.unit];
    subImage(textures[name], x, y, width, height, format, type, pixels);
}
void APIENTRY texImage3D(GLenum target, GLint level, GLint, GLsizei width, GLsizei height, GLsizei depth, GLint, GLenum, GLenum, const void*) {
    if (target != TEXTURE_2D_ARRAY || level != 0) return;
    const Locked l;
    stateChanged = true;
    TextureArray& a = textureArrays[bound.array[bound.unit]];
    releaseArray(a);
    a.depth = 0;
    if (width != kTile || height != kTile || depth <= 0) {  // ponytail: the block pictures alone, 16 x 16; a resource pack of bigger ones would need other sums in world.v.pica
        if (depth > 0) std::printf("[c3d] an array of %d x %d pictures is not kept\n", width, height);
        return;
    }
    const int rows = std::min(std::max(128, powerOfTwo((depth + kPerRow - 1) / kPerRow * kTile)), 1024);  // (128: its fifth level is 8, the GPU's least)
    if (!allocate(a.atlas.tex, nullptr, kPerRow * kTile, rows, kLevels - 1, GPU_RGBA5551)) return;
    a.depth = std::min(depth, rows / kTile * kPerRow);
    const std::size_t all = C3D_TexCalcTotalSize(a.atlas.tex.size, kLevels - 1);
    std::memset(a.atlas.tex.data, 0, all);
    if (atlasRoom != nullptr && roomOf == nullptr && all <= kAtlasRoom) roomOf = &a, toRoom.assign(1, {0, static_cast<u32>(all)});
    forgetQuads();
}
void APIENTRY texSubImage3D(GLenum target, GLint level, GLint, GLint, GLint z, GLsizei width, GLsizei height, GLsizei depth, GLenum, GLenum, const void* pixels) {
    if (target != TEXTURE_2D_ARRAY || pixels == nullptr || width != kTile >> level || height != width) return;
    const Locked l;
    const GLuint name = bound.array[bound.unit];
    const std::size_t bytes = static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4;
    TextureArray& a = textureArrays[name];
    for (GLsizei i = 0; i < depth; ++i) subLayer(a, level, z + i, static_cast<const u8*>(pixels) + bytes * static_cast<std::size_t>(i));
}
void APIENTRY texParameteri(GLenum target, GLenum name, GLint value) {
    const Locked l;
    stateChanged = true;
    if (target == TEXTURE_2D_ARRAY && name == TEXTURE_MAX_LEVEL) textureArrays[bound.array[bound.unit]].maxLevel = std::clamp(static_cast<int>(value), 0, kLevels - 1);
    if (target != TEXTURE_2D) return;
    Texture& t = textures[bound.flat[bound.unit]];
    (name == TEXTURE_MIN_FILTER ? t.smaller : name == TEXTURE_MAG_FILTER ? t.larger : name == TEXTURE_WRAP_S ? t.across : t.down) = static_cast<GLenum>(value);
}
void APIENTRY activeTexture(GLenum which) { bound.unit = (which - TEXTURE0) & 7; }
void APIENTRY bindTexture(GLenum target, GLuint name) {
    stateChanged = true;
    if (target == TEXTURE_2D) bound.flat[bound.unit] = name;
    if (target == TEXTURE_2D_ARRAY) bound.array[bound.unit] = name;
    if (target == TEXTURE_CUBE_MAP) bound.cube[bound.unit] = name;
}
void APIENTRY deleteTextures(GLsizei n, const GLuint* names) {
    const Locked l;
    stateChanged = true;
    for (GLsizei i = 0; i < n; ++i) {
        if (const auto it = textures.find(names[i]); it != textures.end()) release(it->second.tex, it->second.drawn), textures.erase(it);
        if (const auto it = cubeMaps.find(names[i]); it != cubeMaps.end()) release(it->second), cubeMaps.erase(it);
        if (const auto it = textureArrays.find(names[i]); it != textureArrays.end()) releaseArray(it->second), textureArrays.erase(it);
    }
}

// ---- buffers: linear memory the GPU reads where it lies ----
// How one draw of the world's quads goes: the lists for those with a picture of their own (and, where they are many, for those of the atlas), kept
// until the quads are written over: looking them out and sorting them was most of a frame's drawing.
struct QuadRun {
    u32 quads = 0, changes = 0, used = 0;
    bool inOrder = false, all = false;  // (all: the atlas' quads are drawn with the rest passed over)
    int atlas = 0;                      // how much of `list` is the atlas' quads
    std::vector<u16> list;
    std::vector<std::pair<int, int>> own;  // (layer, how much of the list)
};
constexpr std::size_t kChangeQuads = 256;  // (Buffer::changes counts for so many quads together)
struct Buffer {
    u8* data = nullptr;
    std::size_t size = 0;
    std::size_t quadIndices = 0;    // not 0: an index list of the world's quad pattern this long, not kept (kQuadIndices stands for it)
    u32 drawn = 0;
    std::vector<u32> read, apart;   // a bit for each 64 bytes, a quad of the world's: gone over (readQuads); drawn with a picture of its own
    std::vector<u32> changes;
    std::unordered_map<u32, QuadRun> runs;  // by their first quad
};
std::unordered_map<GLuint, Buffer> buffers;
struct Attribute {
    bool on = false;
    int size = 0;
    GLenum type = 0;
    int stride = 0;
    std::size_t offset = 0;
    GLuint buffer = 0;
};
struct VertexArray {
    std::array<Attribute, 8> attributes;
    GLuint elements = 0;
};
std::unordered_map<GLuint, VertexArray> vertexArrays;

GLuint boundName(GLenum target) {
    switch (target) {
        case ELEMENT_ARRAY_BUFFER: return vertexArrays[bound.vertexArray].elements;
        case COPY_READ_BUFFER: return bound.copyRead;
        case COPY_WRITE_BUFFER: return bound.copyWrite;
        default: return bound.buffer;
    }
}
void forgetQuads() {
    for (auto& [name, b] : buffers) std::fill(b.read.begin(), b.read.end(), 0u), b.runs.clear();
}
void written(Buffer& b, std::size_t from, std::size_t to) {
    if (b.read.empty() || from >= to) return;
    for (std::size_t c = from / 64 / kChangeQuads; c * kChangeQuads * 64 < to && c < b.changes.size(); ++c) ++b.changes[c];
    for (std::size_t q = from / 64; q * 64 < to; ++q) b.read[q / 32] &= ~(1u << (q % 32));
}
bool isQuadPattern(const void* data, std::size_t bytes) {
    if (data == nullptr || bytes < 24 || bytes % 24 != 0) return false;
    const auto* p = static_cast<const std::uint32_t*>(data);
    for (std::uint32_t i = 0, v = 0; i < bytes / 4; i += 6, v += 4)
        if (p[i] != v || p[i + 1] != v + 1 || p[i + 2] != v + 2 || p[i + 3] != v || p[i + 4] != v + 2 || p[i + 5] != v + 3) return false;
    return true;
}

bool namesChanged = true;  // (what drawWorld looked up may be another now)
void APIENTRY bindBuffer(GLenum target, GLuint name) {
    const Locked l;
    if (target == ELEMENT_ARRAY_BUFFER) vertexArrays[bound.vertexArray].elements = name, namesChanged = true;
    else (target == COPY_READ_BUFFER ? bound.copyRead : target == COPY_WRITE_BUFFER ? bound.copyWrite : bound.buffer) = name;
}
void APIENTRY bufferData(GLenum target, GLsizeiptr size, const void* data, GLenum) {
    const Locked l;
    Buffer& b = buffers[boundName(target)];
    release(b.data, b.drawn);
    b = {};
    if (size <= 0) return;
    if (isQuadPattern(data, static_cast<std::size_t>(size))) {
        b.quadIndices = static_cast<std::size_t>(size) / 4;
        return;
    }
    b.data = static_cast<u8*>(linear(static_cast<std::size_t>(size)));
    b.size = static_cast<std::size_t>(size);
    if (data != nullptr) std::memcpy(b.data, data, b.size);
}
// A write into bytes [at, at + size) of a buffer: now, or as the next frame opens when another thread wants what the GPU is reading.
// `keep` makes the write that can wait, with a copy of its bytes.
constexpr std::size_t kBig = 256 * 1024;  // (a buffer written over gets new memory up to this; of a bigger one each frame's parts are known)
bool partBeingRead(const Buffer& b, std::size_t at, std::size_t size) {
    if (!beingRead(b.drawn)) return false;
    if (b.size <= kBig) return true;
    const u8 *from = b.data + at, *to = from + size;
    for (u32 n = doneFrame + 1; n <= sentFrame; ++n) {
        const std::vector<Range>& read = numbered(n).read;
        if (std::any_of(read.begin(), read.end(), [&](const Range& r) { return r.from < to && from < r.to; })) return true;
    }
    return false;
}
void putWaiting() {  // (in the order they came)
    const auto writes = std::move(waiting);
    waiting.clear();
    for (const Write& w : writes) {
        const auto b = buffers.find(w.buffer);
        while (b != buffers.end() && partBeingRead(b->second, w.at, w.size)) waitForGpu(doneFrame + 1);
        w.put();
    }
}
template <typename Now, typename Keep> void write(GLuint name, std::size_t at, std::size_t size, const Now& now, const Keep& keep) {
    Buffer& b = buffers[name];
    if (!onDrawingThread() && (!waiting.empty() || partBeingRead(b, at, size))) {
        waiting.push_back({name, at, size, keep()});
        return;
    }
    if (!waiting.empty()) putWaiting();
    if (b.data != nullptr && at + size <= b.size && partBeingRead(b, at, size)) {
        if (b.size > kBig) {
            while (partBeingRead(b, at, size)) waitForGpu(doneFrame + 1);
        } else {
            u8* next = static_cast<u8*>(linear(b.size));
            if (size < b.size) std::memcpy(next, b.data, b.size);
            release(b.data, b.drawn);
            b.data = next, b.drawn = 0;
        }
    }
    now();
}
void putBytes(GLuint name, std::size_t at, const void* from, std::size_t size) {
    const auto it = buffers.find(name);
    if (it == buffers.end() || it->second.data == nullptr || at + size > it->second.size) return;
    std::memmove(it->second.data + at, from, size);
    written(it->second, at, at + size);
}
void APIENTRY bufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    if (size <= 0 || data == nullptr || offset < 0) return;
    const Locked l;
    const GLuint name = boundName(target);
    const auto at = static_cast<std::size_t>(offset), n = static_cast<std::size_t>(size);
    write(name, at, n, [&] { putBytes(name, at, data, n); }, [&] {
        const auto* p = static_cast<const u8*>(data);
        return [=, copy = std::vector<u8>(p, p + n)] { putBytes(name, at, copy.data(), n); };
    });
}
void APIENTRY copyBufferSubData(GLenum from, GLenum to, GLintptr readAt, GLintptr writeAt, GLsizeiptr size) {
    if (size <= 0 || readAt < 0 || writeAt < 0) return;
    const Locked l;
    const GLuint source = boundName(from), name = boundName(to);
    const auto at = static_cast<std::size_t>(readAt), n = static_cast<std::size_t>(size);
    const auto copy = [=] {
        const auto it = buffers.find(source);
        if (it != buffers.end() && it->second.data != nullptr && at + n <= it->second.size) putBytes(name, static_cast<std::size_t>(writeAt), it->second.data + at, n);
    };
    write(name, static_cast<std::size_t>(writeAt), n, copy, [&] { return copy; });
}
void APIENTRY deleteBuffers(GLsizei n, const GLuint* names) {
    const Locked l;
    for (GLsizei i = 0; i < n; ++i) {
        const auto it = buffers.find(names[i]);
        if (it == buffers.end()) continue;
        release(it->second.data, it->second.drawn);
        buffers.erase(it);
        namesChanged = true;
    }
}
void APIENTRY bindVertexArray(GLuint name) { bound.vertexArray = name; }
void APIENTRY deleteVertexArrays(GLsizei n, const GLuint* names) {
    const Locked l;
    namesChanged = true;
    for (GLsizei i = 0; i < n; ++i) vertexArrays.erase(names[i]);
}
void APIENTRY enableVertexAttribArray(GLuint index) {
    const Locked l;
    if (index < 8) vertexArrays[bound.vertexArray].attributes[index].on = true;
}
void APIENTRY vertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean, GLsizei stride, const void* offset) {
    if (index >= 8) return;
    const Locked l;
    namesChanged = true;
    Attribute& a = vertexArrays[bound.vertexArray].attributes[index];
    const int bytes = size * (type == FLOAT ? 4 : type == SHORT || type == UNSIGNED_SHORT ? 2 : 1);
    a = {a.on, size, type, stride != 0 ? stride : bytes, reinterpret_cast<std::uintptr_t>(offset), bound.buffer};
}

// ---- programs: known by their "// vk:" name; their uniforms by a number of their name ----
enum class Kind { Unknown, Gui, Panorama, World, Sky, Entity, Arm, Lines, Cracks, Blur };
enum Uniform {
    kProjection, kCutoff, kViewProj, kOffset, kFogColor, kFogRange, kEnvFog, kAlphaCut, kProj, kFog, kLight, kTint, kHurt, kShadeIsAlpha, kView,
    kForward, kRight, kUp, kTan, kHorizon, kZenith, kSunDir, kAngle, kStars, kGlow, kMoon, kEnd, kFlashX, kFlashZ, kFlash, kFade, kPicture, kUniforms
};
constexpr std::array<std::string_view, kUniforms> kUniformNames = {
    "uProjection", "uCutoff", "uViewProj", "uOffset", "uFogColor", "uFogRange", "uEnvFog", "uAlphaCut", "uProj", "uFog", "uLight", "uTint", "uHurt", "uShadeIsAlpha", "uView",
    "uForward", "uRight", "uUp", "uTan", "uHorizon", "uZenith", "uSunDir", "uAngle", "uStars", "uGlow", "uMoon", "uEnd", "uFlashX", "uFlashZ", "uFlash", "uFade", "uPicture"};
struct Program {
    Kind kind = Kind::Unknown;
    std::string name;
    std::array<std::array<float, 16>, kUniforms> values{};
    const float* operator[](Uniform u) const { return values[u].data(); }
};
std::unordered_map<GLuint, std::string> shaderNames;
std::unordered_map<GLuint, Program> programs;
Program* current = nullptr;

void APIENTRY shaderSource(GLuint shader, GLsizei count, const GLchar* const* strings, const GLint* lengths) {
    std::string source;
    for (GLsizei i = 0; i < count; ++i) source += lengths != nullptr && lengths[i] >= 0 ? std::string(strings[i], static_cast<std::size_t>(lengths[i])) : std::string(strings[i]);
    std::string& name = shaderNames[shader];
    name.clear();
    if (const std::size_t at = source.find("// vk: "); at != std::string::npos) name = source.substr(at + 7, source.find_first_of(" \r\n", at + 7) - at - 7);
}
void APIENTRY deleteShader(GLuint shader) { shaderNames.erase(shader); }
void APIENTRY attachShader(GLuint program, GLuint shader) {
    static constexpr std::pair<std::string_view, Kind> kKinds[] = {{"gui", Kind::Gui}, {"panorama", Kind::Panorama}, {"world", Kind::World}, {"sky", Kind::Sky}, {"entity", Kind::Entity},
        {"arm", Kind::Arm}, {"lines", Kind::Lines}, {"cracks", Kind::Cracks}, {"blur", Kind::Blur}};
    const std::string& name = shaderNames[shader];
    if (name.size() <= 5 || name.compare(name.size() - 5, 5, ".vert") != 0) return;
    Program& p = programs[program];
    p.name = name.substr(0, name.size() - 5);
    for (const auto& [known, kind] : kKinds)
        if (p.name == known) p.kind = kind;
}
void APIENTRY deleteProgram(GLuint program) {
    if (const auto it = programs.find(program); it != programs.end()) {
        if (current == &it->second) current = nullptr;
        programs.erase(it);
    }
}
void APIENTRY useProgram(GLuint program) {
    const auto it = programs.find(program);
    current = it != programs.end() ? &it->second : nullptr;
    stateChanged = true;
}
GLint APIENTRY getUniformLocation(GLuint, const GLchar* name) {
    for (std::size_t i = 0; i < kUniformNames.size(); ++i)
        if (kUniformNames[i] == name) return static_cast<GLint>(i);
    return -1;
}
void setUniform(GLint at, std::initializer_list<float> v) {
    if (at < 0 || at >= kUniforms || current == nullptr) return;
    std::copy(v.begin(), v.end(), current->values[static_cast<std::size_t>(at)].begin());
    if (at != kOffset && at != kFade) stateChanged = true;  // (the world's sections change their place and their fade alone)
}
void APIENTRY uniform1i(GLint at, GLint v) { setUniform(at, {static_cast<float>(v)}); }
void APIENTRY uniform1f(GLint at, GLfloat v) { setUniform(at, {v}); }
void APIENTRY uniform2f(GLint at, GLfloat a, GLfloat b) { setUniform(at, {a, b}); }
void APIENTRY uniform3f(GLint at, GLfloat a, GLfloat b, GLfloat c) { setUniform(at, {a, b, c}); }
void APIENTRY uniform4f(GLint at, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { setUniform(at, {a, b, c, d}); }
void APIENTRY uniformMatrix4fv(GLint at, GLsizei, GLboolean, const GLfloat* m) {
    if (at < 0 || at >= kUniforms || current == nullptr) return;
    std::copy_n(m, 16, current->values[static_cast<std::size_t>(at)].begin());
    stateChanged = true;
}

// ---- the rest of the state ----
struct Rect {
    int x = 0, y = 0, w = 0, h = 0;
};
Rect viewport{0, 0, kWidth, kHeight}, scissor;
bool blend = false, scissorTest = false, depthTest = false, depthWrite = true, cullFace = false;
int colourWrite = GPU_WRITE_COLOR;
GLenum cullWhich = BACK, frontFace = CCW, depthFunction = LESS;
GLenum blendFactors[4] = {ONE, ZERO, ONE, ZERO};
float blendConstant[4] = {0, 0, 0, 0}, clearColour[4] = {0, 0, 0, 0};
GLuint framebuffer = 0;
long skippedDraws = 0;

void skipDraw(const char* call, GLenum mode) {
    ++skippedDraws;
    static std::vector<std::string> seen;
    std::string what = std::string(call) + " " + (current == nullptr ? "(no program)" : current->name) + " mode " + std::to_string(mode) + (framebuffer != 0 ? " into a frame buffer" : "");
    if (std::find(seen.begin(), seen.end(), what) != seen.end()) return;
    std::printf("[c3d] skipped: %s\n", what.c_str());
    seen.push_back(std::move(what));
}

void setSwitch(GLenum what, bool on) {
    stateChanged = true;
    if (what == BLEND) blend = on;
    if (what == SCISSOR_TEST) scissorTest = on;
    if (what == DEPTH_TEST) depthTest = on;
    if (what == CULL_FACE) cullFace = on;
}
void APIENTRY enable(GLenum what) { setSwitch(what, true); }
void APIENTRY disable(GLenum what) { setSwitch(what, false); }
void APIENTRY setViewport(GLint x, GLint y, GLsizei w, GLsizei h) { viewport = {x, y, w, h}, stateChanged = true; }
void APIENTRY setScissor(GLint x, GLint y, GLsizei w, GLsizei h) { scissor = {x, y, w, h}, stateChanged = true; }
void APIENTRY blendColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { blendConstant[0] = r, blendConstant[1] = g, blendConstant[2] = b, blendConstant[3] = a, stateChanged = true; }
void APIENTRY blendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d) { blendFactors[0] = a, blendFactors[1] = b, blendFactors[2] = c, blendFactors[3] = d, stateChanged = true; }
void APIENTRY depthFunc(GLenum f) { depthFunction = f, stateChanged = true; }
void APIENTRY setCullFace(GLenum which) { cullWhich = which, stateChanged = true; }
void APIENTRY setFrontFace(GLenum which) { frontFace = which, stateChanged = true; }
void APIENTRY depthMask(GLboolean on) { depthWrite = on != 0, stateChanged = true; }
void APIENTRY colorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    colourWrite = (r ? GPU_WRITE_RED : 0) | (g ? GPU_WRITE_GREEN : 0) | (b ? GPU_WRITE_BLUE : 0) | (a ? GPU_WRITE_ALPHA : 0);
    stateChanged = true;
}
void APIENTRY setClearColor(GLfloat r, GLfloat g, GLfloat b, GLfloat a) { clearColour[0] = r, clearColour[1] = g, clearColour[2] = b, clearColour[3] = a; }
void APIENTRY bindFramebuffer(GLenum, GLuint name) { framebuffer = name; }
void APIENTRY getIntegerv(GLenum what, GLint* out) {
    if (what == VIEWPORT) out[0] = viewport.x, out[1] = viewport.y, out[2] = viewport.w, out[3] = viewport.h;
    else out[0] = what == 0x0D33 ? 1024 : 0;  // (GL_MAX_TEXTURE_SIZE)
}

// ---- drawing ----
DVLB_s* basicCode = nullptr;
DVLB_s* worldCode = nullptr;
DVLB_s* cubeCode = nullptr;
shaderProgram_s basicProgram, worldProgram, cubeProgram;
int basicDeep, worldDeep, cubeDeep, basicClip, basicPlace, basicUvScale, basicColourScale, basicShadeScale, basicColourAdd, basicFog, basicFogColour, basicFogged, basicFogMixed, worldClip, worldPlace, worldPictures, worldFog, worldFogPlane, worldFarFog, worldMixed, worldOwn, cubeClip, cubeLook;

// The world's two triangles a quad, for as many quads as a draw may have (more are drawn in pieces).
constexpr int kQuadsAtOnce = 8192;
u16* quadIndices = nullptr;

void loadShader(DVLB_s*& code, shaderProgram_s& program, const void* binary, std::size_t size) {
    code = DVLB_ParseFile(const_cast<u32*>(static_cast<const u32*>(binary)), size);
    shaderProgramInit(&program);
    shaderProgramSetVsh(&program, &code->DVLE[0]);
}

// An OpenGL matrix (column major, depth -w to w) as the PICA takes it: four rows, turned with the screen, depth -w to 0.
struct Clip {
    C3D_FVec rows[4];
    explicit Clip(const float* m) {
        const auto row = [&](int r, float scale, C3D_FVec& to) { to.x += m[r] * scale, to.y += m[4 + r] * scale, to.z += m[8 + r] * scale, to.w += m[12 + r] * scale; };
        for (C3D_FVec& r : rows) r = FVec4_New(0, 0, 0, 0);
        row(1, 1.0f, rows[0]);
        row(0, -1.0f, rows[1]);
        row(2, 0.5f, rows[2]);
        row(3, -0.5f, rows[2]);
        row(3, 1.0f, rows[3]);
    }
    void load(int uniform) const { std::copy_n(rows, 4, C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, uniform, 4)); }
};
// What 3D does to a draw (the shaders' `deep`): each corner is moved by eye * (x * w + y), w its distance. Flat things lie on the screen, the sky and
// the title's panorama are as far behind it as can be, and the world is between the two (stereo.hpp).
using Deep = std::array<float, 2>;
constexpr Deep kFlat{0.0f, 0.0f}, kFarOff{1.0f, 0.0f};
Deep inWorld() { return falcon::stereoLine(falcon::stereo); }
// With the slider part of the way up, that part of it, measured from what is far off (sliderDepth).
Deep deepNow(const Deep& deep) {
    const float part = static_cast<float>(frame().depth) / static_cast<float>(kEyesApart);
    return {1.0f - part + part * deep[0], part * deep[1]};
}
void setDeep(int uniform, const Deep& deep) {
    const Deep d = deepNow(deep);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uniform, d[0], d[1], 0.0f, 0.0f);
}
bool isPerspective(const float* m) { return m[3] != 0.0f || m[7] != 0.0f || m[11] != 0.0f; }

// A camera's depth is kept as the distance along its view (the PICA's w-buffer), in this many blocks: as fine far off as near, and what the GPU's
// own fog is looked up by (see depthFog). ponytail: what is farther is not told apart by depth; LODs would need more.
constexpr float kFarthest = 256.0f;

u32 packColour(float r, float g, float b, float a) {  // (the first in the lowest byte)
    const auto part = [](float v) { return static_cast<u32>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
    return part(r) | part(g) << 8 | part(b) << 16 | part(a) << 24;
}
GPU_BLENDFACTOR blendFactor(GLenum f) {
    switch (f) {
        case ZERO: return GPU_ZERO;
        case SRC_COLOR: return GPU_SRC_COLOR;
        case ONE_MINUS_SRC_COLOR: return GPU_ONE_MINUS_SRC_COLOR;
        case SRC_ALPHA: return GPU_SRC_ALPHA;
        case ONE_MINUS_SRC_ALPHA: return GPU_ONE_MINUS_SRC_ALPHA;
        case 0x0304: return GPU_DST_ALPHA;
        case 0x0305: return GPU_ONE_MINUS_DST_ALPHA;
        case DST_COLOR: return GPU_DST_COLOR;
        case ONE_MINUS_DST_COLOR: return GPU_ONE_MINUS_DST_COLOR;
        case CONSTANT_ALPHA: return GPU_CONSTANT_ALPHA;
        case ONE_MINUS_CONSTANT_ALPHA: return GPU_ONE_MINUS_CONSTANT_ALPHA;
        default: return GPU_ONE;
    }
}
GPU_TESTFUNC compare(GLenum f) {
    switch (f) {
        case LESS: return GPU_LESS;
        case EQUAL: return GPU_EQUAL;
        case LEQUAL: return GPU_LEQUAL;
        case 0x0204: return GPU_GREATER;
        case 0x0205: return GPU_NOTEQUAL;
        case 0x0206: return GPU_GEQUAL;
        case ALWAYS: return GPU_ALWAYS;
        default: return GPU_NEVER;
    }
}
// The viewport and the scissor on the turned screen; false when nothing is left to draw on.
bool applyRects(Rect view) {
    const int width = screenWidth();
    C3D_SetViewport(static_cast<u32>(view.y), static_cast<u32>(width - view.x - view.w), static_cast<u32>(view.h), static_cast<u32>(view.w));
    if (!scissorTest) {
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        return true;
    }
    const int left = std::clamp(scissor.x, 0, width), right = std::clamp(scissor.x + scissor.w, 0, width);
    const int bottom = std::clamp(scissor.y, 0, kHeight), top = std::clamp(scissor.y + scissor.h, 0, kHeight);
    if (left >= right || bottom >= top) return false;
    C3D_SetScissor(GPU_SCISSOR_NORMAL, static_cast<u32>(bottom), static_cast<u32>(width - right), static_cast<u32>(top), static_cast<u32>(width - left));
    return true;
}
void applyBlend(bool on, GLenum a, GLenum b, GLenum c, GLenum d) {
    if (on) C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, blendFactor(a), blendFactor(b), blendFactor(c), blendFactor(d));
    else C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
}
bool applyState(bool perspective) {
    applyBlend(blend, blendFactors[0], blendFactors[1], blendFactors[2], blendFactors[3]);
    C3D_BlendingColor(packColour(blendConstant[0], blendConstant[1], blendConstant[2], blendConstant[3]));
    C3D_DepthTest(depthTest, compare(depthFunction), static_cast<GPU_WRITEMASK>(colourWrite | (depthTest && depthWrite ? GPU_WRITE_DEPTH : 0)));
    if (perspective) C3D_DepthMap(false, 0.0f, 1.0f / kFarthest);
    else C3D_DepthMap(true, 1.0f, 1.0f);
    // (the turn is a rotation: what goes round one way still does)
    C3D_CullFace(!cullFace ? GPU_CULL_NONE : (cullWhich == BACK) == (frontFace == CCW) ? GPU_CULL_BACK_CCW : GPU_CULL_FRONT_CCW);
    return applyRects(viewport);
}
void alphaAbove(float cut) {  // alpha >= the cut-off, and not 0
    C3D_AlphaTest(true, GPU_GREATER, std::clamp(static_cast<int>(std::ceil(cut * 255.0f)) - 1, 0, 255));
}

// OpenGL's two fogs by distance (the render distance's haze, the medium's: an end not past its start is none; the thicker shows) are worked out
// by the vertex shaders into the colour's alpha, and a stage mixes the fog's colour in by it: the numbers for the shaders.
void setVertexFog(int uniform, float start, float end, float envStart, float envEnd) {
    const auto rise = [](float from, float to) { return to > from ? 1.0f / (to - from) : 0.0f; };
    const float haze = rise(start, end), medium = rise(envStart, envEnd);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, uniform, haze, -start * haze, medium, -envStart * medium);
}
// The GPU's own fog, by the depth, for a draw whose colour's alpha is taken (rain, clouds): the nearer-ending of the two stands for both.
void depthFog(const float* colour, float start, float end, float envStart, float envEnd) {
    const bool haze = end > start, medium = envEnd > envStart && (!haze || envEnd < end);
    if (!haze && !medium) {
        C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false);
        return;
    }
    if (medium) start = envStart, end = envEnd;
    static C3D_FogLut table;
    static float madeFor[2] = {0, 0};
    if (madeFor[0] != start || madeFor[1] != end) {
        madeFor[0] = start, madeFor[1] = end;
        float steps[256];
        const auto clear = [&](int i) { return std::clamp((end - static_cast<float>(i) * (kFarthest / 128.0f)) / (end - start), 0.0f, 1.0f); };
        for (int i = 0; i < 128; ++i) steps[i] = clear(i), steps[i + 128] = clear(i + 1) - clear(i);
        FogLut_FromArray(&table, steps);
    }
    C3D_FogLutBind(&table);
    C3D_FogGasMode(GPU_FOG, GPU_PLAIN_DENSITY, false);
    C3D_FogColor(packColour(colour[0], colour[1], colour[2], 0.0f));
}
void noFog() { C3D_FogGasMode(GPU_NO_FOG, GPU_PLAIN_DENSITY, false); }

// The colour stages: the first is the caller's, the rest pass it on.
C3D_TexEnv* stage(int i) {
    C3D_TexEnv* e = C3D_GetTexEnv(i);
    C3D_TexEnvInit(e);
    return e;
}
void pictureTimesColour(bool picture) {
    for (int i = 1; i < 6; ++i) stage(i);
    C3D_TexEnv* e = stage(0);
    if (picture) {
        C3D_TexEnvSrc(e, C3D_Both, GPU_TEXTURE0, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(e, C3D_Both, GPU_MODULATE);
    } else {
        C3D_TexEnvSrc(e, C3D_Both, GPU_PRIMARY_COLOR);
    }
}
// (the colour's alpha being the fog, the picture's own goes on)
void pictureAlphaAlone() {
    C3D_TexEnvSrc(C3D_GetTexEnv(0), C3D_Alpha, GPU_TEXTURE0);
    C3D_TexEnvFunc(C3D_GetTexEnv(0), C3D_Alpha, GPU_REPLACE);
}
void fogStage(int i, const float* colour) {
    C3D_TexEnv* e = stage(i);
    C3D_TexEnvSrc(e, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_PRIMARY_COLOR);
    C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
    C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
    C3D_TexEnvColor(e, packColour(colour[0], colour[1], colour[2], 0.0f));
}
// A flat picture onto the first unit, and the scale of its coordinates; false without one.
bool usePicture(GLuint name, float scale[2]) {
    scale[0] = scale[1] = 1.0f;
    const auto it = textures.find(name);
    if (it == textures.end() || it->second.tex.data == nullptr) {
        useTexture(0, nullptr);
        return false;
    }
    Texture& t = it->second;
    const auto filter = [](GLenum f) { return f == LINEAR || f == 0x2701 || f == 0x2703 ? GPU_LINEAR : GPU_NEAREST; };
    const bool whole = t.keptWidth() == t.tex.width && t.keptHeight() == t.tex.height;  // ponytail: a picture of another size than a power of two does not repeat
    const auto wrap = [&](GLenum w) { return w == REPEAT && whole ? GPU_REPEAT : GPU_CLAMP_TO_EDGE; };
    C3D_TexSetFilter(&t.tex, filter(t.larger), filter(t.smaller));
    C3D_TexSetWrap(&t.tex, wrap(t.across), wrap(t.down));
    useTexture(0, &t.tex);
    t.drawn = frameNumber;
    scale[0] = static_cast<float>(t.keptWidth()) / static_cast<float>(t.tex.width), scale[1] = static_cast<float>(t.keptHeight()) / static_cast<float>(t.tex.height);
    return true;
}

// The bound vertex array's attributes as the GPU's: attribute i goes to the shader's input inputs[i], one not there is (0, 0, 0, 1).
// All of them lie in one buffer, one after another, as every buffer of the game has them. Returns where vertex 0 is.
u8* useAttributes(std::initializer_list<int> inputs, std::size_t firstVertex, bool whole = true) {
    const VertexArray& va = vertexArrays[bound.vertexArray];
    const auto buffer = buffers.find(va.attributes[0].buffer);
    if (buffer == buffers.end() || buffer->second.data == nullptr) return nullptr;
    int order[8], n = 0;
    for (int i = 0; i < static_cast<int>(inputs.size()); ++i) {
        const Attribute& a = va.attributes[static_cast<std::size_t>(i)];
        if (!a.on || a.buffer != va.attributes[0].buffer) continue;
        int at = n++;  // (in the order they lie in)
        for (; at > 0 && va.attributes[static_cast<std::size_t>(order[at - 1])].offset > a.offset; --at) order[at] = order[at - 1];
        order[at] = i;
    }
    if (n == 0) return nullptr;
    C3D_AttrInfo* info = C3D_GetAttrInfo();
    AttrInfo_Init(info);
    u64 permutation = 0;
    unsigned have = 0;
    for (int k = 0; k < n; ++k) {
        const Attribute& a = va.attributes[static_cast<std::size_t>(order[k])];
        const GPU_FORMATS format = a.type == FLOAT ? GPU_FLOAT : a.type == SHORT || a.type == UNSIGNED_SHORT ? GPU_SHORT : GPU_UNSIGNED_BYTE;
        const int input = inputs.begin()[order[k]];
        AttrInfo_AddLoader(info, input, format, a.size);
        permutation |= static_cast<u64>(k) << (4 * k);
        have |= 1u << input;
    }
    for (int input = 0; input < 3; ++input)
        if ((have >> input & 1) == 0) C3D_FixedAttribSet(AttrInfo_AddFixed(info, input), 0.0f, 0.0f, 0.0f, 1.0f);
    const Attribute& first = va.attributes[static_cast<std::size_t>(order[0])];
    u8* start = buffer->second.data + first.offset + firstVertex * static_cast<std::size_t>(first.stride);
    C3D_BufInfo* info2 = C3D_GetBufInfo();
    BufInfo_Init(info2);
    BufInfo_Add(info2, start, first.stride, n, permutation);
    buffer->second.drawn = frameNumber;
    if (whole && buffer->second.size > kBig) frame().read.push_back({buffer->second.data, buffer->second.data + buffer->second.size});
    return start;
}
void count(int vertices) {
    ++figures.draws, figures.vertices += vertices;
    roomForADraw();
}

void setBasic(const Clip& clip, const float* offset, const float uvScale[2], C3D_FVec colourScale, C3D_FVec shadeScale, C3D_FVec colourAdd, const Deep& deep = kFlat) {
    C3D_BindProgram(&basicProgram);
    setDeep(basicDeep, deep);
    clip.load(basicClip);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, basicPlace, offset != nullptr ? offset[0] : 0.0f, offset != nullptr ? offset[1] : 0.0f, offset != nullptr ? offset[2] : 0.0f, 0.0f);
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, basicFogged, false);
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, basicFogMixed, false);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, basicUvScale, uvScale[0], uvScale[1], 0.0f, 0.0f);
    *C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, basicColourScale, 1) = colourScale;
    *C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, basicShadeScale, 1) = shadeScale;
    *C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, basicColourAdd, 1) = colourAdd;
}
const C3D_FVec kNone = FVec4_New(0, 0, 0, 0);
C3D_FVec all(float v) { return FVec4_New(v, v, v, v); }

// Corners made here (the sky, lines): a frame's own list.
struct Corner {
    float x, y, z, u, v;
    u32 colour;
};
void drawCorners(const Corner* corners, int quads) {
    C3D_AttrInfo* info = C3D_GetAttrInfo();
    AttrInfo_Init(info);
    AttrInfo_AddLoader(info, 0, GPU_FLOAT, 3);
    AttrInfo_AddLoader(info, 1, GPU_FLOAT, 2);
    AttrInfo_AddLoader(info, 2, GPU_UNSIGNED_BYTE, 4);
    C3D_BufInfo* buffer = C3D_GetBufInfo();
    BufInfo_Init(buffer);
    BufInfo_Add(buffer, corners, sizeof(Corner), 3, 0x210);
    C3D_DrawElements(GPU_TRIANGLES, quads * 6, C3D_UNSIGNED_SHORT, quadIndices);
    count(quads * 6);
}

void APIENTRY clear(GLbitfield mask) {
    if (framebuffer != 0 || (mask & (COLOR_BUFFER_BIT | DEPTH_BUFFER_BIT)) == 0) return;
    const Locked l;
    openFrame();
    const bool colour = (mask & COLOR_BUFFER_BIT) != 0, depth = (mask & DEPTH_BUFFER_BIT) != 0 && depthWrite;
    if (!scissorTest && colourWrite == GPU_WRITE_COLOR && fills < 8) {
        ++fills;
        endList();  // (the fill's turn comes after all that is drawn so far)
        const C3D_FrameBuf& f = targets[static_cast<int>(drawnOn)]->frameBuf;
        const u32 c = __builtin_bswap32(packColour(clearColour[0], clearColour[1], clearColour[2], clearColour[3])), bytes = static_cast<u32>(f.width) * f.height * 4;
        const u32 pixels = reinterpret_cast<u32>(f.colorBuf), depths = reinterpret_cast<u32>(f.depthBuf);
        constexpr u32 kFill = 1u | 2u << 8;  // (32 bits each)
        if (colour) list().push_back({{0x01000102, pixels, c, pixels + bytes, depth ? depths : 0, depth ? 0xFFFFFFu : 0, depth ? depths + bytes : 0, kFill | (depth ? kFill << 16 : 0)}});
        else if (depth) list().push_back({{0x01000102, depths, 0xFFFFFF, depths + bytes, 0, 0, 0, kFill}});
        C3D_SetFrameBuf(&targets[static_cast<int>(drawnOn)]->frameBuf);
        C3D_SetViewport(0, 0, f.width, f.height);
        stateChanged = true;
        return;
    }
    stateChanged = true;
    Corner* q = scratch<Corner>(4);
    if (q == nullptr || !applyRects({0, 0, screenWidth(), kHeight})) return;
    static constexpr float kPlain[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    const u32 c = packColour(clearColour[0], clearColour[1], clearColour[2], clearColour[3]);
    q[0] = {-1, -1, 0, 0, 0, c}, q[1] = {1, -1, 0, 0, 0, c}, q[2] = {1, 1, 0, 0, 0, c}, q[3] = {-1, 1, 0, 0, 0, c};
    const float one[2] = {1, 1};
    setBasic(Clip(kPlain), nullptr, one, all(1.0f / 255.0f), kNone, kNone);
    useTexture(0, nullptr), useTexture(1, nullptr);
    pictureTimesColour(false);
    applyBlend(false, ONE, ZERO, ONE, ZERO);
    C3D_DepthTest(true, GPU_ALWAYS, static_cast<GPU_WRITEMASK>((colour ? colourWrite : 0) | (depth ? GPU_WRITE_DEPTH : 0)));
    C3D_DepthMap(true, 0.0f, 1.0f);  // (the far end, wherever the corners are)
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    noFog();
    drawCorners(q, 1);
}

// The gui program: the picture times the colour, alpha 0 or under uCutoff dropped.
void drawGui(int first, int n) {
    if (!applyState(isPerspective((*current)[kProjection]))) return;
    const Attribute& colour = vertexArrays[bound.vertexArray].attributes[2];
    if (useAttributes({0, 1, 2}, static_cast<std::size_t>(first)) == nullptr) return;
    float scale[2];
    pictureTimesColour(usePicture(bound.flat[0], scale));
    useTexture(1, nullptr);
    setBasic(Clip((*current)[kProjection]), nullptr, scale, all(colour.type == FLOAT ? 1.0f : 1.0f / 255.0f), kNone, kNone, isPerspective((*current)[kProjection]) ? inWorld() : kFlat);
    alphaAbove((*current)[kCutoff][0]);
    noFog();
    C3D_DrawArrays(GPU_TRIANGLES, 0, n);
    count(n);
}

// The End portal's layers (Particles::renderEndPortals): the picture lies on the screen and not on the block. uPicture makes the place in it of a
// point of the world, times its distance, which the GPU divides by at each pixel; its last number says that it is in use.
void drawPortal(int first, int n) {
    const Program& p = *current;
    if (!applyState(isPerspective(p[kProj])) || useAttributes({0, 1, 2}, static_cast<std::size_t>(first)) == nullptr) return;
    float scale[2];
    if (!usePicture(bound.flat[0], scale)) return;
    C3D_Tex& t = textures.find(bound.flat[0])->second.tex;
    const u32 before = t.param;
    t.param = (before & ~GPU_TEXTURE_MODE(7)) | GPU_TEXTURE_MODE(GPU_TEX_PROJECTION);
    useTexture(0, &t), useTexture(1, nullptr);
    C3D_BindProgram(&cubeProgram);
    Clip(p[kProj]).load(cubeClip);
    setDeep(cubeDeep, inWorld());
    const float* const m = p[kPicture];
    for (int r = 0; r < 3; ++r) {
        const float by = r < 2 ? scale[r] : 1.0f;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, cubeLook + r, m[r] * by, m[4 + r] * by, m[8 + r] * by, m[12 + r] * by);
    }
    pictureTimesColour(false);
    C3D_TexEnv* const e = stage(0);
    C3D_TexEnvSrc(e, C3D_Both, GPU_TEXTURE0, GPU_CONSTANT);
    C3D_TexEnvFunc(e, C3D_Both, GPU_MODULATE);
    C3D_TexEnvColor(e, packColour(p[kTint][0], p[kTint][1], p[kTint][2], 1.0f));
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    noFog();
    C3D_DrawArrays(GPU_TRIANGLES, 0, n);
    count(n);
    t.param = before;
    useTexture(0, nullptr);  // (so that the next draw with this picture sends how it is read again)
}

// The entity and arm programs: the skin times shade * tint * light (or the shade as the alpha: uShadeIsAlpha), texels under 0.1 alpha dropped,
// fogged. The red of a hit is a second stage: what is lit times 0.7, plus 0.3 of red in that light.
void drawEntity(int first, int n) {
    const Program& p = *current;
    if (p[kPicture][15] > 0.0f) return drawPortal(first, n);
    if (!applyState(isPerspective(p[kProj])) || useAttributes({0, 1, 2}, static_cast<std::size_t>(first)) == nullptr) return;
    static constexpr float kWhite[3] = {1, 1, 1};
    const float *light = p[kLight], *tint = p.kind == Kind::Arm ? kWhite : p[kTint];
    const float hurt = 0.3f * p[kHurt][0];
    const bool shadeIsAlpha = p[kShadeIsAlpha][0] > 0.5f;
    float scale[2];
    const bool picture = usePicture(bound.flat[0], scale);
    pictureTimesColour(picture);
    useTexture(1, nullptr);
    if (hurt > 0.0f) {
        C3D_TexEnv* e = stage(1);
        C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvFunc(e, C3D_RGB, GPU_ADD);
        C3D_TexEnvColor(e, packColour(hurt * light[0], 0, 0, 0));
    }
    C3D_FVec colour = FVec4_New(tint[0] * light[0] * (1.0f - hurt), tint[1] * light[1] * (1.0f - hurt), tint[2] * light[2] * (1.0f - hurt), 0.0f);
    const C3D_FVec alpha = FVec4_New(0, 0, 0, 1);
    setBasic(Clip(p[kProj]), p[kOffset], scale, kNone, shadeIsAlpha ? alpha : colour, shadeIsAlpha ? colour : alpha, isPerspective(p[kProj]) ? inWorld() : kFlat);
    alphaAbove(shadeIsAlpha ? 0.0f : 0.1f);  // (a fade goes all the way to clear: the shader's cut is on the picture alone)
    const float* fog = p[kFog];
    const auto drawn = textures.find(bound.flat[0]);
    const bool plain = shadeIsAlpha && picture && drawn->second.keptWidth() * drawn->second.keptHeight() == 1;  // (the clouds: a white dot for a picture)
    if (shadeIsAlpha && !plain) {
        depthFog(p[kFogColor], fog[0], fog[1], fog[2], fog[3]);
    } else {
        noFog();
        C3D_BoolUnifSet(GPU_VERTEX_SHADER, basicFogged, true);
        setVertexFog(basicFog, fog[0], fog[1], fog[2], fog[3]);
        if (plain) {
            C3D_BoolUnifSet(GPU_VERTEX_SHADER, basicFogMixed, true);
            C3D_FVUnifSet(GPU_VERTEX_SHADER, basicFogColour, p[kFogColor][0], p[kFogColor][1], p[kFogColor][2], 0.0f);
        } else {
            if (picture) pictureAlphaAlone();
            fogStage(2, p[kFogColor]);
        }
    }
    C3D_DrawArrays(GPU_TRIANGLES, 0, n);
    count(n);
}

// The lines program (the block outline, debug lines): a colour per vertex. The PICA has no lines, so each is made a strip a pixel wide that faces
// the camera. ponytail: that needs a perspective whose camera is at 0, 0, 0, as the world's is.
void drawLines(GLenum mode, int first, int n) {
    const float* m = (*current)[kViewProj];
    if (!applyState(isPerspective(m))) return;
    const float one[2] = {1, 1};
    useTexture(0, nullptr), useTexture(1, nullptr);
    pictureTimesColour(false);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    noFog();
    if (mode == TRIANGLES) {
        if (useAttributes({0, 2}, static_cast<std::size_t>(first)) == nullptr) return;
        setBasic(Clip(m), nullptr, one, all(1.0f), kNone, kNone, isPerspective(m) ? inWorld() : kFlat);
        C3D_DrawArrays(GPU_TRIANGLES, 0, n);
        count(n);
        return;
    }
    const Attribute& a = vertexArrays[bound.vertexArray].attributes[0];
    const auto buffer = buffers.find(a.buffer);
    if (buffer == buffers.end() || a.stride != 28 || static_cast<std::size_t>(first + n) * 28 > buffer->second.size) return;
    const auto* v = reinterpret_cast<const float*>(buffer->second.data + first * 28);
    const float perUnit = std::sqrt(m[1] * m[1] + m[5] * m[5] + m[9] * m[9]) * static_cast<float>(viewport.h) * 0.5f;  // pixels a block takes, one block off
    n = std::min(n / 2, kQuadsAtOnce) * 2;
    Corner* corners = scratch<Corner>(static_cast<std::size_t>(n) * 2);
    if (corners == nullptr || perUnit <= 0.0f) return;
    for (int i = 0; i < n; i += 2) {
        const float *p = v + i * 7, *q = p + 7;
        const float d[3] = {q[0] - p[0], q[1] - p[1], q[2] - p[2]};
        float side[3] = {d[1] * p[2] - d[2] * p[1], d[2] * p[0] - d[0] * p[2], d[0] * p[1] - d[1] * p[0]};
        const float length = std::sqrt(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);
        for (float& s : side) s = length > 0.0f ? s / length : 0.0f;
        for (int end = 0; end < 2; ++end) {
            const float* at = end == 0 ? p : q;
            const float far = std::max(0.05f, m[3] * at[0] + m[7] * at[1] + m[11] * at[2] + m[15]), half = 0.5f * far / perUnit;
            const u32 colour = packColour(at[3], at[4], at[5], at[6]);
            Corner* c = corners + i * 2 + end * 2;
            const float to = end == 0 ? half : -half;  // (round the strip)
            c[0] = {at[0] + side[0] * to, at[1] + side[1] * to, at[2] + side[2] * to, 0, 0, colour};
            c[1] = {at[0] - side[0] * to, at[1] - side[1] * to, at[2] - side[2] * to, 0, 0, colour};
        }
    }
    C3D_CullFace(GPU_CULL_NONE);
    setBasic(Clip(m), nullptr, one, all(1.0f / 255.0f), kNone, kNone, isPerspective(m) ? inWorld() : kFlat);
    drawCorners(corners, n / 2);
}

// The cracks program: the destroy stage's picture alone (the blend multiplies it into what is there), texels under 0.01 alpha dropped.
void drawCracks(int first, int n) {
    if (!applyState(true) || useAttributes({0, 1}, static_cast<std::size_t>(first)) == nullptr) return;
    float scale[2];
    pictureTimesColour(usePicture(bound.flat[0], scale));
    useTexture(1, nullptr);
    setBasic(Clip((*current)[kViewProj]), nullptr, scale, kNone, kNone, all(1.0f), inWorld());
    alphaAbove(0.01f);
    noFog();
    C3D_DrawArrays(GPU_TRIANGLES, 0, n);
    count(n);
}

// ---- the sky program (in OpenGL a triangle over the screen, coloured per pixel by the direction through it) ----
struct Vec3 {
    float x, y, z;
};
Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 normalize(Vec3 a) { return a * (1.0f / std::sqrt(dot(a, a))); }

// Here: a grid over the screen (and a little past its sides: 3D moves it), each corner coloured by the shader's sums for its direction, then the End's sky, the stars, the End's flash,
// the sun and the moon as squares in the directions they lie in, put on the screen by a matrix of the camera's axes.
void drawSky() {
    const Program& p = *current;
    const auto vector = [&](Uniform u) { return Vec3{p[u][0], p[u][1], p[u][2]}; };
    const Vec3 forward = vector(kForward), right = vector(kRight), up = vector(kUp), horizon = vector(kHorizon), zenith = vector(kZenith), sun = vector(kSunDir);
    const float *tan = p[kTan], *glow = p[kGlow];
    if (tan[0] <= 0.0f || tan[1] <= 0.0f || !applyRects(viewport)) return;
    const float camera[16] = {right.x / tan[0], up.x / tan[1], 0, forward.x, right.y / tan[0], up.y / tan[1], 0, forward.y, right.z / tan[0], up.z / tan[1], 0, forward.z, 0, 0, 0, 0};
    const Clip clip(camera);
    const auto paint = [&](const Corner* corners, int quads, GLuint picture, GLenum source, GLenum destination, bool added) {
        float scale[2] = {1, 1};
        const bool has = picture != 0 && usePicture(picture, scale);
        if (picture != 0 && !has) return;
        if (!has) useTexture(0, nullptr);
        pictureTimesColour(has);
        applyBlend(added, source, destination, source, destination);
        setBasic(clip, nullptr, scale, all(1.0f / 255.0f), kNone, kNone, kFarOff);
        drawCorners(corners, quads);
    };
    useTexture(1, nullptr);
    noFog();
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_DepthTest(false, GPU_ALWAYS, static_cast<GPU_WRITEMASK>(colourWrite));
    C3D_DepthMap(true, 1.0f, 1.0f);
    C3D_CullFace(GPU_CULL_NONE);

    const bool sunUp = dot(sun, sun) > 0.25f;
    const Vec3 flatSun = {sun.x, 0.0f, sun.z};
    const bool glows = sunUp && glow[3] > 0.0f && dot(flatSun, flatSun) > 1.0e-8f;
    const Vec3 towardsGlow = glows ? normalize(flatSun) : flatSun, acrossGlow = cross({0, 1, 0}, towardsGlow);
    const auto glowAt = [&](const Vec3& d) {
        const float ds = glows ? dot(d, towardsGlow) : 0.0f;
        if (ds <= 0.05f) return 0.0f;
        const float qx = dot(d, acrossGlow) * (100.0f / ds), qy = d.y * (100.0f / ds);
        return glow[3] * std::clamp(1.0f - std::sqrt(qx * qx + qy * qy) / 120.0f, 0.0f, 1.0f);
    };
    constexpr int kAcross = 16, kDown = 12;
    Corner grid[(kDown + 1) * (kAcross + 1)];
    for (int j = 0; j <= kDown; ++j) {
        for (int i = 0; i <= kAcross; ++i) {
            const Vec3 at = forward + right * ((-1.05f + 2.1f * static_cast<float>(i) / kAcross) * tan[0]) + up * ((-1.0f + 2.0f * static_cast<float>(j) / kDown) * tan[1]);
            const Vec3 d = normalize(at);
            const float k = std::pow(std::clamp(d.y, 0.0f, 1.0f), 0.55f);
            float c[3] = {horizon.x + (zenith.x - horizon.x) * k, horizon.y + (zenith.y - horizon.y) * k, horizon.z + (zenith.z - horizon.z) * k};
            const float f = glowAt(d);
            for (int n = 0; n < 3; ++n) c[n] += (glow[n] - c[n]) * f;
            grid[j * (kAcross + 1) + i] = {at.x, at.y, at.z, 0, 0, packColour(c[0], c[1], c[2], 1.0f)};
        }
    }
    Corner* corners = scratch<Corner>(kAcross * kDown * 4);
    if (corners == nullptr) return;
    Corner* to = corners;
    for (int j = 0; j < kDown; ++j)
        for (int i = 0; i < kAcross; ++i)
            for (const int at : {0, 1, kAcross + 2, kAcross + 1}) *to++ = grid[j * (kAcross + 1) + i + at];
    paint(corners, kAcross * kDown, 0, ONE, ZERO, false);

    // The End's sky (the shader's cube): its picture 16 times across each face of a cube 100 blocks out, times 40/255.
    if (p[kEnd][0] > 0.5f && (corners = scratch<Corner>(24)) != nullptr) {
        const u32 shade = packColour(40.0f / 255.0f, 40.0f / 255.0f, 40.0f / 255.0f, 1.0f);
        for (int face = 0; face < 6; ++face) {
            for (int k = 0; k < 4; ++k) {
                const float u = k == 1 || k == 2 ? 100.0f : -100.0f, v = k >= 2 ? 100.0f : -100.0f;
                const Vec3 at = face == 0 ? Vec3{u, -100, v} : face == 1 ? Vec3{u, 100, -v} : face == 2 ? Vec3{u, -v, -100} : face == 3 ? Vec3{u, v, 100} : face == 4 ? Vec3{100, u, v} : Vec3{-100, -u, v};
                corners[face * 4 + k] = {at.x, at.y, at.z, k == 1 || k == 2 ? 16.0f : 0.0f, k >= 2 ? 16.0f : 0.0f, shade};
            }
        }
        paint(corners, 6, bound.flat[1], ONE, ZERO, false);
    }

    // The stars (the shader lights cells of a hash; here 1500 fixed directions, as many as the game has), turning with the sun.
    if (const float stars = p[kStars][0]; stars > 0.0f) {
        struct Star {
            Vec3 d;
            float bright;
        };
        static std::vector<Star> sky;
        if (sky.empty()) {
            u32 seed = 10842;  // (any fixed seed: the same stars every night)
            const auto next = [&] { return static_cast<float>(seed = seed * 1664525u + 1013904223u) / 4294967296.0f; };
            while (sky.size() < 1500) {
                const Vec3 d = {next() * 2 - 1, next() * 2 - 1, next() * 2 - 1};
                const float l = dot(d, d);
                if (l >= 0.01f && l <= 1.0f) sky.push_back({normalize(d), 0.7f + 0.3f * next()});
            }
        }
        const float s = p[kAngle][0], c = p[kAngle][1], half = 1.2f * tan[1] / static_cast<float>(kHeight);  // (a dot of a little over a pixel)
        if ((corners = scratch<Corner>(sky.size() * 4)) != nullptr) {
            to = corners;
            for (const Star& star : sky) {
                const Vec3 d = {star.d.x * c - star.d.y * s, star.d.x * s + star.d.y * c, star.d.z};  // (the shader's turn, undone)
                if (d.y <= -0.02f || dot(d, forward) < 0.3f) continue;
                const float b = std::min(stars * 2.0f * star.bright, 1.0f) * (1.0f - glowAt(d));  // (the glow lies over them)
                const u32 colour = packColour(b, b, b, 1.0f);
                for (const auto& [i, j] : {std::pair{-half, -half}, std::pair{half, -half}, std::pair{half, half}, std::pair{-half, half}}) {
                    const Vec3 at = d + right * i + up * j;
                    *to++ = {at.x, at.y, at.z, 0, 0, colour};
                }
            }
            if (to != corners) paint(corners, static_cast<int>(to - corners) / 4, 0, ONE, ONE, true);
        }
    }

    // A square of a picture a hundred blocks off, `half` blocks to each side, added by its alpha.
    const auto square = [&](Vec3 towards, Vec3 x, Vec3 y, float half, GLuint picture, float u0, float v0, float u1, float v1, u32 colour) {
        Corner* q = scratch<Corner>(4);
        if (q == nullptr) return;
        const Vec3 middle = towards * 100.0f;
        int k = 0;
        for (const auto& [i, j] : {std::pair{-1.0f, -1.0f}, std::pair{1.0f, -1.0f}, std::pair{1.0f, 1.0f}, std::pair{-1.0f, 1.0f}}) {
            const Vec3 at = middle + x * (i * half) + y * (j * half);
            q[k++] = {at.x, at.y, at.z, i < 0 ? u0 : u1, j < 0 ? v0 : v1, colour};
        }
        paint(q, 1, picture, SRC_ALPHA, ONE, true);
    };
    if (const float flash = p[kFlash][0]; flash > 0.0f && bound.flat[3] != 0) {
        const Vec3 x = vector(kFlashX), z = vector(kFlashZ);
        square(cross(z, x), x, z, 60.0f, bound.flat[3], 0, 0, 1, 1, packColour(flash, flash, flash, 1.0f));
    }
    if (sunUp && bound.flat[0] != 0) {
        const Vec3 across = {0, 0, 1}, moon = sun * -1.0f;
        const float face = 1.0f + p[kMoon][0];
        square(sun, across, cross(across, sun), 30.0f, bound.flat[0], 0, 0, 1, 1.0f / 9.0f, 0xFFFFFFFFu);
        square(moon, across, cross(across, moon), 20.0f, bound.flat[0], 1, (1.0f + face) / 9.0f, 0, face / 9.0f, 0xFFFFFFFFu);
    }
}

// ---- the world program ----
struct PackedVertex {  // (render/world_renderer.cpp's)
    std::int16_t x, y, z, u, v;
    std::uint16_t extra;  // the layer | sky light's low bits << 12
    u8 r, g, b, a;
};
static_assert(sizeof(PackedVertex) == 16);

// What the GPU reads in its place (world.v.pica): the picture's place in the atlas and the light worked out, once a quad.
struct DrawnVertex {
    std::int16_t x, y, z, u, v;  // u, v: from -32768 up: kUnits a picture in the atlas; or 1024 a picture, of one on its own
    u8 sky, block;               // 0 to 60; of a quad with a picture on its own, two bits of the picture's number over each
    u8 r, g, b, inAtlas;         // inAtlas: 1, or 0 for a picture on its own
};
static_assert(sizeof(DrawnVertex) == 16);
constexpr int kUnits = 240;           // (15 a texel; the last picture's u ends at -17408, under all the mesher's own)
constexpr int kLeastMeshed = -17000;  // (the mesher's go no lower than a section's 16 blocks, -16384)
int layerOf(const DrawnVertex* v) {   // (of a quad with a picture on its own)
    int layer = 0;
    for (int i = 0; i < 4; ++i) layer |= (v[i].sky >> 6 | v[i].block >> 6 << 2) << (4 * i);
    return layer;
}

// Goes over quads [first, first + n) of a buffer that were written since they were last drawn: PackedVertex is made DrawnVertex. The mesher counts
// u and v from the section's corner; they are moved to start in the picture's first copy. A quad that repeats its picture, or whose layer is soft,
// gets a bit in `apart`. A quad gone over before is known by its u and comes out the same, or on its own if its layer has become soft.
void readQuads(Buffer& b, const TextureArray& pictures, std::size_t first, std::size_t n) {
    if (b.read.empty()) b.read.assign(b.size / 64 / 32 + 1, 0), b.apart.assign(b.size / 64 / 32 + 1, 0), b.changes.assign(b.size / 64 / kChangeQuads + 1, 0);
    for (std::size_t q = first; q < first + n; ++q) {
        if (b.read[q / 32] == ~0u) {
            q |= 31;
            continue;
        }
        const u32 bit = 1u << (q % 32);
        if ((b.read[q / 32] & bit) != 0) continue;
        b.read[q / 32] |= bit;
        auto* packed = reinterpret_cast<PackedVertex*>(b.data + q * 64);
        auto* drawn = reinterpret_cast<DrawnVertex*>(packed);
        int u[4], w[4], layer = packed[0].extra & 4095;
        if (std::min({packed[0].u, packed[1].u, packed[2].u, packed[3].u}) < kLeastMeshed) {
            if (drawn[0].inAtlas == 0) {
                b.apart[q / 32] |= bit;
                continue;
            }
            const int column = (drawn[0].u + 32768) / kUnits, row = (drawn[0].v + 32768) / kUnits;
            layer = row * kPerRow + column;
            if (pictures.soft.count(layer) == 0) {
                b.apart[q / 32] &= ~bit;
                continue;
            }
            for (int i = 0; i < 4; ++i) {
                u[i] = (drawn[i].u + 32768 - column * kUnits) * 1024 / kUnits, w[i] = (drawn[i].v + 32768 - row * kUnits) * 1024 / kUnits;
            }
        } else {
            for (int i = 0; i < 4; ++i) {
                u[i] = packed[i].u, w[i] = packed[i].v;
                const unsigned low = packed[i].extra >> 12, high = packed[i].a;
                drawn[i].sky = static_cast<u8>(low | (high & 3) << 4), drawn[i].block = static_cast<u8>(high >> 2);
            }
        }
        const int moveU = (std::min({u[0], u[1], u[2], u[3]}) + 2) & ~1023, moveV = (std::min({w[0], w[1], w[2], w[3]}) + 2) & ~1023;  // (2: a corner a hair before the edge belongs to it)
        const bool apart = std::max({u[0], u[1], u[2], u[3]}) - moveU > 1026 || std::max({w[0], w[1], w[2], w[3]}) - moveV > 1026 || pictures.soft.count(layer) != 0;
        const auto inPicture = [](int at, int picture) { return static_cast<std::int16_t>(-32768 + picture * kUnits + std::clamp((at * kUnits + 512) >> 10, 1, kUnits - 1)); };  // (1: not into the next one)
        for (int i = 0; i < 4; ++i) {
            const int x = u[i] - moveU, y = w[i] - moveV;
            if (apart) {
                drawn[i].u = static_cast<std::int16_t>(std::max(x, 0) - 32768), drawn[i].v = static_cast<std::int16_t>(std::max(y, 0) - 32768);
                drawn[i].sky = static_cast<u8>(drawn[i].sky | (layer >> (4 * i) & 3) << 6), drawn[i].block = static_cast<u8>(drawn[i].block | (layer >> (4 * i + 2) & 3) << 6);
            } else {
                drawn[i].u = inPicture(x, layer % kPerRow), drawn[i].v = inPicture(y, layer / kPerRow);
            }
            drawn[i].inAtlas = apart ? 0 : 1;
        }
        if (apart) b.apart[q / 32] |= bit;
        else b.apart[q / 32] &= ~bit;
    }
}

const QuadRun& runOf(Buffer& b, const TextureArray& pictures, std::size_t from, std::size_t n, bool inOrder) {
    QuadRun& run = b.runs[static_cast<u32>(from)];
    run.used = frameNumber;
    const auto changes = [&] {  // (they only go up: the sum is the same only if none did)
        u32 sum = 1;
        for (std::size_t c = from / kChangeQuads; c * kChangeQuads < from + n && c < b.changes.size(); ++c) sum += b.changes[c];
        return sum;
    };
    if (run.quads == n && run.inOrder == inOrder && !b.changes.empty() && run.changes == changes()) return run;
    readQuads(b, pictures, from, n);
    run.quads = static_cast<u32>(n), run.inOrder = inOrder, run.changes = changes();
    static std::vector<u32> apart;  // (layer << 16 | quad)
    apart.clear();
    for (std::size_t q = from; q < from + n; ++q) {
        if ((b.apart[q / 32] >> (q % 32) & 1) != 0) apart.push_back(static_cast<u32>(layerOf(reinterpret_cast<const DrawnVertex*>(b.data + q * 64))) << 16 | static_cast<u32>(q - from));
    }
    if (!inOrder) std::sort(apart.begin(), apart.end());
    run.all = apart.size() * 4 < n, run.atlas = 0;
    run.list.clear(), run.own.clear();
    run.list.reserve((run.all ? apart.size() : n) * 6);
    const auto add = [&](u32 quad) {
        for (const u32 k : {0u, 1u, 2u, 0u, 2u, 3u}) run.list.push_back(static_cast<u16>(quad * 4 + k));
    };
    if (!run.all) {
        for (std::size_t q = from; q < from + n; ++q)
            if ((b.apart[q / 32] >> (q % 32) & 1) == 0) add(static_cast<u32>(q - from));
        run.atlas = static_cast<int>(run.list.size());
    }
    for (const u32 q : apart) {
        const int layer = static_cast<int>(q >> 16);
        if (run.own.empty() || run.own.back().first != layer) run.own.push_back({layer, 0});
        run.own.back().second += 6;
        add(q & 0xFFFF);
    }
    return run;
}

void setWorldPictures(const TextureArray& a, bool own) {
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, worldOwn, own);
    if (own) C3D_BoolUnifSet(GPU_VERTEX_SHADER, worldMixed, false);
    constexpr float kOwnScale = 1.0f / 1024.0f / kOwnRepeat, kScale = static_cast<float>(kTile) / kUnits;
    C3D_FVUnifSet(GPU_VERTEX_SHADER, worldPictures, own ? kOwnScale : kScale / a.atlas.tex.width, own ? kOwnScale : kScale / a.atlas.tex.height, 0.0f, 0.0f);
}

// The world: quads of PackedVertex read where they lie, each texel times the tint and the light map, fogged, with uAlphaCut's cut-off. First those
// of the atlas in one draw, then those with a picture of their own, a draw for each picture (in the buffer's order where the draw is a
// see-through one). ponytail: the light the player carries (uHeldLight) is not drawn, as on the Wii.
// What the GPU's time goes to (testDrawing): what is left out now.
enum class Without { Nothing, FastPictures, World, WorldAway, WorldPixels, WorldCorners, WorldLevels, Sky, Models, Gui, All, Count };
constexpr std::array<const char*, static_cast<std::size_t>(Without::Count)> kWithout = {"all", "the world's pictures in main memory", "no world", "the world behind the camera", "the world without pixels", "the world's first corner over and over", "the world with one level of its pictures", "no sky", "no models", "no GUI", "nothing"};
Without without = Without::Nothing;
bool leftOut(Kind kind) {
    switch (without) {
        case Without::Nothing: return false;
        case Without::World: return kind == Kind::World;
        case Without::Sky: return kind == Kind::Sky;
        case Without::Models: return kind == Kind::Entity || kind == Kind::Arm;
        case Without::Gui: return kind == Kind::Gui;
        case Without::All: return true;
        default: return false;
    }
}

// Where a section is, and all that follows from it (world.v.pica): `clip` from 1/1024ths of a block from the camera, `at` its corner in blocks, `f` the two
// fogs as setVertexFog has them, by the block.
bool farWorld = false;  // (3D: the world drawn now is what both eyes share, see shareWithBothEyes)
void setSection(const Clip& clip, const std::array<float, 3>& at, bool deep, const std::array<float, 4>& f) {
    constexpr float kSmall = 1024.0f;
    C3D_FVec* rows = C3D_FVUnifWritePtr(GPU_VERTEX_SHADER, worldClip, 4);
    for (int i = 0; i < 4; ++i) {
        rows[i] = clip.rows[i];
        rows[i].w += (rows[i].x * at[0] + rows[i].y * at[1] + rows[i].z * at[2]) * kSmall;
    }
    const C3D_FVec& w = rows[3];
    const Deep move = deepNow(!deep ? kFlat : farWorld ? kFarOff : inWorld());
    C3D_FVUnifSet(GPU_VERTEX_SHADER, worldDeep, move[0] * w.x, move[0] * w.y, move[0] * w.z, move[0] * w.w + move[1]);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, worldPlace, at[0] * kSmall, at[1] * kSmall, at[2] * kSmall, 0.0f);
    // The fog as a plane: the distance grows nearly evenly over 16 blocks, once they are some way off.
    constexpr float kRound = 15.0f;  // (from its middle to its corners, 13.9, and what sticks out)
    const float x = at[0] + 8.0f, y = at[1] + 8.0f, z = at[2] + 8.0f, far = std::sqrt(x * x + y * y + z * z), from = far - kRound, to = far + kRound;
    const auto fogs = [&](float d) { return std::pair{f[0] * d + f[1], f[2] * d + f[3]}; };
    const auto [haze0, medium0] = fogs(from);
    const auto [haze1, medium1] = fogs(to);
    float by = 0.0f, plus = 0.0f;
    bool even = haze1 <= 0.0f && medium1 <= 0.0f;  // (none in it)
    if (!even && from > 0.0f) {
        const bool haze = haze0 >= medium0;
        by = haze ? f[0] : f[2], plus = haze ? f[1] : f[3];
        even = haze == (haze1 >= medium1) && std::max(haze0, medium0) >= 0.0f && by * kRound * kRound < 0.04f * from;  // (at most 0.02 off)
    }
    C3D_BoolUnifSet(GPU_VERTEX_SHADER, worldFarFog, even);
    if (even) {
        const float g = far > 0.0f ? by / far : 0.0f;
        C3D_FVUnifSet(GPU_VERTEX_SHADER, worldFogPlane, g * x / kSmall, g * y / kSmall, g * z / kSmall, by * far - g * 8.0f * (x + y + z) + plus);
    }
}

void drawWorld(GLsizei indices, GLenum type, const void* offset, GLint base) {
    const Program& p = *current;
    // (looked up once for the hundreds of draws one after another)
    static const VertexArray* array = nullptr;
    static Buffer *elements = nullptr, *vertices = nullptr;
    static TextureArray* pictures = nullptr;
    static GLuint lookedUp = 0;
    if (stateChanged || namesChanged || lookedUp != bound.vertexArray) {
        namesChanged = false, lookedUp = bound.vertexArray;
        array = &vertexArrays[bound.vertexArray];
        const auto e = buffers.find(array->elements), v = buffers.find(array->attributes[0].buffer);
        const auto t = textureArrays.find(bound.array[0]);
        elements = e != buffers.end() ? &e->second : nullptr, vertices = v != buffers.end() ? &v->second : nullptr;
        pictures = t != textureArrays.end() ? &t->second : nullptr;
    }
    if (elements == nullptr || vertices == nullptr || vertices->data == nullptr || pictures == nullptr || pictures->atlas.tex.data == nullptr) return;
    const VertexArray& va = *array;
    Buffer& b = *vertices;
    TextureArray& a = *pictures;
    C3D_Tex& pictureOf = a.fast.data != nullptr && without != Without::FastPictures ? a.fast : a.atlas.tex;
    const std::size_t firstIndex = reinterpret_cast<std::uintptr_t>(offset) / 4, start = va.attributes[0].offset / 16 + firstIndex / 6 * 4 + static_cast<std::size_t>(base);
    const std::size_t quads = static_cast<std::size_t>(indices) / 6;
    if (type != UNSIGNED_INT || firstIndex % 6 != 0 || start % 4 != 0 || firstIndex + static_cast<std::size_t>(indices) > elements->quadIndices || (start + quads * 4) * 16 > b.size ||
        va.attributes[0].stride != 16) {
        skipDraw("not quads:", TRIANGLES);
        return;
    }
    constexpr float kSmall = 1024.0f;
    static std::array<float, 16> clipFor;
    static std::array<float, 3> sectionAt;
    static bool sectionSet = false;
    static float faded = 1.0f;  // (what the stage of Chunk Fade was last set to)
    static bool onScreen = true;
    static Clip smallClip(clipFor.data());
    static std::array<float, 4> fogs;
    const float cut = p[kAlphaCut][0];
    if (stateChanged) {
        stateChanged = false;
        std::memcpy(clipFor.data(), p[kViewProj], sizeof(clipFor));
        onScreen = applyState(isPerspective(clipFor.data()));
        C3D_BindProgram(&worldProgram);
        const auto light = textures.find(bound.flat[2]);
        const bool lit = light != textures.end() && light->second.tex.data != nullptr;
        pictureTimesColour(true);
        pictureAlphaAlone();
        fogStage(2, p[kFogColor]);
        if (lit) {
            C3D_TexEnv* e = stage(1);
            C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_TEXTURE1);
            C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE);
            C3D_TexSetFilter(&light->second.tex, GPU_LINEAR, GPU_LINEAR);
            C3D_TexSetWrap(&light->second.tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            light->second.drawn = frameNumber;
        }
        useTexture(1, lit ? &light->second.tex : nullptr);
        C3D_TexSetFilter(&pictureOf, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetFilterMipmap(&pictureOf, without == Without::WorldLevels ? GPU_NEAREST : GPU_LINEAR);
        if (without == Without::WorldPixels) C3D_SetScissor(GPU_SCISSOR_NORMAL, 0, 0, 8, 8);
        pictureOf.maxLevel = static_cast<u8>(a.maxLevel);
        useTexture(0, &pictureOf);
        setWorldPictures(a, false);
        if (cut > 0.0f) alphaAbove(cut);
        else C3D_AlphaTest(false, GPU_ALWAYS, 0);
        noFog();
        {  // (the corners come in 1/1024ths of a block)
            std::array<float, 16> fromSmall = clipFor;
            for (int i = 0; i < 12; ++i) fromSmall[static_cast<std::size_t>(i)] /= kSmall;
            smallClip = Clip(fromSmall.data());
        }
        sectionSet = false, faded = 1.0f;
        setVertexFog(worldFog, p[kFogRange][0] * kSmall, p[kFogRange][1] * kSmall, p[kEnvFog][0] * kSmall, p[kEnvFog][1] * kSmall);
        const auto rise = [](const float* range) { return range[1] > range[0] ? 1.0f / (range[1] - range[0]) : 0.0f; };
        fogs = {rise(p[kFogRange]), -p[kFogRange][0] * rise(p[kFogRange]), rise(p[kEnvFog]), -p[kEnvFog][0] * rise(p[kEnvFog])};
        a.atlas.drawn = frameNumber;
        C3D_AttrInfo* info = C3D_GetAttrInfo();
        AttrInfo_Init(info);
        AttrInfo_AddLoader(info, 0, GPU_SHORT, 3);
        AttrInfo_AddLoader(info, 1, GPU_SHORT, 2), AttrInfo_AddLoader(info, 2, GPU_UNSIGNED_BYTE, 2), AttrInfo_AddLoader(info, 3, GPU_UNSIGNED_BYTE, 4);
    }
    if (!onScreen || quads == 0) return;
    std::array<float, 3> at = {p[kOffset][0], p[kOffset][1], p[kOffset][2]};
    if (without == Without::WorldAway) at = {0.0f, 1.0e6f, 0.0f};  // (every corner is worked out, no triangle is drawn)
    if (!sectionSet || at != sectionAt) sectionSet = true, sectionAt = at, setSection(smallClip, at, isPerspective(clipFor.data()), fogs);
    if (const float fade = std::clamp(p[kFade][0], 0.0f, 1.0f); fade != faded) {  // Chunk Fade: from the fog's colour to its own
        C3D_TexEnv* const e = stage(3);
        if (fade < 1.0f) {
            C3D_TexEnvSrc(e, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_CONSTANT);
            C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
            C3D_TexEnvFunc(e, C3D_RGB, GPU_INTERPOLATE);
            C3D_TexEnvColor(e, packColour(p[kFogColor][0], p[kFogColor][1], p[kFogColor][2], 1.0f - fade));
        }
        faded = fade;
    }
    const bool inOrder = blend;
    for (std::size_t done = 0; done < quads; done += kQuadsAtOnce) {
        const std::size_t from = start / 4 + done, n = std::min<std::size_t>(quads - done, kQuadsAtOnce);
        C3D_BufInfo* corners = C3D_GetBufInfo();
        BufInfo_Init(corners);
        BufInfo_Add(corners, b.data + from * 64, sizeof(DrawnVertex), 4, 0x3210);
        b.drawn = frameNumber;
        if (b.size > kBig) frame().read.push_back({b.data + from * 64, b.data + (from + n) * 64});
        const QuadRun& run = runOf(b, a, from, n, inOrder);
        u16* list = nullptr;
        if (!run.list.empty()) {
            list = scratch<u16>(run.list.size());
            if (list == nullptr) continue;
            std::memcpy(list, run.list.data(), run.list.size() * sizeof(u16));
        }
        if (const int indices = run.all ? static_cast<int>(n) * 6 : run.atlas; indices > 0) {
            C3D_BoolUnifSet(GPU_VERTEX_SHADER, worldMixed, run.all && !run.own.empty());
            const u16* order = run.all ? quadIndices : list;
            if (without == Without::WorldCorners) {
                static const u16* const ones = static_cast<const u16*>(linearMemAlign(kQuadsAtOnce * 6 * sizeof(u16), 16));
                if (ones != nullptr) std::memset(const_cast<u16*>(ones), 0, static_cast<std::size_t>(indices) * sizeof(u16)), order = ones;
            }
            C3D_DrawElements(GPU_TRIANGLES, indices, C3D_UNSIGNED_SHORT, order);
            count(indices);
            if (commandsFull) return;
        }
        if (run.own.empty()) continue;
        list += run.atlas;
        setWorldPictures(a, true);
        for (const auto& [layer, indices] : run.own) {
            if (C3D_Tex* own = ownPicture(a, layer); own != nullptr) {
                own->maxLevel = static_cast<u8>(std::min(a.maxLevel, kOwnLevels - 1));
                useTexture(0, own);
                C3D_DrawElements(GPU_TRIANGLES, indices, C3D_UNSIGNED_SHORT, list);
                count(indices);
                ++figures.ownPictureDraws;
                if (commandsFull) return;
            }
            list += indices;
        }
        useTexture(0, &pictureOf);
        setWorldPictures(a, false);
    }
}

// The title's panorama. Its passes into frame buffers (the blurred one behind the menus) are drawn on the screen: the blur passes are skipped, and
// it is there for the menu's own draws as it is, sharp.
void drawPanorama(GLsizei n, GLenum type, const void* offset) {
    const Program& p = *current;
    const auto elements = buffers.find(vertexArrays[bound.vertexArray].elements);
    const auto cube = cubeMaps.find(bound.cube[0]);
    if (type != UNSIGNED_SHORT || elements == buffers.end() || elements->second.data == nullptr || cube == cubeMaps.end() || cube->second.tex.data == nullptr) return;
    if (!applyRects({0, 0, screenWidth(), kHeight}) || useAttributes({0}, 0) == nullptr) return;
    float m[16];
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            m[c * 4 + r] = 0;
            for (int k = 0; k < 4; ++k) m[c * 4 + r] += p[kProjection][k * 4 + r] * p[kView][c * 4 + k];
        }
    }
    C3D_BindProgram(&cubeProgram);
    Clip(m).load(cubeClip);
    setDeep(cubeDeep, kFarOff);
    for (int i = 0; i < 3; ++i) C3D_FVUnifSet(GPU_VERTEX_SHADER, cubeLook + i, i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f, 0.0f);
    C3D_TexSetFilter(&cube->second.tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&cube->second.tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    useTexture(0, &cube->second.tex), useTexture(1, nullptr);
    cube->second.drawn = elements->second.drawn = frameNumber;
    pictureTimesColour(false);
    C3D_TexEnvSrc(C3D_GetTexEnv(0), C3D_Both, GPU_TEXTURE0);
    applyBlend(false, ONE, ZERO, ONE, ZERO);
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_DepthMap(true, 1.0f, 1.0f);
    C3D_CullFace(GPU_CULL_NONE);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    noFog();
    C3D_DrawElements(GPU_TRIANGLES, n, C3D_UNSIGNED_SHORT, elements->second.data + reinterpret_cast<std::uintptr_t>(offset));
    count(n);
}

void APIENTRY drawArrays(GLenum mode, GLint first, GLsizei n) {
    if (without != Without::Nothing && current != nullptr && leftOut(current->kind)) return;
    if (current != nullptr && current->kind == Kind::Blur) return;  // (see drawPanorama)
    const bool lines = current != nullptr && current->kind == Kind::Lines && mode == LINES;
    if (framebuffer != 0 || current == nullptr || (mode != TRIANGLES && !lines)) {
        skipDraw("draw", mode);
        return;
    }
    if (n <= 0) return;
    const Locked l;
    openFrame();
    if (commandsFull) return;
    stateChanged = true;
    switch (current->kind) {
        case Kind::Gui: drawGui(first, n); break;
        case Kind::Sky: drawSky(); break;
        case Kind::Entity:
        case Kind::Arm: drawEntity(first, n); break;
        case Kind::Lines: drawLines(mode, first, n); break;
        case Kind::Cracks: drawCracks(first, n); break;
        default: skipDraw("draw", mode); break;
    }
}
void APIENTRY drawElementsBaseVertex(GLenum mode, GLsizei n, GLenum type, const void* offset, GLint base) {
    const Kind kind = current != nullptr ? current->kind : Kind::Unknown;
    if (mode != TRIANGLES || !(kind == Kind::Panorama || (kind == Kind::World && framebuffer == 0))) {
        skipDraw("draw", mode);
        return;
    }
    const Locked l;
    openFrame();
    if (commandsFull) return;
    if (kind == Kind::World) {
        if (leftOut(kind)) return;
        drawWorld(n, type, offset, base);
    } else {
        stateChanged = true;
        drawPanorama(n, type, offset);
    }
}
void APIENTRY drawElements(GLenum mode, GLsizei n, GLenum type, const void* offset) { drawElementsBaseVertex(mode, n, type, offset, 0); }
void APIENTRY multiDrawElementsBaseVertex(GLenum mode, const GLsizei*, GLenum, const void* const*, GLsizei, const GLint*) { skipDraw("multiDraw", mode); }

// glReadPixels of the screen (a capture): the frame so far is drawn, and read where the GPU made it.
void APIENTRY readPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum, GLenum, void* out) {
    const Locked l;
    openFrame();
    const FrameFigures soFar = figures;
    closeFrame();
    waitForGpu();
    openFrame();
    figures = soFar;
    // FALCON_SHOWN=left or right: that eye's picture as the screen gets it, moved as the 3D slider says (a test aid; it is the frame before this one).
    if (static const char* const shown = std::getenv("FALCON_SHOWN"); shown != nullptr && drawnOn == Screen::Top) {
        const u8* const screen = gfxGetFramebuffer(GFX_TOP, shown[0] == 'r' ? GFX_RIGHT : GFX_LEFT, nullptr, nullptr);
        GSPGPU_InvalidateDataCache(screen, 400 * 240 * 3);
        auto* p = static_cast<u8*>(out);
        for (int row = y; row < y + height; ++row)
            for (int column = x; column < x + width; ++column, p += 4) {
                const u8* const c = screen + (column * 240 + row) * 3;
                p[0] = c[2], p[1] = c[1], p[2] = c[0], p[3] = 255;
            }
        return;
    }
    const C3D_FrameBuf& f = targets[static_cast<int>(drawnOn)]->frameBuf;
    void* const picture = drawnOn == Screen::Top && lastWasRight ? reinterpret_cast<void*>(rightAt(0)) : f.colorBuf;  // (3D: the eye drawn last)
    GSPGPU_InvalidateDataCache(picture, static_cast<u32>(f.width) * f.height * 4);
    const auto* texels = static_cast<const u32*>(picture);
    auto* p = static_cast<u8*>(out);
    for (int row = y; row < y + height; ++row) {
        for (int column = x; column < x + width; ++column, p += 4) {
            u32 c = 0;
            if (column >= 0 && column < f.height && row >= 0 && row < f.width) {
                const int across = row, down = column;  // (the first row in memory is the last of the turned screen)
                c = texels[((down >> 3) * (f.width >> 3) + (across >> 3)) * 64 + kMorton[static_cast<std::size_t>((down & 7) * 8 + (across & 7))]];
            }
            p[0] = static_cast<u8>(c >> 24), p[1] = static_cast<u8>(c >> 16), p[2] = static_cast<u8>(c >> 8), p[3] = 255;
        }
    }
}

C3D_RenderTarget* makeTarget(int width) { return C3D_RenderTargetCreate(kHeight, width, GPU_RB_RGBA8, GPU_RB_DEPTH24_STENCIL8); }

}  // namespace

void startVideo(int& width, int& height) {
    const Locked l;
    width = kWidth, height = kHeight;
    if (targets[0] != nullptr) return;
    drawingThread = getThreadLocalStorage();
    constexpr std::size_t kUnused = 4096;  // (citro3d's own list of commands)
    C3D_Init(kUnused);
    // What stays for good is taken now, so that it does not lie in the middle of the heap later: the meshes want 12 MB in one piece.
    for (Frame& f : ring) {
        f.commands = static_cast<u32*>(linear(kCommandBytes));
        if (void* lists = linearMemAlign(kScratchFirst, 16)) f.scratch.push_back({static_cast<u8*>(lists), kScratchFirst});
    }
    useTexture(1, nullptr), useTexture(2, nullptr);
    atlasRoom = static_cast<u8*>(vramMemAlignAt(kAtlasRoom, 128, VRAM_ALLOC_B));
    if (atlasRoom == nullptr) std::printf("[c3d] no video memory for the block pictures\n");
    targets[0] = makeTarget(kWidth);
    loadShader(basicCode, basicProgram, basic_shbin, basic_shbin_size);
    loadShader(worldCode, worldProgram, world_shbin, world_shbin_size);
    loadShader(cubeCode, cubeProgram, cube_shbin, cube_shbin_size);
    const auto at = [](shaderProgram_s& p, const char* name) { return shaderInstanceGetUniformLocation(p.vertexShader, name); };
    basicClip = at(basicProgram, "toClip"), basicPlace = at(basicProgram, "place"), basicUvScale = at(basicProgram, "uvScale"), basicColourScale = at(basicProgram, "colourScale");
    basicShadeScale = at(basicProgram, "shadeScale"), basicColourAdd = at(basicProgram, "colourAdd"), basicFog = at(basicProgram, "fog"), basicFogColour = at(basicProgram, "fogColour"), basicFogged = at(basicProgram, "fogged"), basicFogMixed = at(basicProgram, "fogMixed");
    worldClip = at(worldProgram, "toClip"), worldPlace = at(worldProgram, "place"), worldPictures = at(worldProgram, "pictures"), worldFog = at(worldProgram, "fog"), worldFogPlane = at(worldProgram, "fogPlane"), worldFarFog = at(worldProgram, "farFog"), worldMixed = at(worldProgram, "mixed"), worldOwn = at(worldProgram, "ownPicture");
    cubeClip = at(cubeProgram, "toClip"), cubeLook = at(cubeProgram, "look");
    basicDeep = at(basicProgram, "deep"), worldDeep = at(worldProgram, "deep"), cubeDeep = at(cubeProgram, "deep");
    const int eye = at(basicProgram, "eye");
    if (__C3D_Context.words == kUnused / 4 && (__C3D_Context.flags & 1) != 0 && at(worldProgram, "eye") == eye && at(cubeProgram, "eye") == eye) eyeRegister = eye;
    else std::printf("[c3d] no 3D: not the citro3d this was written for\n");
    auto* commands = static_cast<u8*>(linear(kEyeRoom * 3));
    for (int i = 0; i < 3; ++i) eyeCommands[i] = reinterpret_cast<u32*>(commands + kEyeRoom * static_cast<u32>(i));
    if (eyeRegister >= 0) writeEye(2, 0.0f);
    static std::array<gxCmdEntry_s, 64> entries;
    gxQueue.entries = entries.data(), gxQueue.maxEntries = static_cast<u16>(entries.size());
    gxCmdQueueSetCallback(&gxQueue, [](gxCmdQueue_s*) { listsThrough = true, LightEvent_Signal(&listsDone); }, nullptr);
    LightEvent_Init(&frameSent, RESET_ONESHOT), LightEvent_Init(&frameDone, RESET_ONESHOT), LightEvent_Init(&listsDone, RESET_ONESHOT);
    threadCreate(presenter, nullptr, 8 * 1024, kPresentPriority, 0, true);
    static aptHookCookie cookie;  // (the HOME Menu and sleep: the GPU is the system's then)
    aptHook(&cookie, [](APT_HookType hook, void*) { if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP) waitForGpu(); }, nullptr);
    quadIndices = static_cast<u16*>(linear(kQuadsAtOnce * 6 * sizeof(u16)));
    for (int q = 0, i = 0; q < kQuadsAtOnce; ++q)
        for (const int k : {0, 1, 2, 0, 2, 3}) quadIndices[i++] = static_cast<u16>(q * 4 + k);
}

bool depthWanted() { return eyeRegister >= 0 && frame().depth != 0; }
void shareWithBothEyes(bool begins) {
    const Locked l;
    stateChanged = true;
    static const bool off = std::getenv("FALCON_3D_TWICE") != nullptr;  // (a test aid: everything drawn for each eye, as it was)
    if (begins) {  // (what comes now is the far world)
        farWorld = !off && eyeShift() > 0.0f;
        return;
    }
    // (the copies cost as much as some 15,000 corners)
    farWorld = false;
    if (off || !frameOpen || drawnOn != Screen::Top || framebuffer != 0 || frame().shared != 0 || figures.vertices < 15000 || eyeShift() <= 0.0f) return;
    if (rightEye == nullptr) {
        static bool tried = false;
        if (std::exchange(tried, true)) return;
        rightEye = static_cast<u8*>(vramMemAlign(kRightBytes, 8192));
        if (rightEye == nullptr) { std::printf("[c3d] no video memory for the right eye: 3D draws the far world twice\n"); return; }
    }
    endList();
    frame().shared = frame().lists[0].size();
    figures.shared = figures.vertices;
    startList();  // (the right eye's commands begin here: they set all the state they need)
}

volatile bool bottomDrawn = false;

void drawOnBottom(bool bottom) { drawOn(bottom ? Screen::Bottom : Screen::Top); }
void drawOn(Screen screen) {
    const Locked l;
    if (screen == drawnOn) return;
    openFrame();
    C3D_RenderTarget*& t = targets[static_cast<int>(screen)];
    if (t == nullptr) {
        t = makeTarget(320);
        if (t == nullptr) return;
        bottomDrawn = true;
        gfxSetScreenFormat(GFX_BOTTOM, GSP_BGR8_OES);  // (it was the text's until now: consoleInit's settings)
        gfxSetDoubleBuffering(GFX_BOTTOM, true);
    }
    endList();
    drawnOn = screen;
    startList();
}
void finishVideo() {
    const Locked l;
    waitForGpu();
}

void present() {
    const Locked l;
    openFrame();
    closeFrame();
    shownFigures = figures;
    if (frameNumber % 256 == 0) {  // (lists of what is no longer drawn)
        for (auto& [name, b] : buffers) std::erase_if(b.runs, [](const auto& run) { return frameNumber - run.second.used > 256; });
    }
}

long takeSkippedDraws() {
    const long n = skippedDraws;
    skippedDraws = 0;
    return n;
}
void takeGpuTime(float& each, float& most, float& below) {
    const float n = static_cast<float>(std::max(gpuFrames, 1));
    each = gpuTotal / n, most = gpuMost, below = gpuBelow / n;
    gpuTotal = gpuBelow = gpuMost = 0.0f, gpuFrames = 0;
}
void testDrawing(bool on) {
    constexpr int kFramesEach = 60, kSettle = 6;  // (frames made before the change are still on their way)
    static int at = 0;
    static bool done = false;  // (once a run is enough, and the menu stands on a world that blinks meanwhile)
    if (!on || done || (at == 0 && shownFigures.vertices < 20000)) {  // (a title or a loading world tells nothing)
        at = 0, without = Without::Nothing;
        return;
    }
    float each = 0.0f, most = 0.0f, below = 0.0f;
    const int step = at++ % kFramesEach;
    if (step == kSettle) takeGpuTime(each, most, below);
    if (step != kFramesEach - 1) return;
    takeGpuTime(each, most, below);
    std::printf("[gputest] %s: GPU %.2f ms (top %.2f, bottom %.2f), %d draws, %d corners\n", kWithout[static_cast<std::size_t>(without)], static_cast<double>(each), static_cast<double>(each - below),
                static_cast<double>(below), shownFigures.draws, shownFigures.vertices);
    without = static_cast<Without>((static_cast<int>(without) + 1) % static_cast<int>(Without::Count));
    done = without == Without::Nothing;
}
std::string eyeTimes() {
    const auto by = static_cast<double>(std::max(1, eyeFrames)), marked = static_cast<double>(std::max(1, partFrames));
    char text[200];
    std::snprintf(text, sizeof text, "%d frames: far %.1f, copied %.1f, near %.1f, near again %.1f ms each; commands: %.0f %% of the buffer the most; parts of an eye:", eyeFrames,
                  static_cast<double>(eyeParts[0]) / by, static_cast<double>(eyeParts[1]) / by, static_cast<double>(eyeParts[2]) / by, static_cast<double>(eyeParts[3]) / by,
                  static_cast<double>(commandsMost * 100.0f));
    std::string all = text;
    for (const PartTime& p : partTimes) {
        if (p.name == nullptr) break;
        std::snprintf(text, sizeof text, " %s %.1f", p.name, static_cast<double>(p.ms) / marked);
        all += text;
    }
    std::fill(std::begin(eyeParts), std::end(eyeParts), 0.0f);
    partTimes.fill({});
    eyeFrames = partFrames = 0, commandsMost = 0.0f;
    return all;
}
// The top screen's drawing up to here is one part (`name` stays): timed on its own in one frame of 32, as each is then a list of its own.
void endGpuPart(const char* name) {
    const Locked l;
    if (!frameOpen || drawnOn != Screen::Top || framebuffer != 0 || frameNumber % 32 != 0) return;
    endList();
    frame().marks.emplace_back(frame().lists[0].size(), name);
    startList();
}
std::string drawFigures() {
    char text[128];
    std::snprintf(text, sizeof text, "%d draws (%d of a picture alone), %d K corners (%d K for both eyes at once)", shownFigures.draws, shownFigures.ownPictureDraws, shownFigures.vertices / 1000, shownFigures.shared / 1000);
    return text;
}
FrameFigures lastFrame() { return shownFigures; }

void memoryUse(double& textureMB, double& bufferMB) {
    const Locked l;
    std::size_t t = 0, b = kQuadsAtOnce * 6 * sizeof(u16);
    for (const auto& [name, texture] : textures) t += texture.tex.data != nullptr ? texture.tex.size : 0;
    for (const auto& [name, cube] : cubeMaps) t += cube.tex.data != nullptr ? cube.tex.size * 6 : 0;
    for (const auto& [name, array] : textureArrays) {
        if (array.atlas.tex.data != nullptr) t += C3D_TexCalcTotalSize(array.atlas.tex.size, kLevels - 1);
        for (const auto& [layer, own] : array.own) t += C3D_TexCalcTotalSize(own.size, kOwnLevels - 1);
    }
    for (const auto& [name, buffer] : buffers) b += buffer.size;
    for (const Frame& f : ring) {
        b += kCommandBytes;
        for (const Block& block : f.scratch) b += block.size;
    }
    textureMB = static_cast<double>(t) / 1048576.0;
    bufferMB = static_cast<double>(b) / 1048576.0;
}

void install() {
    RecursiveLock_Init(&lock);
#define FALCON_USE(name, function) gl::name = function
    FALCON_USE(TexImage2D, texImage2D);
    FALCON_USE(TexSubImage2D, texSubImage2D);
    FALCON_USE(TexImage3D, texImage3D);
    FALCON_USE(TexSubImage3D, texSubImage3D);
    FALCON_USE(TexParameteri, texParameteri);
    FALCON_USE(ActiveTexture, activeTexture);
    FALCON_USE(BindTexture, bindTexture);
    FALCON_USE(DeleteTextures, deleteTextures);
    FALCON_USE(BindBuffer, bindBuffer);
    FALCON_USE(BufferData, bufferData);
    FALCON_USE(BufferSubData, bufferSubData);
    FALCON_USE(CopyBufferSubData, copyBufferSubData);
    FALCON_USE(DeleteBuffers, deleteBuffers);
    FALCON_USE(BindVertexArray, bindVertexArray);
    FALCON_USE(DeleteVertexArrays, deleteVertexArrays);
    FALCON_USE(EnableVertexAttribArray, enableVertexAttribArray);
    FALCON_USE(VertexAttribPointer, vertexAttribPointer);
    FALCON_USE(ShaderSource, shaderSource);
    FALCON_USE(DeleteShader, deleteShader);
    FALCON_USE(AttachShader, attachShader);
    FALCON_USE(DeleteProgram, deleteProgram);
    FALCON_USE(UseProgram, useProgram);
    FALCON_USE(GetUniformLocation, getUniformLocation);
    FALCON_USE(Uniform1i, uniform1i);
    FALCON_USE(Uniform1f, uniform1f);
    FALCON_USE(Uniform2f, uniform2f);
    FALCON_USE(Uniform3f, uniform3f);
    FALCON_USE(Uniform4f, uniform4f);
    FALCON_USE(UniformMatrix4fv, uniformMatrix4fv);
    FALCON_USE(Enable, enable);
    FALCON_USE(Disable, disable);
    FALCON_USE(Viewport, setViewport);
    FALCON_USE(Scissor, setScissor);
    FALCON_USE(BlendFuncSeparate, blendFuncSeparate);
    FALCON_USE(BlendColor, blendColor);
    FALCON_USE(DepthFunc, depthFunc);
    FALCON_USE(DepthMask, depthMask);
    FALCON_USE(ColorMask, colorMask);
    FALCON_USE(CullFace, setCullFace);
    FALCON_USE(FrontFace, setFrontFace);
    FALCON_USE(ClearColor, setClearColor);
    FALCON_USE(Clear, clear);
    FALCON_USE(BindFramebuffer, bindFramebuffer);
    FALCON_USE(GetIntegerv, getIntegerv);
    FALCON_USE(DrawArrays, drawArrays);
    FALCON_USE(DrawElements, drawElements);
    FALCON_USE(DrawElementsBaseVertex, drawElementsBaseVertex);
    FALCON_USE(MultiDrawElementsBaseVertex, multiDrawElementsBaseVertex);
    FALCON_USE(ReadPixels, readPixels);
#undef FALCON_USE
}

}  // namespace falcon::n3ds

extern "C" Result __wrap_svcMapMemoryBlock(Handle block, u32 at, MemPerm mine, MemPerm others) {
    const Result r = __real_svcMapMemoryBlock(block, at, mine, others);
    // (gspInit's is the first that may be written to: the buttons' is only read)
    if (R_SUCCEEDED(r) && (mine & MEMPERM_WRITE) != 0 && falcon::n3ds::gspShared == nullptr) falcon::n3ds::gspShared = reinterpret_cast<u8*>(at);
    return r;
}
