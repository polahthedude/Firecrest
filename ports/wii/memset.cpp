// memset for the Wii (-Wl,--wrap=memset). The C library's writes 4 bytes at a time, and each cache line is first read from the slow memory it is about to
// be written over: 14 % of the worker's time while walking on Ty's Wii (2026-12-22). `dcbz` makes a zeroed line in the cache without that read.
#include <cstddef>
#include <cstdint>

extern "C" void* __real_memset(void* to, int value, std::size_t n);

bool g_cacheReady = false;  // (set by main: the start-up code clears memory before the cache is on, and dcbz is an exception then)

extern "C" void* __wrap_memset(void* to, int value, std::size_t n) {
    const auto start = reinterpret_cast<std::uintptr_t>(to);
    // (cached memory only: dcbz on the uncached mirrors, 0xC0000000 on, is an exception)
    if (n < 128 || !g_cacheReady || start < 0x80000000u || start >= 0xC0000000u) return __real_memset(to, value, n);
    const std::uintptr_t first = (start + 31) & ~std::uintptr_t{31}, last = (start + n) & ~std::uintptr_t{31};
    if (first != start) __real_memset(to, value, first - start);
    if ((value & 0xFF) == 0) {
        for (std::uintptr_t p = first; p < last; p += 32) __asm__ volatile("dcbz 0,%0" : : "r"(p) : "memory");
    } else {
        const std::uint32_t word = 0x01010101u * static_cast<std::uint8_t>(value);
        for (std::uintptr_t p = first; p < last; p += 32) {
            __asm__ volatile("dcbz 0,%0" : : "r"(p) : "memory");
            auto* w = reinterpret_cast<volatile std::uint32_t*>(p);
            w[0] = word, w[1] = word, w[2] = word, w[3] = word, w[4] = word, w[5] = word, w[6] = word, w[7] = word;
        }
    }
    if (last != start + n) __real_memset(reinterpret_cast<void*>(last), value, start + n - last);
    return to;
}
