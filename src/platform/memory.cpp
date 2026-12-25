#include "falcon/platform/memory.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#else
#include <malloc.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#endif

#ifdef _WIN32
#include <atomic>
#include <cstdlib>
#include <new>

// ponytail: counts operator new via _msize (Windows CRT only); aligned new is left to the CRT and not counted.
namespace {
std::atomic<std::size_t> heapNow{0}, heapPeak{0};
void* countedNew(std::size_t n) {
    void* p = std::malloc(n != 0 ? n : 1);
    if (p == nullptr) throw std::bad_alloc();
    const std::size_t now = heapNow.fetch_add(_msize(p), std::memory_order_relaxed) + _msize(p);
    std::size_t peak = heapPeak.load(std::memory_order_relaxed);
    while (now > peak && !heapPeak.compare_exchange_weak(peak, now, std::memory_order_relaxed)) {}
    return p;
}
void countedDelete(void* p) noexcept {
    if (p == nullptr) return;
    heapNow.fetch_sub(_msize(p), std::memory_order_relaxed);
    std::free(p);
}
}  // namespace

void* operator new(std::size_t n) { return countedNew(n); }
void* operator new[](std::size_t n) { return countedNew(n); }
void operator delete(void* p) noexcept { countedDelete(p); }
void operator delete[](void* p) noexcept { countedDelete(p); }
void operator delete(void* p, std::size_t) noexcept { countedDelete(p); }
void operator delete[](void* p, std::size_t) noexcept { countedDelete(p); }
#endif

namespace falcon {

#ifdef FALCON_CONSOLE
namespace {
std::size_t consoleHeapPeak = 0;  // (the most heapBytes() has seen: mallinfo keeps no peak)
}  // namespace
#endif

std::size_t heapBytes() {
#ifdef _WIN32
    return heapNow.load(std::memory_order_relaxed);
#elif defined(FALCON_CONSOLE)
    // All of malloc's; on the Wii less the address gap between MEM1 (24 MB at 0x80000000) and MEM2 (at 0x90000000), which mallinfo
    // counts as used once the heap has grown into MEM2.
    std::size_t used = static_cast<std::size_t>(mallinfo().uordblks);
#ifdef GEKKO
    if (used > 200u * 1048576u) used -= 0x90000000u - 0x81800000u;
#endif
    consoleHeapPeak = std::max(consoleHeapPeak, used);
    return used;
#else
    return 0;
#endif
}

std::size_t heapPeakBytes() {
#ifdef _WIN32
    return heapPeak.load(std::memory_order_relaxed);
#elif defined(FALCON_CONSOLE)
    return std::max(consoleHeapPeak, heapBytes());
#else
    return 0;
#endif
}

std::size_t largestFreeBytes() {
#ifdef FALCON_CONSOLE
    for (std::size_t n = 32u << 20; n != 0; n -= 256u << 10) {
        if (void* volatile p = std::malloc(n)) {  // (volatile: the compiler drops a malloc that is only freed)
            std::free(p);
            return n;
        }
    }
#endif
    return 0;
}

std::size_t processWorkingSetBytes() {
#ifdef _WIN32
    PROCESS_MEMORY_COUNTERS counters{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &counters, sizeof(counters)) != 0) {
        return counters.WorkingSetSize;
    }
#else
    // /proc/self/statm: total pages, then the resident ones (what Task Manager calls the working set).
    std::ifstream statm("/proc/self/statm");
    unsigned long long total = 0, resident = 0;
    if (statm >> total >> resident) return static_cast<std::size_t>(resident) * static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
#endif
    return 0;
}

void trimWorkingSet() {
#ifdef _WIN32
    SetProcessWorkingSetSize(GetCurrentProcess(), static_cast<SIZE_T>(-1), static_cast<SIZE_T>(-1));
#else
    malloc_trim(0);  // gives the free pages at the top of the heap, and whole free blocks inside it, back to the system
#endif
}

double millisSinceProcessStart() {
#ifdef _WIN32
    FILETIME created{}, exited{}, kernel{}, user{}, now{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user) == 0) return 0.0;
    GetSystemTimeAsFileTime(&now);
    const auto toTicks = [](const FILETIME& f) {
        return (static_cast<unsigned long long>(f.dwHighDateTime) << 32) | f.dwLowDateTime;  // 100 ns units
    };
    return static_cast<double>(toTicks(now) - toTicks(created)) / 10000.0;
#else
    // /proc/self/stat field 22 is the start time in clock ticks after the boot; /proc/uptime is the time since the boot.
    std::ifstream stat("/proc/self/stat");
    std::string line;
    if (!std::getline(stat, line)) return 0.0;
    const std::size_t close = line.rfind(')');  // (the name in field 2 may hold spaces: count from after it)
    if (close == std::string::npos) return 0.0;
    std::istringstream rest(line.substr(close + 1));
    std::string field;
    unsigned long long startTicks = 0;
    for (int index = 3; index <= 22 && (rest >> field); ++index) {
        if (index == 22) startTicks = std::stoull(field);
    }
    std::ifstream uptimeFile("/proc/uptime");
    double uptime = 0.0;
    const long ticksPerSecond = sysconf(_SC_CLK_TCK);
    if (!(uptimeFile >> uptime) || ticksPerSecond <= 0 || startTicks == 0) return 0.0;
    const double started = static_cast<double>(startTicks) / static_cast<double>(ticksPerSecond);
    return uptime > started ? (uptime - started) * 1000.0 : 0.0;
#endif
}

}  // namespace falcon
