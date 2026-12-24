// The Wii's FALCON_THREAD_LOCAL (util/thread_local.hpp) on the PC: a thread that ends lets its copy go, and the next thread gets a
// fresh one in its slot, so worker threads made again for each world no longer pile up copies (or hit the 32-thread abort).
#include <cstdio>

namespace falcon {
using ThreadId = unsigned;
inline ThreadId g_self = 1;
inline ThreadId perThreadSelf() { return g_self; }
struct PerThreadLock {
    ~PerThreadLock() {}  // (one thread here: nothing to lock)
};
}  // namespace falcon

#define FALCON_PER_THREAD_TEST
#include "falcon/util/thread_local.hpp"

#define CHECK(x) \
    if (!(x)) return std::printf("CHECK failed: %s (line %d)\n", #x, __LINE__), 1

static int g_live = 0;
struct Scratch {
    int value = 0;
    Scratch() { ++g_live; }
    ~Scratch() { --g_live; }
};

static Scratch& scratch() {
    FALCON_THREAD_LOCAL(s, Scratch);
    return s;
}

int main() {
    falcon::g_self = 1;  // the main thread, which never ends
    scratch().value = 7;
    for (unsigned thread = 2; thread < 200; ++thread) {  // a world's worker, made and ended again and again
        falcon::g_self = thread;
        CHECK(scratch().value == 0);  // a fresh copy, not an ended thread's
        scratch().value = 5;
        CHECK(&scratch() == &scratch());
        falcon::releaseThreadCopies();
        CHECK(g_live == 1);
    }
    falcon::g_self = 1;
    CHECK(scratch().value == 7);
    std::puts("per-thread copies: all checks passed");
    return 0;
}
