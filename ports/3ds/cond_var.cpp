// What std::condition_variable stands on, in place of libctru 2.7.0's own (link options --wrap=__syscall_cond_..., CMakeLists.txt), which loses
// wake-ups. It counts the threads that wait and parks each on that count while it is below zero. Two threads that have counted themselves
// but are not parked yet, and one notify_one: the count goes from -2 to -1, nobody is there to be woken, and both then park, for one of whom
// the count is never below zero again: no notify, not even notify_all, reaches it. With chunk workers on two cores that was the first world
// left (2026-12-24: the count at 0 with a worker parked on it).
//
// Here each waiting thread has a flag of its own on its stack, in a list the condition variable holds: whoever wakes it takes it off
// the list and sets its flag, parked already or not.
#include <3ds.h>

#include <cerrno>
#include <cstdint>
#include <sys/lock.h>

namespace {
struct Waiter {
    s32 woken = -1;  // (below zero: not yet)
    Waiter* next = nullptr;
};
static_assert(sizeof(Waiter*) == sizeof(_COND_T));
// ponytail: one lock for every condition variable's list, held for a few instructions.
LightLock g_lists = 1;  // (what LightLock_Init sets)

Waiter*& listOf(_COND_T* cond) { return *reinterpret_cast<Waiter**>(cond); }  // (null as it starts: __COND_INITIALIZER is 0)

void wake(Waiter* w) {
    __dmb();
    __atomic_store_n(&w->woken, 0, __ATOMIC_RELEASE);
    // (the thread may have seen the flag and gone before this: the address is only a number then, and whoever parks there next looks again)
    syncArbitrateAddress(&w->woken, ARBITRATION_SIGNAL, 1);
}

int wait(_COND_T* cond, _LOCK_T* lock, std::uint64_t timeoutNs) {
    Waiter self;
    LightLock_Lock(&g_lists);
    Waiter** end = &listOf(cond);
    while (*end != nullptr) end = &(*end)->next;  // (the first to wait is the first woken)
    *end = &self;
    LightLock_Unlock(&g_lists);
    LightLock_Unlock(lock);

    const bool forever = static_cast<s64>(timeoutNs) < 0;
    const u64 start = svcGetSystemTick();
    int result = 0;
    while (__atomic_load_n(&self.woken, __ATOMIC_ACQUIRE) < 0) {
        if (forever) {
            syncArbitrateAddress(&self.woken, ARBITRATION_WAIT_IF_LESS_THAN, 0);
            continue;
        }
        const u64 gone = static_cast<u64>(static_cast<double>(svcGetSystemTick() - start) * (1.0e9 / SYSCLOCK_ARM11));
        if (gone < timeoutNs) {
            syncArbitrateAddressWithTimeout(&self.woken, ARBITRATION_WAIT_IF_LESS_THAN_TIMEOUT, 0, static_cast<s64>(timeoutNs - gone));
            continue;
        }
        LightLock_Lock(&g_lists);
        Waiter** w = &listOf(cond);
        while (*w != nullptr && *w != &self) w = &(*w)->next;
        const bool stillThere = *w == &self;  // (else it was woken at the last moment)
        if (stillThere) *w = self.next;
        LightLock_Unlock(&g_lists);
        if (stillThere) {
            result = ETIMEDOUT;
            break;
        }
        // (taken off the list by a waker that is about to set the flag: `self` has to outlive that)
        svcSleepThread(1000);
    }
    LightLock_Lock(lock);
    return result;
}
}  // namespace

extern "C" {
int __wrap___syscall_cond_signal(_COND_T* cond) {
    LightLock_Lock(&g_lists);
    if (Waiter* w = listOf(cond)) {
        listOf(cond) = w->next;
        wake(w);
    }
    LightLock_Unlock(&g_lists);
    return 0;
}
int __wrap___syscall_cond_broadcast(_COND_T* cond) {
    LightLock_Lock(&g_lists);
    for (Waiter* w = listOf(cond); w != nullptr;) {
        Waiter* const next = w->next;  // (read before it is woken: it is gone after)
        wake(w);
        w = next;
    }
    listOf(cond) = nullptr;
    LightLock_Unlock(&g_lists);
    return 0;
}
int __wrap___syscall_cond_wait(_COND_T* cond, _LOCK_T* lock, std::uint64_t timeoutNs) { return wait(cond, lock, timeoutNs); }
int __wrap___syscall_cond_wait_recursive(_COND_T* cond, _LOCK_RECURSIVE_T* lock, std::uint64_t timeoutNs) {
    if (lock->counter != 1) return EBADF;  // (as libctru's: held once, or its unlock would not let go)
    const auto owner = lock->thread_tag;
    lock->thread_tag = 0, lock->counter = 0;
    const int result = wait(cond, &lock->lock, timeoutNs);
    lock->thread_tag = owner, lock->counter = 1;
    return result;
}
}
