// What both test programs share: the report (sdmc:/3ds/falcon/<name>.txt, which run.mjs reads, and stderr: the screen), and std::thread as the game has it.
#pragma once

#include "../../thread_exit.hpp"

#include <3ds.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
u32 __stacksize__ = 128 * 1024;
extern const u32 kFalconLinearHeap = 4 * 1024 * 1024;  // (../../heaps.cpp)
}

inline FILE* g_out = nullptr;
inline std::mutex g_sayLock;
inline std::atomic<int> g_checks{0}, g_failed{0};

inline void say(const char* format, ...) {
    const std::lock_guard lock(g_sayLock);
    for (FILE* f : {stderr, g_out}) {
        if (f == nullptr) continue;
        va_list args;
        va_start(args, format);
        std::vfprintf(f, format, args);
        va_end(args);
        std::fflush(f);
    }
    if (g_out != nullptr) fsync(fileno(g_out));
}
inline bool check(bool good, const std::string& what) {
    ++g_checks;
    if (!good) ++g_failed;
    say("%s  %s\n", good ? "ok  " : "FAIL", what.c_str());
    return good;
}
inline double nowMillis() { return static_cast<double>(svcGetSystemTick()) / CPU_TICKS_PER_MSEC; }

inline void begin(const char* name) {
    gfxInitDefault();
    consoleInit(GFX_TOP, nullptr);
    consoleDebugInit(debugDevice_CONSOLE);  // (stderr to the screen)
    osSetSpeedupEnable(true);
    for (const char* folder : {"sdmc:/3ds", "sdmc:/3ds/falcon"}) mkdir(folder, 0777);
    g_out = std::fopen((std::string("sdmc:/3ds/falcon/") + name + ".txt").c_str(), "w");
    std::freopen("sdmc:/3ds/falcon/log.txt", "w", stdout);  // (what the game's code prints: its log; what is said here goes to the report)
    say("%s\n", name);
}
inline int finish() {
    std::fflush(stdout);
    say("done: %d checks, %d failed. START leaves.\n", g_checks.load(), g_failed.load());
    if (g_out != nullptr) std::fclose(g_out);
    g_out = nullptr;
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        gspWaitForVBlank();
    }
    gfxExit();
    return g_failed != 0;
}

// std::thread with 64 KB of stack (libctru gives 32) and its thread_local objects destroyed. The game's own is in its platform file.
struct ThreadStart {
    void* (*run)(void*);
    void* arg;
};
inline void* runThread(void* p) {
    const ThreadStart start = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    void* result = start.run(start.arg);
    runThreadDestructors();
    return result;
}
extern "C" int __real___syscall_thread_create(struct __pthread_t** thread, void* (*run)(void*), void* arg, void* stack, size_t size);
extern "C" int __wrap___syscall_thread_create(struct __pthread_t** thread, void* (*run)(void*), void* arg, void* stack, size_t) {
    auto* start = new ThreadStart{run, arg};
    const int r = __real___syscall_thread_create(thread, runThread, start, stack, 64 * 1024);
    if (r != 0) delete start;
    return r;
}
