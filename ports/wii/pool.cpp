// The Wii's operator new: everything up to 3 KB, and a section's 4 KB of blocks, comes from slabs of one size each; the rest from malloc.
// Chunks, plans and caches come and go all the time, and the small blocks that outlived the big ones round them left the heap in holes:
// a walk of seven minutes had 17 MB free and no 72 KB in one piece. A slab whose blocks are all freed goes to whichever size asks next.
// The slabs come first from one region taken at startup (wiiPoolReserve, sized for the render distance), then 1 MB at a time.
// A 1 MB region whose slabs are all empty goes back to malloc (wiiPoolTrim, once a second); the first region stays. Not with FALCON_WII_HEAP_TRACE (heap_trace.cpp has its own operator new).
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <malloc.h>
#include <new>

#ifdef __wii__
#include <tuxedo/ppc/intrinsics.h>
static void giveRegion(void* p) { std::free(p); }
// One core: with interrupts off no other thread runs. A mutex here was over 1% of the chunk worker's time, for a dozen instructions at a go.
struct Lock {
    PPCIrqState state = PPCIrqLockByMsr();
    ~Lock() { PPCIrqUnlockByMsr(state); }
};
#endif  // (else ports/wii/tests/test_wii_pool.cpp, with a lock, a memalign and a giveRegion of its own)

namespace {

constexpr std::size_t kSlab = 64 * 1024;  // (and aligned to it: the slab of a block is found from its address)
struct Slab {
    char* base = nullptr;  // null: not a slab's 64 KB
    void* free = nullptr;  // freed slots, linked through their first word
    Slab *next = nullptr, *prev = nullptr;  // among its size's slabs with room (or the empty ones: next only)
    std::uint16_t used = 0, fresh = 0;      // slots handed out; slots ever handed out (the rest were never touched)
    std::uint8_t size = 0;                  // which of kSizes
    std::uint16_t region = 0;               // which of g_regions
};
// (a make_shared adds its counts to a section's 2048 or 4096 bytes: the last two)
constexpr std::array<std::uint16_t, 22> kSizes = {16, 24, 32, 40, 48, 64, 80, 96, 128, 160, 192, 256, 320, 384, 512, 768, 1024, 1536, 2112, 2560, 3072, 4160};
constexpr std::size_t kSmall = 3072, kSectionLo = 4080;
constexpr auto kSizeOf = [] {  // by the 8 bytes
    std::array<std::uint8_t, kSmall / 8 + 1> t{};
    for (std::size_t i = 0, k = 0; i < t.size(); ++i) {
        if (i * 8 > kSizes[k]) ++k;
        t[i] = static_cast<std::uint8_t>(k);
    }
    return t;
}();
constexpr std::size_t slotsIn(std::size_t size) { return kSlab / kSizes[size]; }

constexpr std::uintptr_t kMem1 = 0x80000000u, kMem1End = 0x81800000u, kMem2 = 0x90000000u, kMem2End = 0x94000000u;
Slab g_slabs[(kMem1End - kMem1 + kMem2End - kMem2) / kSlab];  // by address
Slab* g_room[kSizes.size()];  // each size's slabs with a slot free
Slab* g_empty = nullptr;      // slabs of no size
std::size_t g_slabCount = 0, g_emptyCount = 0;
struct Region {
    char* base = nullptr;
    std::uint16_t slabs = 0, empty = 0;
};
Region g_regions[256];

Slab* slabOf(const void* p) {  // the slab p is in, if any
    const auto a = reinterpret_cast<std::uintptr_t>(p);
    if (a < kMem1 || a >= kMem2End || (a >= kMem1End && a < kMem2)) return nullptr;
    Slab* s = &g_slabs[(a < kMem1End ? a - kMem1 : a - kMem2 + (kMem1End - kMem1)) / kSlab];
    return s->base != nullptr ? s : nullptr;
}

bool addSlabs(std::size_t bytes) {  // (a multiple of kSlab; not under the lock)
    char* region = static_cast<char*>(memalign(kSlab, bytes));
    if (region == nullptr) return false;
    const Lock lock;
    std::size_t r = 0;
    while (r < std::size(g_regions) && g_regions[r].base != nullptr) ++r;
    if (r == std::size(g_regions)) return false;  // ponytail: 256 regions are more than the Wii's memory; the block would be lost
    g_regions[r] = {region, static_cast<std::uint16_t>(bytes / kSlab), static_cast<std::uint16_t>(bytes / kSlab)};
    for (std::size_t o = bytes; o != 0;) {  // (the lowest is used first)
        o -= kSlab;
        const auto a = reinterpret_cast<std::uintptr_t>(region + o);
        Slab& s = g_slabs[(a < kMem1End ? a - kMem1 : a - kMem2 + (kMem1End - kMem1)) / kSlab];
        s = {};
        s.base = region + o;
        s.region = static_cast<std::uint16_t>(r);
        s.next = g_empty;
        g_empty = &s;
        ++g_slabCount, ++g_emptyCount;
    }
    return true;
}

void link(Slab& s) {
    s.prev = nullptr;
    s.next = g_room[s.size];
    if (s.next != nullptr) s.next->prev = &s;
    g_room[s.size] = &s;
}
void unlink(Slab& s) {
    (s.prev != nullptr ? s.prev->next : g_room[s.size]) = s.next;
    if (s.next != nullptr) s.next->prev = s.prev;
}

void* take(std::size_t size) {  // null: no slab with room
    Slab* s = g_room[size];
    if (s == nullptr) {
        if (g_empty == nullptr) return nullptr;
        s = g_empty;
        g_empty = s->next;
        --g_emptyCount, --g_regions[s->region].empty;
        s->free = nullptr;
        s->used = s->fresh = 0;
        s->size = static_cast<std::uint8_t>(size);
        link(*s);
    }
    void* p = s->free;
    if (p != nullptr) s->free = *static_cast<void**>(p);
    else p = s->base + static_cast<std::size_t>(s->fresh++) * kSizes[size];
    if (++s->used == slotsIn(size)) unlink(*s);
    return p;
}

void* allocate(std::size_t n) {
    if (n <= kSmall || (n >= kSectionLo && n <= kSizes.back())) {
        const std::size_t size = n <= kSmall ? kSizeOf[(n + 7) / 8] : kSizes.size() - 1;
        do {
            const Lock lock;
            if (void* p = take(size)) return p;
        } while (addSlabs(1024 * 1024) || addSlabs(kSlab));
    }
    return std::malloc(n == 0 ? 1 : n);
}

void release(void* p) {
    if (p == nullptr) return;
    Slab* const s = slabOf(p);  // (no lock: p is still handed out, so its slab cannot go)
    if (s == nullptr) return std::free(p);
    const Lock lock;
    if (s->used == slotsIn(s->size)) link(*s);
    *static_cast<void**>(p) = s->free;
    s->free = p;
    if (--s->used == 0) {
        unlink(*s);
        s->next = g_empty;
        g_empty = s;
        ++g_emptyCount, ++g_regions[s->region].empty;
    }
}

}  // namespace

std::size_t wiiFailedBytes = 0;  // what the last allocation that failed asked for (game.cpp logs it)

namespace {

void* allocateOrThrow(std::size_t n) {
    for (;;) {
        if (void* p = allocate(n)) return p;
        wiiFailedBytes = n;
        std::new_handler handler = std::get_new_handler();
        if (handler == nullptr) throw std::bad_alloc();
        handler();  // (game.cpp's lets the main thread's reserve go, or throws)
    }
}

}  // namespace

void wiiPoolReserve(std::size_t bytes) {
    if (bytes >= kSlab) addSlabs(bytes / kSlab * kSlab);
}

// Regions left wholly empty go back to malloc, but `keep` bytes of empty slabs stay for the next chunks.
void wiiPoolTrim(std::size_t keep) {
    for (std::size_t r = 1; r < std::size(g_regions); ++r) {  // (0: the one taken at startup)
        char* gone = nullptr;
        {
            const Lock lock;
            Region& region = g_regions[r];
            if (region.base == nullptr || region.empty != region.slabs || (g_emptyCount - region.slabs) * kSlab < keep) continue;
            for (Slab** s = &g_empty; *s != nullptr;) {
                if ((*s)->region != r) {
                    s = &(*s)->next;
                    continue;
                }
                Slab* out = *s;
                *s = out->next;
                out->base = nullptr;
            }
            g_slabCount -= region.slabs, g_emptyCount -= region.slabs;
            gone = region.base;
            region = {};
        }
        giveRegion(gone);
    }
}

// Slabs in use (MB) and the empty ones (MB): for the watchdog's line.
void wiiPoolStats(double& usedMB, double& emptyMB) {
    const Lock lock;
    usedMB = static_cast<double>((g_slabCount - g_emptyCount) * kSlab) / 1048576.0;
    emptyMB = static_cast<double>(g_emptyCount * kSlab) / 1048576.0;
}

void* operator new(std::size_t n) { return allocateOrThrow(n); }
void* operator new[](std::size_t n) { return allocateOrThrow(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try {
        return allocateOrThrow(n);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    try {
        return allocateOrThrow(n);
    } catch (...) {
        return nullptr;
    }
}
void operator delete(void* p) noexcept { release(p); }
void operator delete[](void* p) noexcept { release(p); }
void operator delete(void* p, std::size_t) noexcept { release(p); }
void operator delete[](void* p, std::size_t) noexcept { release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { release(p); }
