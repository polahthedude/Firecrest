#pragma once

#include <cstddef>

namespace falcon {

// Memory this process currently holds in RAM, in bytes (Windows working set); 0 if unknown.
[[nodiscard]] std::size_t processWorkingSetBytes();

// Hands back to the OS the pages this process is not actively using (memory that was freed but is
// still counted as resident, startup scratch space, rarely touched code). It lowers the resident
// size at once; anything used again is brought back on demand. Best called when loading is done.
void trimWorkingSet();

// Bytes the program's own C++ allocations (operator new) hold right now, and the most they ever held; 0 where not counted (Windows only).
// Unlike the working set this leaves out the graphics driver and the exe, so it is what a console port would have to fit.
[[nodiscard]] std::size_t heapBytes();
[[nodiscard]] std::size_t heapPeakBytes();
// The most that could be had in one piece now, to 256 KB (the Wii only, else 0): much free memory in small holes opens no world.
[[nodiscard]] std::size_t largestFreeBytes();

// Milliseconds since this process was created by the OS (so it includes loading the exe and the
// C runtime, before main() runs); 0 if unknown.
[[nodiscard]] double millisSinceProcessStart();

// Set (by the main thread) around a big allocation that may fail and has a way out, so the Wii's main-thread reserve (ports/wii/game.cpp)
// is not spent on it: the reserve is for the small allocations of a frame, which have none.
inline bool g_allocMayFail = false;
struct AllocMayFail {  // (set for a scope that catches its own bad_alloc)
    bool was = g_allocMayFail;
    AllocMayFail() { g_allocMayFail = true; }
    ~AllocMayFail() { g_allocMayFail = was; }
    AllocMayFail(const AllocMayFail&) = delete;
    AllocMayFail& operator=(const AllocMayFail&) = delete;
};

}  // namespace falcon
