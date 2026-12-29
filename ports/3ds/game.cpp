// Firecrest on a New 3DS: the whole PC game (src/), started as the PC's command line would start it. ports/wii/game.cpp is the template.
//
// The SD card holds:  sdmc:/3ds/falcon/data/...         the game's data folder (the PC's --data), as on a Wii's card
//                     sdmc:/3ds/falcon/game/saves/...   the game folder (the PC's --game-dir) and its worlds
//                     sdmc:/3ds/falcon/data.romfs       or all the data in one file, which comes from the PC over Wi-Fi when there is none
//                                                       (send_data.ps1), and again when SELECT is held at the start or 3dslink says take-data after the file
// sdmc:/3ds/falcon/args.txt, if there, is the command line (one argument a line; FALCON_X=value sets what an environment variable is on the PC).
// All the game prints goes to sdmc:/3ds/falcon/game.txt and to the bottom screen, its log to sdmc:/3ds/falcon/logs. With sdmc:/3ds/falcon/auto
// (run_azahar.ps1) nobody is there: it does not wait at the end, and sleeping with the lid shut is off.
#include "platform_3ds.hpp"
#include "receive_data.hpp"

#include "falcon/client.hpp"
#include "falcon/util/log.hpp"

#include <3ds.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <mutex>
#include <poll.h>
#include <string>
#include <string_view>
#include <thread>
#include <typeinfo>
#include <unwind.h>
#include <utility>
#include <vector>

extern "C" {
// What the GPU reads (textures, meshes) has to be in the linear heap, whose size is fixed at the start; malloc gets all the rest.
extern const u32 kFalconLinearHeap = 30 * 1024 * 1024;  // (the least of it: heaps.cpp; with 24 the Nether at distance 6 had no room for 196 sections)
u32 __stacksize__ = 256 * 1024;  // (the main thread's)
extern u32 __ctru_heap, __ctru_heap_size;
}

namespace {

constexpr const char* kFolder = "sdmc:/3ds/falcon";
std::string at(const char* name) { return std::string(kFolder) + "/" + name; }

FILE* g_out = nullptr;

void say(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    std::fputs(line, stdout);
    std::fflush(stdout);
}

double mb(double bytes) { return bytes / 1048576.0; }
// "heap 41.2 MB (free in it 3.0, never asked for 40.1), linear 6.0 of 24.0 MB"
std::string memoryText() {
    const struct mallinfo m = mallinfo();
    char text[160];
    std::snprintf(text, sizeof text, "heap %.1f MB (free in it %.1f, never asked for %.1f), linear %.1f of %.1f MB", mb(m.uordblks), mb(m.fordblks),
                  mb(__ctru_heap + __ctru_heap_size - reinterpret_cast<std::uintptr_t>(sbrk(0))), mb(envGetLinearHeapSize() - linearSpaceFree()), mb(envGetLinearHeapSize()));
    return text;
}

// stdout goes to game.txt too. Once the game runs a thread writes it to the card ten times a second, so that a slow card does not hold a
// frame up; a crash the program sees writes what waits first.
const devoptab_t* g_console = nullptr;
std::mutex g_waitingMutex;
std::string g_waiting, g_last;
std::atomic<bool> g_writeLater{false};
std::atomic<bool> g_reporting{true};  // (what is printed before it is known whether FALCON_REPORT=1 is there is kept for the PC too)
std::mutex g_reportMutex;
std::string g_report;  // what the PC has not been sent (report())
constexpr std::size_t kReportMost = 256 * 1024;
void writeCard(const std::string& text) {
    if (g_out == nullptr || text.empty()) return;
    std::fwrite(text.data(), 1, text.size(), g_out);
    std::fflush(g_out);
    fsync(fileno(g_out));
}
void writeWaitingLines() {
    std::string text;
    {
        const std::lock_guard lock(g_waitingMutex);
        text.swap(g_waiting);
    }
    writeCard(text);
}
// The end, or a crash (whatever thread held the lock then may never let go: not waited for long).
void writeNow() {
    if (!g_writeLater.exchange(false)) return;
    bool locked = false;
    for (int i = 0; i < 100 && !(locked = g_waitingMutex.try_lock()); ++i) usleep(1000);
    writeCard(g_waiting);
    g_waiting.clear();
    if (locked) g_waitingMutex.unlock();
}
ssize_t writeOut(struct _reent* r, void* fd, const char* text, std::size_t length) {
    if (g_reporting) {
        const std::lock_guard lock(g_reportMutex);
        if (g_report.size() + length <= kReportMost) g_report.append(text, length);
    }
    if (g_writeLater) {
        const std::lock_guard lock(g_waitingMutex);
        g_waiting.append(text, length);
    } else {
        writeCard(std::string(text, length));
    }
    if (falcon::n3ds::bottomDrawn) {  // (the game's picture is there: kept for showText)
        const std::lock_guard lock(g_waitingMutex);
        g_last.append(text, length);
        if (g_last.size() > 1000) g_last.erase(0, g_last.size() - 1000);
        return static_cast<ssize_t>(length);
    }
    return g_console->write_r(r, fd, text, length);
}
// The bottom screen is the text's again, with the last that was said: the game has failed.
void showText() {
    if (!falcon::n3ds::bottomDrawn) return;
    falcon::n3ds::finishVideo();
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    consoleInit(GFX_BOTTOM, nullptr);
    gfxFlushBuffers();
    gfxSwapBuffers();
    falcon::n3ds::bottomDrawn = false;
    g_console->write_r(_REENT, nullptr, g_last.data(), g_last.size());
}
void teeStdout() {
    static devoptab_t tee;
    g_console = devoptab_list[STD_OUT];
    tee = *g_console;
    tee.write_r = writeOut;
    devoptab_list[STD_OUT] = devoptab_list[STD_ERR] = &tee;
    std::setvbuf(stdout, nullptr, _IOLBF, 1024);
}

// A crash the program sees (an exception nobody caught, abort()): what it was, then out with the log written.
[[noreturn]] void died(const char* what) {
    writeNow();
    say("crashed: %s; %s\nended with 3\n", what, memoryText().c_str());
    if (g_out != nullptr) std::fclose(g_out);
    svcExitProcess();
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

// What each thread is in the middle of: the places after a call found on its stack, the outermost first (arm-none-eabi-addr2line -f -C -i -e <elf>).
// Guesswork: what an earlier call left there is among them.
void sayWhereAll() {
    extern char __exidx_start[] asm("__exidx_start");
    const u32 from = 0x00100000, to = reinterpret_cast<u32>(__exidx_start);
    const auto afterCall = [&](u32 a) {
        if ((a & 3) != 0 || a < from + 4 || a >= to) return false;
        const u32 w = *reinterpret_cast<const u32*>(a - 4);
        return (w >> 24 & 15) == 11 || w >> 24 == 0xFA || (w & 0x0FFFFFF0) == 0x012FFF30;
    };
    for (int t = 0; t < falcon::n3ds::kThreadsSeen; ++t) {
        const u32* const top = static_cast<const u32*>(falcon::n3ds::threadStacks[t]);
        if (top == nullptr) continue;
        std::string text;
        int found = 0;
        char one[12];
        for (int i = 1; i < 3 * 1024 && found < (t == 0 ? 40 : 16); ++i)  // (12 KB)
            if (const u32 a = *(top - i); afterCall(a)) std::snprintf(one, sizeof one, " %08lx", static_cast<unsigned long>(a)), text += one, ++found;
        say("watchdog: thread %d:%s\n", t, text.c_str());
    }
}

// Every 30 s how the game is, and where it stands when no frame has begun for 5 s, and again at 20.
void watch(void*) {
    unsigned last = falcon::n3ds::frames;
    int still = 0;
    for (int s = 1;; ++s) {
        svcSleepThread(1'000'000'000);
        still = falcon::n3ds::frames == last ? still + 1 : 0;
        last = falcon::n3ds::frames;
        if (s % 30 == 0) say("watchdog: %d s, %u frames, %s\n", s, last, memoryText().c_str());
        if (still == 5 || still == 20) say("watchdog: no frame for %d s (at %d s)\n", still, s), sayWhereAll();
    }
}
void writeLines(void*) {
    for (;;) {
        svcSleepThread(100'000'000);
        if (g_writeLater) writeWaitingLines(), falcon::log::writeWaiting();
    }
}

// The end of the last run's log, when it did not end by itself: a game that stopped for good says where its threads stood (watch), and can only be
// turned off. Ahead of this run's own lines in the report.
void reportBefore() {
    std::string text;
    if (std::FILE* f = std::fopen(at("game_before.txt").c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        std::fseek(f, std::max(0L, std::ftell(f) - 24 * 1024), SEEK_SET);
        text.resize(24 * 1024);
        text.resize(std::fread(text.data(), 1, text.size(), f));
        std::fclose(f);
    }
    if (text.empty() || text.find("\nended with") != std::string::npos) return;
    const std::lock_guard lock(g_reportMutex);
    g_report.insert(0, "---- the run before did not end by itself; its last lines:\n" + text + "\n---- this run:\n");
}

// FALCON_REPORT=1 in args.txt: all the game prints, to the PC that connects to port 17492 (send_3ds.ps1), from the start of the run; what one PC
// was sent the next does not get. Off without it: the log is nobody else's business.
void report(void*) {
    while (!falcon::n3ds::startNetwork()) svcSleepThread(5'000'000'000);
    const int listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(17492);
    struct stat info;  // (as in main.cpp: in Azahar only this PC)
    at.sin_addr.s_addr = stat("sdmc:/3ds/falcon/auto", &info) == 0 ? htonl(INADDR_LOOPBACK) : static_cast<in_addr_t>(gethostid());
    if (listener < 0 || bind(listener, reinterpret_cast<sockaddr*>(&at), sizeof at) != 0 || listen(listener, 1) != 0) return say("no report over the network\n");
    say("reporting at %s\n", inet_ntoa(at.sin_addr));
    int peer = -1;
    for (;; svcSleepThread(200'000'000)) {
        // (accept would wait inside the socket service, which takes one call at a time: every other thread's network with it)
        pollfd coming{listener, POLLIN, 0};
        if (poll(&coming, 1, 0) > 0) {
            if (const int next = accept(listener, nullptr, nullptr); next >= 0) {
                if (peer >= 0) close(peer);
                peer = next;
                fcntl(peer, F_SETFL, fcntl(peer, F_GETFL, 0) | O_NONBLOCK);
            }
        }
        if (peer < 0) continue;
        std::string part;
        {
            const std::lock_guard lock(g_reportMutex);
            part = g_report.substr(0, 4096);
        }
        if (part.empty()) continue;
        const ssize_t n = send(peer, part.data(), part.size(), 0);
        if (n > 0) {
            const std::lock_guard lock(g_reportMutex);
            g_report.erase(0, static_cast<std::size_t>(n));
        } else if (errno != EAGAIN && errno != EWOULDBLOCK) {
            close(peer), peer = -1;
        }
    }
}

int play(std::vector<std::string>& args) {
    std::vector<char*> argv;
    for (std::string& a : args) argv.push_back(a.data());
    falcon::log::Settings settings;
    settings.version = "Firecrest (3DS)";
    settings.later = true;
    g_writeLater = true;
    falcon::log::init(settings);
    int code = 1;
    try {
        falcon::Client client(falcon::parseOptions(static_cast<int>(argv.size()), argv.data()));
        code = client.run();
    } catch (const std::exception& e) {
        say("fatal: %s\n", e.what());
    }
    falcon::log::shutdown(code);
    writeNow();
    return code;
}

}  // namespace

// Every exception thrown is written down (its type, what() for a std::exception, and the callers for arm-none-eabi-addr2line) before it is
// thrown (--wrap=__cxa_throw): one that escapes a thread ends the program before anything catches it, and so without a word.
extern "C" void __real___cxa_throw(void* object, std::type_info* type, void (*destroy)(void*));
extern "C" void __wrap___cxa_throw(void* object, std::type_info* type, void (*destroy)(void*)) {
    void* adjusted = object;
    const char* what = "";
    if (static_cast<const std::type_info&>(typeid(std::exception)).__do_catch(type, &adjusted, 1)) what = static_cast<const std::exception*>(adjusted)->what();
    struct Trace {
        char text[160] = "";
        int length = 0, frames = 0;
    } trace;
    _Unwind_Backtrace([](_Unwind_Context* context, void* data) {
        auto& t = *static_cast<Trace*>(data);
        if (t.length < 140) t.length += std::snprintf(t.text + t.length, sizeof(t.text) - static_cast<std::size_t>(t.length), " %08lx", static_cast<unsigned long>(_Unwind_GetIP(context)));
        return ++t.frames < 10 ? _URC_NO_REASON : _URC_FAILURE;  // (stops the walk)
    }, &trace);
    say("[throw] %s: %s; %s; at%s\n", type->name(), what, memoryText().c_str(), trace.text);
    __real___cxa_throw(object, type, destroy);
}

int main(int argc, char** argv) {
    gfxInitDefault();
    consoleInit(GFX_BOTTOM, nullptr);
    osSetSpeedupEnable(true);  // (804 MHz and the L2 cache: without it a New 3DS is an old one)
    falcon::n3ds::setFloatMode();
    std::set_terminate(onTerminate);
    std::signal(SIGABRT, [](int) { died("abort()"); });
    for (const char* folder : {"sdmc:/3ds", kFolder}) mkdir(folder, 0777);
    std::remove(at("game_before.txt").c_str());
    std::rename(at("game.txt").c_str(), at("game_before.txt").c_str());  // (the last run's: reportBefore)
    g_out = std::fopen(at("game.txt").c_str(), "w");
    teeStdout();
    struct stat info;
    const bool alone = stat(at("auto").c_str(), &info) == 0;
    aptSetSleepAllowed(!alone);

    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    const Result limit = APT_SetAppCpuTimeLimit(80);  // (core 1, the system's: the most it gives, for the second chunk worker)
    u32 share = 0;
    APT_GetAppCpuTimeLimit(&share);
    say("Firecrest on the 3DS: %s, core 1 share %lu%% (%08lx), application memory %.1f MB, %s\n", isNew ? "New" : "old", static_cast<unsigned long>(share), static_cast<unsigned long>(limit),
        mb(osGetMemRegionSize(MEMREGION_APPLICATION)), memoryText().c_str());

    int code = 1;
    if (!isNew) {
        say("\nFirecrest needs a New 3DS (or New 2DS XL): this one has too little memory and speed.\n");
    } else {
        setenv("FALCON_LOW_MEM", "1", 1);
        setenv("FALCON_WORKERS", share > 0 ? "2" : "1", 1);  // (core 2, and what core 1 gives: platform_3ds.cpp)
        setenv("FALCON_LOG_DIR", at("logs").c_str(), 1);
        setenv("FALCON_DIRECT_UPLOAD", "1", 1);  // (meshes straight into the arena: a staging copy would only cost memory where buffers are bytes)
        std::vector<std::string> args = {"falcon"};
        const auto readArgs = [&] {
            std::ifstream file(at("args.txt"));
            for (std::string line; std::getline(file, line);) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (const auto eq = line.find('='); line.rfind("FALCON_", 0) == 0 && eq != std::string::npos) setenv(line.substr(0, eq).c_str(), line.c_str() + eq + 1, 1);
                else if (!line.empty()) args.push_back(line);
            }
        };
        readArgs();
        for (int i = 1; i < argc; ++i)  // (sent along by 3dslink)
            if (const char* eq = std::strchr(argv[i], '='); eq != nullptr && std::strncmp(argv[i], "FALCON_", 7) == 0) setenv(std::string(static_cast<const char*>(argv[i]), eq).c_str(), eq + 1, 1);
        if (std::find(args.begin(), args.end(), "--data") == args.end()) {
            // (a folder of data, put there by put_on_card.ps1, or the one file)
            hidScanInput();
            const bool folder = stat(at("data").c_str(), &info) == 0, again = (hidKeysHeld() & KEY_SELECT) != 0 || (argc > 1 && std::string_view(argv[1]) == "take-data") ||
                                                                                 std::getenv("FALCON_TAKE_DATA") != nullptr;  // (the last: Azahar passes no arguments)
            if ((!folder && stat(at("data.romfs").c_str(), &info) != 0) || again) falcon::n3ds::receiveData();
            aptSetSleepAllowed(!alone);
            const bool oneFile = falcon::n3ds::mountData();
            if (!oneFile && !folder) {
                say("\nended with 1; there is no data to play with\n");
                gfxExit();
                std::_Exit(1);
            }
            if (args.size() == 1) readArgs();  // (the data may just have brought the file)
            const std::string data = oneFile ? "data:" : kFolder;
            if (oneFile) setenv("FALCON_BAKED_ICONS", "data:/icons.bin", 1);
            args.insert(args.end(), {"--assets", data + "/data/assets", "--data", data + "/data", "--game-dir", at("game")});
        }
        // (above the main thread, and nearly always waiting)
        threadCreate(writeLines, nullptr, 16 * 1024, falcon::n3ds::kSoundPriority + 1, 0, true);
        threadCreate(watch, nullptr, 16 * 1024, falcon::n3ds::kSoundPriority + 1, 0, true);
        const char* wanted = std::getenv("FALCON_REPORT");
        g_reporting = wanted != nullptr && wanted[0] == '1';
        if (g_reporting) setenv("FALCON_SLOW_PARTS", "60", 0);  // (and what a frame stood still for; not FALCON_GPU_TEST: it draws the world wrongly behind the pause menu)
        if (!g_reporting) {
            const std::lock_guard lock(g_reportMutex);
            std::string().swap(g_report);
        }
        if (g_reporting) reportBefore();
        if (g_reporting) threadCreate(report, nullptr, 16 * 1024, falcon::n3ds::kGamePriority, 0, true);
        svcSetThreadPriority(CUR_THREAD_HANDLE, falcon::n3ds::kMainPriority);
        code = play(args);
    }
    if (code != 0) showText();
    say("ended with %d; %s\n", code, memoryText().c_str());
    if (g_reporting) svcSleepThread(1'500'000'000);  // (the last lines, sent)
    // (it failed: what it said stays on the screen)
    while (code != 0 && !alone && aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & (KEY_START | KEY_A | KEY_B)) break;
        gspWaitForVBlank();
    }
    if (g_out != nullptr) std::fclose(std::exchange(g_out, nullptr));
    gfxExit();
    // (not a return: the threads that watch and write still run, and the program's statics are none of their business)
    std::_Exit(code);
}
