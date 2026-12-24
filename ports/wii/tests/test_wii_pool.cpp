// The Wii's operator new (ports/wii/pool.cpp) on the PC: blocks handed out at random never overlap, and slabs left empty are used again.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <random>

struct Lock {
    ~Lock() {}
};
static char* g_next = nullptr;  // (memory where the Wii's MEM2 is: the pool finds a slab from its address)
static int g_given = 0;
static void giveRegion(void*) { ++g_given; }
static void* memalign(std::size_t align, std::size_t n) {
    if (g_next == nullptr) g_next = static_cast<char*>(VirtualAlloc(reinterpret_cast<void*>(0x90000000), 0x4000000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (g_next == nullptr || g_next + n > reinterpret_cast<char*>(0x94000000)) return nullptr;
    void* p = g_next;
    g_next += (n + align - 1) / align * align;
    return p;
}

#include "../pool.cpp"

#define CHECK(x) \
    if (!(x)) return std::printf("CHECK failed: %s (line %d)\n", #x, __LINE__), 1

struct Held {
    unsigned char* p;
    std::size_t n;
    unsigned char mark;
};
static Held held[20000];

int main() {
    std::mt19937 random(7);
    double most = 0, used = 0, empty = 0;
    for (int round = 0; round < 4; ++round) {
        for (int i = 0; i < 400000; ++i) {
            Held& h = held[random() % 20000];
            if (h.p != nullptr) {
                CHECK(h.n == 0 || (h.p[0] == h.mark && h.p[h.n - 1] == h.mark));
                delete[] h.p;
                h.p = nullptr;
            } else {
                h.n = random() % 8 == 0 ? random() % 5000 : random() % 200;
                h.mark = static_cast<unsigned char>(random());
                h.p = new unsigned char[h.n];
                CHECK(reinterpret_cast<std::uintptr_t>(h.p) % 8 == 0);
                std::memset(h.p, h.mark, h.n);
            }
        }
        wiiPoolStats(used, empty);
        if (round == 0) most = used + empty;
        for (Held& h : held) {
            CHECK(h.p == nullptr || h.n == 0 || (h.p[0] == h.mark && h.p[h.n - 1] == h.mark));
            delete[] h.p;
            h.p = nullptr;
        }
        wiiPoolStats(used, empty);
        CHECK(used <= 1.5);  // (the program's own few)
        CHECK(used + empty <= most + 1.0);  // no new slabs for what the emptied ones hold
    }
    wiiPoolTrim(2u << 20);  // everything is free: all but ~2 MB (and the first region) goes back
    wiiPoolStats(used, empty);
    CHECK(g_given > 0 && empty >= 2.0 && used + empty <= 5.0);
    CHECK(g_room[0] == nullptr || g_room[0]->base != nullptr);
    for (Held& h : held) h.p = new unsigned char[h.n = 100], h.p[99] = 1;  // and the pool goes on
    for (Held& h : held) delete[] h.p;
    std::printf("Wii pool test passed (%.1f MB of slabs)\n", most);
    return 0;
}
