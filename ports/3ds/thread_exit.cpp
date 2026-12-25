// The destructors of a thread's thread_local objects, for the 3DS. libctru has no thread keys (__syscall_tls_create and the rest), which is what
// the compiler's own __cxa_thread_atexit hangs them on, so they never ran: every thread that ended left its copies behind (3.5 MB for
// one that made chunks, 2026-12-23). This takes its place; a thread calls runThreadDestructors as the last thing it does.
#include "thread_exit.hpp"

#include <new>

namespace {
struct Entry {
    void (*destroy)(void*);
    void* object;
    Entry* next;
};
thread_local Entry* t_entries = nullptr;
}  // namespace

extern "C" int __cxa_thread_atexit(void (*destroy)(void*), void* object, void*) noexcept {
    Entry* entry = new (std::nothrow) Entry{destroy, object, t_entries};
    if (!entry) return -1;
    t_entries = entry;
    return 0;
}

void runThreadDestructors() {
    while (Entry* entry = t_entries) {  // (the last made first; one may make another as it goes)
        t_entries = entry->next;
        entry->destroy(entry->object);
        delete entry;
    }
}
