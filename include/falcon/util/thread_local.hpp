#pragma once

// FALCON_THREAD_LOCAL(name, Type): a function-local `thread_local Type name` (zero / default made), the same on every platform.
// The Wii's libogc sets up no thread-local storage (r2 holds the small-data base, so a real thread_local read faults): there each
// thread's copy is made the first time that thread asks for it and found again by the thread's id. A thread that ends lets its copies
// go (releaseThreadCopies, called by every std::thread as it ends: ports/wii/platform_wii.cpp), and its slots are used again.
// (tests/test_per_thread.cpp builds this on the PC with FALCON_PER_THREAD_TEST and its own ThreadId, perThreadSelf and PerThreadLock.)
#if defined(GEKKO) || defined(FALCON_PER_THREAD_TEST)
#ifdef GEKKO
#include <ogc/irq.h>
#include <ogc/lwp.h>
#endif

#include <cstdio>
#include <cstdlib>

namespace falcon {

#ifdef GEKKO
using ThreadId = lwp_t;
inline ThreadId perThreadSelf() { return LWP_GetSelf(); }
struct PerThreadLock {  // (one CPU: with interrupts off no other thread runs)
    u32 level = IRQ_Disable();
    ~PerThreadLock() { IRQ_Restore(level); }
};
#endif

class PerThreadBase {
public:
    virtual void release(ThreadId owner) = 0;
    PerThreadBase* nextInstance = nullptr;
    static inline PerThreadBase* instances = nullptr;

protected:
    PerThreadBase() {
        const PerThreadLock lock;
        nextInstance = instances;
        instances = this;
    }
    ~PerThreadBase() = default;  // (statics: never destroyed while the game runs)
};

// The calling thread's copies, every FALCON_THREAD_LOCAL's, are let go of. Each std::thread calls it as it ends: before, the copies
// of a world's worker threads stayed after the world was left, ~4.9 MB more each time a world was opened.
inline void releaseThreadCopies() {
    const ThreadId self = perThreadSelf();
    for (PerThreadBase* p = PerThreadBase::instances; p != nullptr; p = p->nextInstance) p->release(self);
}

template <class T>
class PerThread final : public PerThreadBase {
public:
    T& get() {
        const ThreadId self = perThreadSelf();
        const int n = count_;
        for (int i = 0; i < n; ++i)
            if (slots_[i].value != nullptr && slots_[i].owner == self) return *slots_[i].value;
        T* made = new T();
        bool full;
        {
            const PerThreadLock lock;
            int i = 0;
            while (i < count_ && slots_[i].value != nullptr) ++i;  // (a slot an ended thread let go of, else a new one)
            full = i == kSlots;
            if (!full) {
                slots_[i] = {self, made};
                if (i == count_) count_ = count_ + 1;
            }
        }
        if (full) {  // (never abort with interrupts off: the Wii would stop dead, with no word of why)
            std::fputs("FALCON_THREAD_LOCAL: more than 32 threads asked for their copy\n", stdout);
            std::abort();
        }
        return *made;
    }
    void release(ThreadId owner) override {
        for (int i = 0; i < count_; ++i) {
            T* gone = nullptr;
            {
                const PerThreadLock lock;
                if (slots_[i].value != nullptr && slots_[i].owner == owner) gone = slots_[i].value, slots_[i] = {};
            }
            delete gone;
        }
    }

private:
    // ponytail: 32 threads at once at most.
    static constexpr int kSlots = 32;
    struct Slot {
        ThreadId owner;
        T* value;
    };
    Slot slots_[kSlots]{};
    volatile int count_ = 0;
};

}  // namespace falcon

#define FALCON_THREAD_LOCAL(name, ...)                         \
    static ::falcon::PerThread<__VA_ARGS__> name##PerThread_; \
    __VA_ARGS__& name = name##PerThread_.get()
#else
#define FALCON_THREAD_LOCAL(name, ...) thread_local __VA_ARGS__ name
#endif
