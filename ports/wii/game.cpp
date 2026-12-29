// Falcon on a Wii: the whole PC game (src/), started as the PC's command line would start it. Phase 1 of the port: the game runs
// with every OpenGL call doing nothing (platform_wii.cpp), so what it does shows only in its log (sd:/falcon/game.txt).
//
// The SD card holds (ports/wii/make_sd.ps1):  sd:/falcon/data/...         the game's 26.3 data folder (the PC's --data)
//                                             sd:/falcon/game/saves/...   the game folder (the PC's --game-dir) and its worlds
// sd:/falcon/args.txt, if there, is the command line (one argument a line); without it a world "New World" is played until 240 s from the start.
// With sd:/falcon/auto (run_dolphin.ps1) the Wii powers off at the end, so Dolphin quits and writes the card back; and after
// sd:/falcon/watchdog.txt seconds (480 without it) whatever the game is doing, so a hang still leaves its log.
#include "falcon/client.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/platform/window.hpp"
#include "falcon/util/log.hpp"

#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <sys/iosupport.h>
#include <tuxedo/thread.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <exception>
#include <tuxedo/ppc/exception.h>
#include <new>
#include <typeinfo>
#include <unwind.h>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace falcon {
namespace wii {
extern void* consoleFramebuffer;  // (gx_gl.cpp)
extern bool consoleHidden;
void* takeScreenForText();
}
extern volatile unsigned wiiFrames;  // (platform_wii.cpp)
}
#ifdef FALCON_WII_RECORD
void writeEngineProfile();  // (gcov_dump.cpp)
#endif
extern KThread* wiiGameThreads[16];  // (platform_wii.cpp)
extern volatile int wiiGameThreadCount;

#ifdef FALCON_WII_HEAP_TRACE
void heapTraceDump(const char* when);  // heap_trace.cpp
#endif

namespace {

FILE* g_out = nullptr;

// A line on the screen and in sd:/falcon/game.txt.
void say(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    std::fputs(line, stdout);  // (and so to sd:/falcon/game.txt: teeStdout)
    std::fflush(stdout);
}

// The files closed and the card's cache with it (libfat keeps sectors until unmounted), then off: Dolphin then writes its card back.
KThread* g_mainThread = nullptr;

// A main thread that runs out of heap ends the game (a bad_alloc in a frame is not caught), while a worker's is caught and its job
// made again later. The heap runs close to full in play (in holes, mostly), so 1 MB is held back for the main thread: an allocation
// of its that fails lets it go and is tried again; a thread re-takes it once a second when there is room. ponytail: one reserve, the
// main thread only; a worker that finds the heap full meanwhile still fails as before.
std::atomic<void*> g_reserve{nullptr};
constexpr std::size_t kReserveBytes = 1u << 20;
std::atomic<unsigned> g_reserveUsed{0};
void useReserve() {
    if (g_mainThread != nullptr && KThreadGetSelf() == g_mainThread && !falcon::g_allocMayFail) {
        if (void* r = g_reserve.exchange(nullptr)) {
            std::free(r);
            ++g_reserveUsed;
            return;  // (operator new tries again)
        }
    }
    throw std::bad_alloc();
}

// The card is let go of with nobody else running: a game thread still reading after the unmount found no device for its file
// (Dolphin: "Invalid read from 0x14" in _read_r; a crash on a real Wii). Above everyone, a thread in the middle of a read still
// finishes it (the unmount waits for the card's lock), and after it nobody runs again.
void writeNow();
[[noreturn]] void powerOff(int how = SYS_POWEROFF) {
    writeNow();
    KThreadSetPrio(KThreadGetSelf(), KTHR_MAX_PRIO);
    if (g_out != nullptr) std::fclose(g_out);
    fatUnmount("sd");
    for (int i = 0; i < wiiGameThreadCount; ++i) {
        if (wiiGameThreads[i] != KThreadGetSelf()) KThreadSuspend(wiiGameThreads[i]);
    }
    if (g_mainThread != nullptr && g_mainThread != KThreadGetSelf()) KThreadSuspend(g_mainThread);
    SYS_ResetSystem(how, 0, 0);
    for (;;) {}
}

// mallinfo counts the hole between MEM1 (24 MB at 0x80000000) and MEM2 (64 MB at 0x90000000) as used once the heap reaches MEM2.
double heapMB() {
    double used = static_cast<double>(mallinfo().uordblks) / 1048576.0;
    if (used > 200.0) used -= static_cast<double>(0x90000000u - 0x81800000u) / 1048576.0;
    return used;
}

// stdout (everything the game prints, its log lines too) also goes to sd:/falcon/game.txt, each write put on the card at once (fsync):
// a crash that stops the Wii dead still leaves every line before it.
// In play the writing is a thread's (the rearm one, ten times a second): on a real Wii the statistics' lines, every ten seconds, held the main thread for
// 30 to 55 ms, the slowest frame of most ten seconds. A crash writes what waits first; only the whole Wii stopping dead can lose the last tenth of a second.
const devoptab_t* g_console = nullptr;
std::mutex g_waitingMutex;
char g_waiting[16 * 1024];
std::size_t g_waitingLength = 0;
std::atomic<bool> g_writeLater{false};
void writeCard(const char* text, std::size_t length) {
    std::fwrite(text, 1, length, g_out);
    std::fflush(g_out);
    fsync(fileno(g_out));
}
void writeWaitingLines() {
    static char text[sizeof(g_waiting)];  // (one caller at a time: the thread, or the program's end once g_writeLater is off)
    std::size_t length = 0;
    {
        const std::lock_guard<std::mutex> lock(g_waitingMutex);
        std::swap(length, g_waitingLength);
        std::memcpy(text, g_waiting, length);
    }
    if (length > 0 && g_out != nullptr) writeCard(text, length);
}
// The end, or a crash (whatever thread held the lock then may never let go: not waited for long).
void writeNow() {
    if (!g_writeLater.exchange(false)) return;
    for (int i = 0; i < 100 && !g_waitingMutex.try_lock(); ++i) usleep(1000);
    if (g_waitingLength > 0 && g_out != nullptr) writeCard(g_waiting, g_waitingLength);
    g_waitingLength = 0;
    g_waitingMutex.unlock();
}
ssize_t writeOut(struct _reent* r, void* fd, const char* text, std::size_t length) {
    if (g_out != nullptr) {
        bool kept = false;
        if (g_writeLater) {
            const std::lock_guard<std::mutex> lock(g_waitingMutex);
            kept = g_waitingLength + length <= sizeof(g_waiting);  // (full: written here, out of order, rather than lost)
            if (kept) std::memcpy(g_waiting + g_waitingLength, text, length), g_waitingLength += length;
        }
        if (!kept) writeCard(text, length);
    }
    if (falcon::wii::consoleHidden) return static_cast<ssize_t>(length);
    return g_console->write_r(r, fd, text, length);
}
void teeStdout() {
    static devoptab_t tee;
    g_console = devoptab_list[STD_OUT];
    tee = *g_console;
    tee.write_r = writeOut;
    devoptab_list[STD_OUT] = &tee;
    devoptab_list[STD_ERR] = &tee;  // (stderr has no device of its own: a write to it read a null devoptab)
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
}

// A crash the program sees (an exception nobody caught, abort()): what it was, then off with the logs written out.
[[noreturn]] void died(const char* what) {
    writeNow();
    say("crashed: %s\n", what);
    powerOff();
}
// A fault the processor sees (a read from a bad address: Dolphin raises it only with its MMU emulation on, FALCON_DOLPHIN_MMU=1 for
// run_dolphin.ps1): where, and the callers from the stack's back chain (resolve with powerpc-eabi-addr2line), then off.
char g_faultText[200];
[[noreturn]] void reportFault() { died(g_faultText); }
void onFault(unsigned exid, PPCContext* ctx) {
    char* text = g_faultText;  // (written down here, said once the thread is back out of the exception: the card cannot be written from in it)
    int n = std::snprintf(text, sizeof(g_faultText), "fault %u at %08x, lr %08x, stack", exid, static_cast<unsigned>(ctx->pc), static_cast<unsigned>(ctx->lr));
    u32 sp = ctx->gpr[1];
    for (int i = 0; i < 12 && sp >= 0x80000000u && sp < 0x94000000u && (sp & 7) == 0 && n < 180; ++i) {
        n += std::snprintf(text + n, sizeof(g_faultText) - static_cast<std::size_t>(n), " %08x", static_cast<unsigned>(reinterpret_cast<const u32*>(sp)[1]));
        sp = *reinterpret_cast<const u32*>(sp);
    }
    ctx->pc = static_cast<u32>(reinterpret_cast<std::uintptr_t>(&reportFault));
}
void onTerminate() {
    try {
        if (const std::exception_ptr e = std::current_exception()) std::rethrow_exception(e);
        died("std::terminate with no exception");
    } catch (const std::exception& e) {
        died(e.what());
    } catch (...) {
        died("an exception that is not a std::exception");
    }
}

}  // namespace

// Every exception thrown is written down (its type, and what() for a std::exception) before it is thrown (link option
// --wrap=__cxa_throw): one that escapes a thread ends the program with std::terminate before anything catches it, and so without a word.
#ifdef FALCON_WII_POOL
extern std::size_t wiiFailedBytes;  // (pool.cpp)
void wiiPoolStats(double& usedMB, double& emptyMB);
#endif
extern "C" void __real___cxa_throw(void* object, std::type_info* type, void (*destroy)(void*));
extern "C" void __wrap___cxa_throw(void* object, std::type_info* type, void (*destroy)(void*)) {
    void* adjusted = object;
    const char* what = "";
    if (static_cast<const std::type_info&>(typeid(std::exception)).__do_catch(type, &adjusted, 1)) what = static_cast<const std::exception*>(adjusted)->what();
    // Where from: the return addresses (powerpc-eabi-addr2line -f -C -e falcon_wii_game.elf ADDRESS ...).
    struct Trace {
        char text[160];
        int length = 0;
        int frames = 0;
    } trace;
    trace.text[0] = 0;
    _Unwind_Backtrace([](_Unwind_Context* context, void* data) {
        auto& t = *static_cast<Trace*>(data);
        if (t.length < 140) t.length += std::snprintf(t.text + t.length, sizeof(t.text) - t.length, " %08lx", static_cast<unsigned long>(_Unwind_GetIP(context)));
        // (Stop after ten: walked to its end, a libogc thread's stack never ends and the walk goes round for ever.)
        return ++t.frames < 10 ? _URC_NO_REASON : _URC_NORMAL_STOP;
    }, &trace);
#ifdef FALCON_WII_POOL
    if (*type == typeid(std::bad_alloc)) {
        double slabs = 0.0, empty = 0.0;
        wiiPoolStats(slabs, empty);
        say("[throw] %u bytes wanted; heap %.1f MB, free in it %.1f, slabs %.1f, empty ones %.1f\n", static_cast<unsigned>(wiiFailedBytes), heapMB(), static_cast<double>(mallinfo().fordblks) / 1048576.0, slabs, empty);
    }
#endif
    say("[throw] %s: %s; at%s\n", type->name(), what, trace.text);
    __real___cxa_throw(object, type, destroy);
}

// A file used after it was closed (Dolphin: "Invalid read from 0x14" in _read_r, 0xc in _close_r: the handle's device is no device):
// the C library's read, write and close check the handle first and say who called with a bad one (link options --wrap=_read_r ...).
namespace {
void reportHandle(int fd, const char* call, const char* what, unsigned device, unsigned refcount) {
    struct Trace {
        char text[160];
        int length = 0;
        int frames = 0;
    } trace;
    trace.text[0] = 0;
    _Unwind_Backtrace([](_Unwind_Context* context, void* data) {
        auto& t = *static_cast<Trace*>(data);
        if (t.length < 140) t.length += std::snprintf(t.text + t.length, sizeof(t.text) - t.length, " %08lx", static_cast<unsigned long>(_Unwind_GetIP(context)));
        return ++t.frames < 10 ? _URC_NO_REASON : _URC_NORMAL_STOP;
    }, &trace);
    say("[file] %s of fd %d %s (device %u, refcount %u); thread %p; at%s\n", call, fd, what, device, refcount, static_cast<void*>(KThreadGetSelf()), trace.text);
}
void checkHandle(int fd, const char* call) {
    const __handle* h = __get_handle(fd);
    if (h == nullptr || (h->device < STD_MAX && devoptab_list[h->device] != nullptr)) return;
    reportHandle(fd, call, "with a bad handle", h->device, h->refcount);
}
}  // namespace
extern "C" _ssize_t __real__read_r(struct _reent*, int, void*, size_t);
extern "C" _ssize_t __wrap__read_r(struct _reent* r, int fd, void* buf, size_t n) {
    checkHandle(fd, "read");
    const __handle* h = __get_handle(fd);
    const unsigned device = h != nullptr ? h->device : 999u, refcount = h != nullptr ? h->refcount : 0u;
    const _ssize_t result = __real__read_r(r, fd, buf, n);
    // (the handle was good a moment ago: another thread closed it meanwhile, and the C library found no device: ENOSYS)
    if (result < 0 && r->_errno == ENOSYS) reportHandle(fd, "read", "that went bad during the read", device, refcount);
    return result;
}
extern "C" _ssize_t __real__write_r(struct _reent*, int, const void*, size_t);
extern "C" _ssize_t __wrap__write_r(struct _reent* r, int fd, const void* buf, size_t n) {
    checkHandle(fd, "write");
    return __real__write_r(r, fd, buf, n);
}
extern "C" int __real__close_r(struct _reent*, int);
extern "C" int __wrap__close_r(struct _reent* r, int fd) {
    checkHandle(fd, "close");
    return __real__close_r(r, fd);
}

#ifdef FALCON_WII_POOL
void wiiPoolReserve(std::size_t bytes);
void wiiPoolTrim(std::size_t keep);
#endif

// The SD card's sector cache (libogc's dvm: pages of 64 sectors, 32 KB; its default is 4). Each file open walks its folder from the start, and
// the game's data folders hold thousands of files: with 4 pages every open read the folder off the card again (2.5 s of the world's start).
extern "C" unsigned g_dvmDefaultCachePages;
unsigned g_dvmDefaultCachePages = 16;  // ponytail: 512 KB (64 pages took 2.4 MB of heap for 0.2 s more)

extern bool g_cacheReady;  // (memset.cpp)

int main(int appArgc, char** appArgv) {
    g_cacheReady = true;
    int code = 1;
    VIDEO_Init();
    GXRModeObj* mode = VIDEO_GetPreferredMode(nullptr);
    void* frame = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    console_init(frame, 20, 20, mode->fbWidth, mode->xfbHeight, mode->fbWidth * VI_DISPLAY_PIX_SZ);
    falcon::wii::consoleFramebuffer = frame;
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(frame);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
    WPAD_Init();
    std::set_terminate(onTerminate);
    PPCExcptCurPanicFn = onFault;
    std::signal(SIGABRT, [](int) { died("abort()"); });

    if (!fatInitDefault()) {
        say("The SD card could not be read (fatInitDefault failed).\n");
    } else {
        // This program's own lines go to sd:/falcon/game.txt, the game's log to sd:/falcon/logs/client.log.
        g_out = std::fopen("sd:/falcon/game.txt", "w");
        falcon::wii::consoleHidden = true;  // (the screen stays black till the game draws)
        teeStdout();
        setenv("FALCON_LOW_MEM", "1", 1);
        setenv("FALCON_LOG_DIR", "sd:/falcon/logs", 1);
        setenv("FALCON_DIRECT_UPLOAD", "1", 1);  // (meshes straight into the arena: a staging copy would only cost memory where buffers are bytes)

        std::vector<std::string> args = {"falcon"};
        const auto take = [&](const std::string& line) {
            if (const auto eq = line.find('='); line.rfind("FALCON_", 0) == 0 && eq != std::string::npos) {
                setenv(line.substr(0, eq).c_str(), line.c_str() + eq + 1, 1);  // (FALCON_X=value: what an environment variable is on the PC)
            } else if (!line.empty()) {
                args.push_back(line);
            }
        };
        if (std::ifstream file("sd:/falcon/args.txt"); file) {
            for (std::string line; std::getline(file, line);) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                take(line);
            }
        } else {
            // (the render and simulation distances are the game folder's options: make_sd.ps1 sets 3 and 5)
            args.insert(args.end(), {"--mute", "--assets", "sd:/falcon/data/assets", "--data", "sd:/falcon/data", "--game-dir", "sd:/falcon/game", "--play", "New World",
                                     "--capture", "sd:/falcon/game.png", "--capture-after", "240"});
        }
        // The <arguments> of the app's own meta.xml, from the Homebrew Channel: after args.txt, so a second Falcon on the card can differ from the first.
        for (int i = 1; appArgv != nullptr && i < appArgc; ++i) {
            if (appArgv[i] != nullptr) take(appArgv[i]);
        }
        std::string gameDir = "sd:/falcon/game";
        for (std::size_t i = 1; i + 1 < args.size(); ++i) {
            if (args[i] == "--game-dir") gameDir = args[i + 1];
        }
        say("game folder %s\n", gameDir.c_str());
#ifdef FALCON_WII_POOL
        {  // The region for sections' blocks and light, before the game has anything in the heap (after args.txt, which may set FALCON_POOL_MB). ponytail: MB per loaded chunk measured
            // at RD3 (FALCON_POOL_MB overrides). For the most the game allows, whatever the option says now: started at render distance 2 and raised in play
            // (real Wii, 2026-12-23), the pool grew by 1 MB here and there, and with 22 MB free there were no 2 MB in one piece for the next world.
            // All of MEM1 goes to malloc first: sbrk moves on to MEM2 at the first block that does not fit what is left of MEM1, and what it had not handed
            // out by then was lost for good (2026-12-22, real Wii, render distance 4: the pool below no longer fitted by a few KB, 11 MB gone). As malloc's
            // own free memory the rest stays in use. Never given back to sbrk, or the next big block would lose it again.
            mallopt(M_TRIM_THRESHOLD, 0x7fffffff);
            const auto brk = reinterpret_cast<std::uintptr_t>(sbrk(0)), end1 = reinterpret_cast<std::uintptr_t>(SYS_GetArena1Hi());
            if (brk < end1 && end1 - brk > 256 * 1024) {
                void* volatile all = std::malloc(end1 - brk - 64 * 1024);  // (volatile: the compiler drops a malloc that is only freed)
                std::free(all);
            }
            // (splitscreen has the same: enough round two players up to render distance 3; twice as much would leave no room for the rest)
            const int side = 2 * falcon::GameOptions::maxRenderDistance() + 3;
            double mb = 7.5 * side * side / 81.0;
            if (const char* e = std::getenv("FALCON_POOL_MB")) mb = std::atof(e);
            wiiPoolReserve(static_cast<std::size_t>(mb * 1048576.0));
        }
#endif
        std::vector<char*> argv;
        for (std::string& a : args) argv.push_back(a.data());

        if (std::FILE* f = std::fopen("sd:/falcon/auto", "rb")) {
            std::fclose(f);
            int seconds = 480;
            if (std::FILE* w = std::fopen("sd:/falcon/watchdog.txt", "rb")) {
                if (std::fscanf(w, "%d", &seconds) != 1) seconds = 480;
                std::fclose(w);
            }
            // (a libogc thread above every other: threads of one priority take turns only when one waits, so a busy game would starve it)
            static int watchdogSeconds = seconds;
            static KThread* mainThread = KThreadGetSelf();
            static lwp_t watchdog;
            LWP_CreateThread(&watchdog, [](void*) -> void* {
                // Once a second: is the game still starting frames? When none has begun for 20 s, where the main thread is (its saved
                // registers and its stack's chain of return addresses, read without touching the card: a thread that holds the card may
                // be the one starved) goes to the log.
                unsigned lastFrames = falcon::wiiFrames;
                int still = 0;
                bool told = false;
                for (int s = 0; s < watchdogSeconds; ++s) {
                    std::this_thread::sleep_for(std::chrono::seconds(1));
                    still = falcon::wiiFrames == lastFrames ? still + 1 : 0;
                    if (still == 0) told = false;  // (frames again: a later stop is told too)
                    lastFrames = falcon::wiiFrames;
                    if (s % 30 == 29) {
                        const struct mallinfo m = mallinfo();  // (free: in the heap but not handed out; a bad_alloc with much free is holes)
                        double poolUsed = 0, poolLeft = 0;
#ifdef FALCON_WII_POOL
                        wiiPoolStats(poolUsed, poolLeft);
#endif
                        say("watchdog: %d s, %u frames, heap %.1f MB (free in it %.1f MB, MEM2 room left %.1f MB; slabs %.1f MB, empty ones %.1f MB)\n", s + 1, lastFrames, heapMB(),
                            static_cast<double>(m.fordblks) / 1048576.0, static_cast<double>(reinterpret_cast<u32>(SYS_GetArena2Hi()) - reinterpret_cast<u32>(SYS_GetArena2Lo())) / 1048576.0, poolUsed, poolLeft);
                    }  // (a run that stops logging: hung, or the whole Wii stopped)
#ifdef FALCON_WII_HEAP_TRACE
                    if (s % 30 == 29) heapTraceDump(("at " + std::to_string(s + 1) + " s").c_str());
#endif
                    if (still < 20 || told) continue;
                    told = true;
                    const auto where = [](const char* what, int which, const KThread* th) {
                        char text[400];
                        int n = std::snprintf(text, sizeof(text), "watchdog: %s %d (state %d) pc %08lx lr %08lx; stack", what, which, static_cast<int>(th->state),
                                              static_cast<unsigned long>(th->ctx.pc), static_cast<unsigned long>(th->ctx.lr));
                        u32 sp = th->ctx.gpr[1];
                        for (int i = 0; i < 24 && sp >= 0x80000000u && sp < 0x94000000u && (sp & 7) == 0; ++i) {
                            const u32 next = *reinterpret_cast<const u32*>(sp);
                            if (next < 0x80000000u || next >= 0x94000000u) break;
                            n += std::snprintf(text + n, sizeof(text) - n, " %08lx", static_cast<unsigned long>(*reinterpret_cast<const u32*>(next + 4)));
                            sp = next;
                        }
                        say("%s\n", text);
                    };
                    where("no frame for 20 s, main thread: second", s, mainThread);
                    for (int i = 0; i < wiiGameThreadCount; ++i) where("game thread", i, wiiGameThreads[i]);  // (what the main one may be waiting for)
                }
                say("watchdog: %d s are up; heap %.1f MB; powering off\n", watchdogSeconds, heapMB());
                powerOff();
                return nullptr;
            }, nullptr, nullptr, 64 * 1024, LWP_PRIO_HIGHEST);
        }
        // With sd:/falcon/sample: where the game's threads are, every 2 ms from 40 s on (or the number of seconds in the file), 40000 samples ("<thread> <pc>" a line) to
        // sd:/falcon/samples.txt, for powerpc-eabi-addr2line. A preempted thread's saved registers hold where it was.
        if (std::FILE* f = std::fopen("sd:/falcon/sample", "rb")) {
            static int startSeconds = 40;  // (the file may hold another start, in seconds)
            static bool workers = false;   // ("<seconds> w": the chains of the game's busy threads instead of the main thread's, at once)
            static bool mainNow = false;   // ("<seconds> m": the main thread's chains at once, without the samples of every thread first)
            if (std::fscanf(f, "%d", &startSeconds) != 1) startSeconds = 40;
            char mode = 0;
            workers = std::fscanf(f, " %c", &mode) == 1 && mode == 'w';
            mainNow = mode == 'm';
            std::fclose(f);
            static lwp_t sampler;
            LWP_CreateThread(&sampler, [](void*) -> void* {
                constexpr int kSamples = 40000;
                static u32 pcs[kSamples];
                static u8 who[kSamples];
                std::this_thread::sleep_for(std::chrono::seconds(startSeconds));
                int n = 0;
                while (!workers && !mainNow && n < kSamples) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    for (int t = 0; t < wiiGameThreadCount && n < kSamples; ++t) {
                        pcs[n] = wiiGameThreads[t]->ctx.pc;
                        who[n++] = static_cast<u8>(t);
                    }
                }
                if (std::FILE* out = workers || mainNow ? nullptr : std::fopen("sd:/falcon/samples.txt", "wb")) {
                    for (int i = 0; i < n; ++i) std::fprintf(out, "%u %08lx\n", who[i], static_cast<unsigned long>(pcs[i]));
                    std::fclose(out);
                }
                say("sampler: %d samples written\n", n);
                // Then the main thread for 20 s: where it is and the chain of return addresses on its stack ("m <pc> <lr> <ret>..." a
                // line, to sd:/falcon/main_samples.txt), so a frame's time can be put on the functions that called what ran.
                constexpr int kMain = 10000, kDepth = 16;
                u32* chains = static_cast<u32*>(std::malloc(sizeof(u32) * kMain * kDepth));
                if (chains == nullptr || g_mainThread == nullptr) return nullptr;
                for (int i = 0; i < kMain; ++i) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    u32* c = chains + i * kDepth;
                    std::fill(c, c + kDepth, 0u);
                    const KThread* th = g_mainThread;
                    if (workers) {  // (the busy one the sample lands on: they take turns)
                        th = nullptr;
                        for (int t = 0; t < wiiGameThreadCount; ++t) {
                            const KThread* k = wiiGameThreads[(t + i) % wiiGameThreadCount];
                            if (k->state == KTHR_STATE_RUNNING) {
                                th = k;
                                break;
                            }
                        }
                        if (th == nullptr) continue;  // (an all-zero chain: none was busy; not written)
                    }
                    c[0] = th->ctx.pc;
                    c[1] = th->ctx.lr;
                    u32 sp = th->ctx.gpr[1];
                    for (int d = 2; d < kDepth && sp >= 0x80000000u && sp < 0x94000000u && (sp & 7) == 0; ++d) {
                        const u32 next = *reinterpret_cast<const u32*>(sp);
                        if (next < 0x80000000u || next >= 0x94000000u) break;
                        c[d] = *reinterpret_cast<const u32*>(next + 4);
                        sp = next;
                    }
                }
                if (std::FILE* out = std::fopen("sd:/falcon/main_samples.txt", "wb")) {
                    for (int i = 0; i < kMain; ++i) {
                        if (chains[i * kDepth] == 0) continue;
                        std::fputs("m", out);
                        for (int d = 0; d < kDepth && chains[i * kDepth + d] != 0; ++d) std::fprintf(out, " %08lx", static_cast<unsigned long>(chains[i * kDepth + d]));
                        std::fputc(10, out);
                    }
                    // Then every game thread's chain once ("t<n> <state> <pc> <lr> <ret>..."): what each is waiting in, for a hang.
                    for (int t = 0; t < wiiGameThreadCount; ++t) {
                        const KThread* k = wiiGameThreads[t];
                        std::fprintf(out, "t%d %d %08lx %08lx", t, static_cast<int>(k->state), static_cast<unsigned long>(k->ctx.pc), static_cast<unsigned long>(k->ctx.lr));
                        u32 sp = k->ctx.gpr[1];
                        for (int d = 2; d < kDepth && sp >= 0x80000000u && sp < 0x94000000u && (sp & 7) == 0; ++d) {
                            const u32 next = *reinterpret_cast<const u32*>(sp);
                            if (next < 0x80000000u || next >= 0x94000000u) break;
                            std::fprintf(out, " %08lx", static_cast<unsigned long>(*reinterpret_cast<const u32*>(next + 4)));
                            sp = next;
                        }
                        std::fputc(10, out);
                    }
                    std::fclose(out);
                }
                std::free(chains);
                say("sampler: %d main thread samples written\n", kMain);
                return nullptr;
            }, nullptr, nullptr, 16 * 1024, LWP_PRIO_HIGHEST);
        }
        KThreadSetPrio(KThreadGetSelf(), 30);  // (above the game's threads, 40: a KThread priority is higher the lower it is; platform_wii.cpp)
        g_mainThread = KThreadGetSelf();
        g_reserve = std::malloc(kReserveBytes);
        std::set_new_handler(useReserve);
        static lwp_t rearm;
        LWP_CreateThread(&rearm, [](void*) -> void* {
            for (unsigned told = 0, tenths = 0;;) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                if (g_writeLater) writeWaitingLines(), falcon::log::writeWaiting();
                if (++tenths % 10 != 0) continue;
#ifdef FALCON_WII_POOL
                wiiPoolTrim(2u << 20);
#endif
                if (g_reserve.load() == nullptr) {
                    void* r = std::malloc(kReserveBytes);
                    void* none = nullptr;
                    if (r != nullptr && !g_reserve.compare_exchange_strong(none, r)) std::free(r);
                }
                if (const unsigned used = g_reserveUsed.load(); used != told) {
                    std::printf("[heap] the main thread's reserve was used (%u times so far)\n", used);
                    told = used;
                }
            }
            return nullptr;
        }, nullptr, nullptr, 16 * 1024, 100);  // (LWP 100 is KThread 27: above the busy game threads, or it would wait for them)
        say("Firecrest on the Wii: heap %.1f MB at start; main thread priority %d (game threads 40)\n", heapMB(), KThreadGetSelf()->baseprio);
        falcon::log::Settings settings;
        settings.version = "Firecrest (Wii)";
        settings.later = true;
        g_writeLater = true;
        falcon::log::init(settings);
        try {
            falcon::ClientOptions options = falcon::parseOptions(static_cast<int>(argv.size()), argv.data());
            // The account for servers in online mode, from sd:/falcon/token.txt when there is one (nothing writes it now): the
            // access token (what PC Falcon gets as FALCON_MC_TOKEN, good for about a day), the name and the id. args.txt's own --username and --uuid win.
            if (std::ifstream file("sd:/falcon/token.txt"); file) {
                std::string token, name, uuid;
                const auto line = [&](std::string& to) {
                    if (std::getline(file, to) && !to.empty() && to.back() == '\r') to.pop_back();
                };
                line(token), line(name), line(uuid);
                options.accessToken = token;
                if (!options.username && !name.empty()) options.username = name;
                if (!options.uuid && !uuid.empty()) options.uuid = uuid;
            }
            falcon::Client client(std::move(options));
            code = client.run();
        } catch (const std::exception& e) {
            if (falcon::wii::consoleFramebuffer != nullptr) falcon::wii::consoleHidden = false;  // (it failed before the game had the screen: say why on it)
            say("fatal: %s\n", e.what());
            // (the last picture used to stay, and looked like a lock-up)
            if (void* screen = falcon::wii::consoleFramebuffer == nullptr ? falcon::wii::takeScreenForText() : nullptr) {
                console_init(screen, 40, 60, mode->fbWidth - 80, mode->xfbHeight - 100, mode->fbWidth * VI_DISPLAY_PIX_SZ);
                falcon::wii::consoleHidden = false;
                const bool full = dynamic_cast<const std::bad_alloc*>(&e) != nullptr;
                say("\n Firecrest had to stop: %s.\n\n Your world is as it was last saved.\n %s\n\n Press HOME to leave.\n\n", full ? "the Wii ran out of memory" : e.what(),
                    full ? "A lower render distance leaves more room." : "sd:/falcon/game.txt says more.");
            }
        }
#ifdef FALCON_WII_RECORD
        writeEngineProfile();
#endif
        falcon::log::shutdown(code);
        writeNow();
        say("ended with %d; heap %.1f MB\n", code, heapMB());
    }

    if (falcon::exitToSystemMenu) {  // (the HOME Menu's "Wii Menu")
        say("to the Wii Menu\n");
        powerOff(SYS_RETURNTOMENU);
    }
    if (std::FILE* f = std::fopen("sd:/falcon/auto", "rb")) {
        std::fclose(f);
        powerOff();
    }
    if (code == 0) return 0;  // (Quit Game: back to what started it)
    while (!SYS_ResetButtonDown()) {  // (it failed: what it said stays on the screen)
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) break;
        VIDEO_WaitVSync();
    }
    return 0;
}
