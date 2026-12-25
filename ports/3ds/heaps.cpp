// How the program's memory is shared between malloc and the GPU's (linear) heap; it takes the place of libctru's own (a weak function).
//
// malloc's heap has 96 MB of addresses (0x08000000 to 0x0E000000) and a New 3DS gives a program more than that: the rest has to be linear.
// libctru 2.7.0 asks for it all the same, and a real New 3DS then stops the program before main (2026-12-23; Azahar lets it through). 2.7.1
// has the limit too, but this also takes the least linear heap a program wants (kFalconLinearHeap) and gives malloc everything up to the limit.
#include <3ds.h>

extern "C" {
extern char* fake_heap_start;
extern char* fake_heap_end;
extern u32 __ctru_heap;
extern u32 __ctru_linear_heap;
extern u32 __ctru_heap_size;
extern u32 __ctru_linear_heap_size;
extern const u32 kFalconLinearHeap;  // (bytes, whole pages: each program's own)
void mappableInit(u32 addrMin, u32 addrMax);

void __system_allocateHeaps(void) {
    constexpr u32 kMallocMost = 96u << 20;
    Handle limits = 0;
    if (R_FAILED(svcGetResourceLimit(&limits, CUR_PROCESS_HANDLE))) svcBreak(USERBREAK_PANIC);
    s64 most = 0, used = 0;
    ResourceLimitType kind = RESLIMIT_COMMIT;
    svcGetResourceLimitLimitValues(&most, limits, &kind, 1);
    svcGetResourceLimitCurrentValues(&used, limits, &kind, 1);
    svcCloseHandle(limits);

    const u32 free = static_cast<u32>(most - used) & ~0xFFFu;
    if (free <= kFalconLinearHeap) svcBreak(USERBREAK_PANIC);
    __ctru_heap_size = free - kFalconLinearHeap;
    if (__ctru_heap_size > kMallocMost) __ctru_heap_size = kMallocMost;
    __ctru_linear_heap_size = free - __ctru_heap_size;

    const auto access = static_cast<MemPerm>(MEMPERM_READ | MEMPERM_WRITE);
    if (R_FAILED(svcControlMemory(&__ctru_heap, OS_HEAP_AREA_BEGIN, 0, __ctru_heap_size, MEMOP_ALLOC, access))) svcBreak(USERBREAK_PANIC);
    if (R_FAILED(svcControlMemory(&__ctru_linear_heap, 0, 0, __ctru_linear_heap_size, MEMOP_ALLOC_LINEAR, access))) svcBreak(USERBREAK_PANIC);
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
    fake_heap_start = reinterpret_cast<char*>(__ctru_heap);
    fake_heap_end = fake_heap_start + __ctru_heap_size;
}
}
