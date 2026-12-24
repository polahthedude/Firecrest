// 64-bit atomics for the Wii. Its PowerPC 750 has no 8-byte atomic instructions and devkitPPC ships no libatomic, so GCC's calls for
// std::atomic<std::uint64_t> (worldgen's counters) land here. The Wii has one core and threads only switch on an interrupt, so
// doing the operation with interrupts off makes it atomic. Only the three the code uses are here; the linker names any other.
#include <ogc/irq.h>
#include <stdint.h>

uint64_t __atomic_load_8(const volatile void* p, int order) {
    (void)order;
    const u32 level = IRQ_Disable();
    const uint64_t v = *(const volatile uint64_t*)p;
    IRQ_Restore(level);
    return v;
}

void __atomic_store_8(volatile void* p, uint64_t v, int order) {
    (void)order;
    const u32 level = IRQ_Disable();
    *(volatile uint64_t*)p = v;
    IRQ_Restore(level);
}

uint64_t __atomic_fetch_add_8(volatile void* p, uint64_t v, int order) {
    (void)order;
    const u32 level = IRQ_Disable();
    const uint64_t old = *(volatile uint64_t*)p;
    *(volatile uint64_t*)p = old + v;
    IRQ_Restore(level);
    return old;
}
