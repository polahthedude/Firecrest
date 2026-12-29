// Live heap by caller, for finding what fills the Wii's ~60 MB (built only with -DFALCON_WII_HEAP_TRACE=ON).
// Every operator new carries an 8-byte header {size, return address}; a fixed table sums the live bytes per return address.
// heapTraceDump() prints the biggest; resolve the addresses with powerpc-eabi-addr2line -i -f -C -e falcon_wii_game.elf.
// malloc, calloc, realloc, memalign and free are wrapped too (-Wl,--wrap): those blocks are found by pointer in a table (no header), so a
// block the C library made inside itself and frees through us is just freed. Their callers are marked with the low bit set ("m").
#include <tuxedo/sync.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <malloc.h>
#include <new>

namespace {

struct Site {
    std::uintptr_t caller;
    std::int64_t bytes;
    std::int64_t count;
};
constexpr std::size_t kSites = 16384;  // a power of two
Site g_sites[kSites];
KMutex g_lock;
std::int64_t g_total = 0;

Site& site(std::uintptr_t caller) {
    std::size_t i = (caller >> 2) * 2654435761u & (kSites - 1);
    while (g_sites[i].caller != 0 && g_sites[i].caller != caller) i = (i + 1) & (kSites - 1);
    g_sites[i].caller = caller;
    return g_sites[i];
}

extern "C" {
void* __real_malloc(std::size_t);
void __real_free(void*);
void* __real_calloc(std::size_t, std::size_t);
void* __real_realloc(void*, std::size_t);
void* __real_memalign(std::size_t, std::size_t);
}

// The malloc'd blocks: pointer -> {size, caller}. Open addressing; 1 marks a freed slot.
struct Block {
    std::uintptr_t ptr;
    std::uint32_t size;
    std::uint32_t caller;
};
constexpr std::size_t kBlocks = 1u << 16;
Block g_blocks[kBlocks];
std::int64_t g_mallocTotal = 0;

std::size_t slotOf(std::uintptr_t p) { return (p >> 3) * 2654435761u & (kBlocks - 1); }
void noteMalloc(void* p, std::size_t n, void* caller) {
    if (p == nullptr) return;
    KMutexLock(&g_lock);
    for (std::size_t i = slotOf(reinterpret_cast<std::uintptr_t>(p)), k = 0; k < kBlocks; ++k, i = (i + 1) & (kBlocks - 1)) {
        if (g_blocks[i].ptr > 1) continue;
        g_blocks[i] = {reinterpret_cast<std::uintptr_t>(p), static_cast<std::uint32_t>(n), static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(caller)) | 1u};
        Site& s = site(g_blocks[i].caller);
        s.bytes += static_cast<std::int64_t>(n);
        ++s.count;
        g_mallocTotal += static_cast<std::int64_t>(n);
        break;
    }
    KMutexUnlock(&g_lock);
}
void noteFree(void* p) {
    if (p == nullptr) return;
    KMutexLock(&g_lock);
    for (std::size_t i = slotOf(reinterpret_cast<std::uintptr_t>(p)), k = 0; k < kBlocks && g_blocks[i].ptr != 0; ++k, i = (i + 1) & (kBlocks - 1)) {
        if (g_blocks[i].ptr != reinterpret_cast<std::uintptr_t>(p)) continue;
        Site& s = site(g_blocks[i].caller);
        s.bytes -= g_blocks[i].size;
        --s.count;
        g_mallocTotal -= g_blocks[i].size;
        g_blocks[i].ptr = 1;
        break;
    }
    KMutexUnlock(&g_lock);
}

struct Header {
    std::uint32_t size;
    std::uint32_t caller;
};

void* take(std::size_t n, void* caller, bool nothrow) {
    auto* h = static_cast<Header*>(__real_malloc(n + sizeof(Header)));
    if (n >= (1u << 20) || h == nullptr) {  // (the big ones and the failures, with who asked: what takes the last free memory)
        static int told = 0;
        if (told < 400) {
            ++told;
            std::printf("[heap] %s %u bytes for %08x\n", h == nullptr ? "FAILED" : "big", static_cast<unsigned>(n), static_cast<unsigned>(reinterpret_cast<std::uintptr_t>(caller)));
        }
    }
    if (h == nullptr) {
        if (nothrow) return nullptr;
        throw std::bad_alloc();
    }
    h->size = static_cast<std::uint32_t>(n);
    h->caller = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(caller));
    KMutexLock(&g_lock);
    Site& s = site(h->caller);
    s.bytes += static_cast<std::int64_t>(n);
    ++s.count;
    g_total += static_cast<std::int64_t>(n);
    KMutexUnlock(&g_lock);
    return h + 1;
}

void give(void* p) {
    if (p == nullptr) return;
    Header* h = static_cast<Header*>(p) - 1;
    KMutexLock(&g_lock);
    Site& s = site(h->caller);
    s.bytes -= h->size;
    --s.count;
    g_total -= h->size;
    KMutexUnlock(&g_lock);
    __real_free(h);
}

}  // namespace

extern "C" {
void* __wrap_malloc(std::size_t n) {
    void* p = __real_malloc(n);
    noteMalloc(p, n, __builtin_return_address(0));
    return p;
}
void* __wrap_calloc(std::size_t a, std::size_t b) {
    void* p = __real_calloc(a, b);
    noteMalloc(p, a * b, __builtin_return_address(0));
    return p;
}
void* __wrap_memalign(std::size_t align, std::size_t n) {
    void* p = __real_memalign(align, n);
    noteMalloc(p, n, __builtin_return_address(0));
    return p;
}
void* __wrap_realloc(void* old, std::size_t n) {
    noteFree(old);
    void* p = __real_realloc(old, n);
    noteMalloc(p, n, __builtin_return_address(0));
    return p;
}
void __wrap_free(void* p) {
    noteFree(p);
    __real_free(p);
}
}

// FALCON_HEAP_DEEP=<n>: the caller n calls further out, for what the standard library asks for (a string's copy says nothing of whose it is).
static int g_deep = 0;
static inline __attribute__((always_inline)) void* callerOf(void* direct) {
    if (g_deep == 0) return direct;
    const auto* frame = static_cast<const std::uintptr_t*>(__builtin_frame_address(0));
    for (int i = 0; i <= g_deep; ++i) {
        const auto* next = reinterpret_cast<const std::uintptr_t*>(frame[0]);
        if (next < reinterpret_cast<const std::uintptr_t*>(0x80000000u) || next >= reinterpret_cast<const std::uintptr_t*>(0x94000000u)) return direct;
        frame = next;
    }
    return reinterpret_cast<void*>(frame[1]);
}

void* operator new(std::size_t n) { return take(n, callerOf(__builtin_return_address(0)), false); }
void* operator new[](std::size_t n) { return take(n, callerOf(__builtin_return_address(0)), false); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { return take(n, __builtin_return_address(0), true); }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { return take(n, __builtin_return_address(0), true); }
void operator delete(void* p) noexcept { give(p); }
void operator delete[](void* p) noexcept { give(p); }
void operator delete(void* p, std::size_t) noexcept { give(p); }
void operator delete[](void* p, std::size_t) noexcept { give(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { give(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { give(p); }

// The biggest holders now, to stdout (game.txt).
void heapTraceDump(const char* when) {
    if (const char* deep = std::getenv("FALCON_HEAP_DEEP")) g_deep = std::atoi(deep);
    static Site top[64];
    std::size_t n = 0;
    KMutexLock(&g_lock);
    const std::int64_t total = g_total, mallocTotal = g_mallocTotal;
    for (const Site& s : g_sites) {
        if (s.caller == 0 || s.bytes < 16 * 1024) continue;
        if (n < 64) {
            top[n++] = s;
        } else {
            Site* least = std::min_element(top, top + n, [](const Site& a, const Site& b) { return a.bytes < b.bytes; });
            if (s.bytes > least->bytes) *least = s;
        }
    }
    KMutexUnlock(&g_lock);
    std::sort(top, top + n, [](const Site& a, const Site& b) { return a.bytes > b.bytes; });
    double used = static_cast<double>(mallinfo().uordblks) / 1048576.0;
    if (used > 200.0) used -= static_cast<double>(0x90000000u - 0x81800000u) / 1048576.0;  // (the hole between MEM1 and MEM2: game.cpp heapMB)
    std::printf("[heap] %s: operator new holds %.2f MB, malloc %.2f MB, of %.2f MB in use\n", when, static_cast<double>(total) / 1048576.0,
                static_cast<double>(mallocTotal) / 1048576.0, used);
    for (std::size_t i = 0; i < n; ++i)
        std::printf("[heap]   %08x %8.1f KB in %lld\n", static_cast<unsigned>(top[i].caller), static_cast<double>(top[i].bytes) / 1024.0, static_cast<long long>(top[i].count));
}
