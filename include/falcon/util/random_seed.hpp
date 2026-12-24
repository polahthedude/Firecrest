#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <random>

namespace falcon {

// 64 bits that differ at every call and every start of the program: use this, not std::random_device, which on the Wii is a generator that begins
// at the same place each time it is made (every new world had the same seed). So the clocks are mixed in: the date, and the ticks since the start,
// which depend on when a button was pressed. Not for secrets.
inline std::uint64_t randomSeed() {
    static std::atomic<std::uint64_t> calls{0};
    const auto mix = [](std::uint64_t v) {  // (splitmix64)
        v += 0x9E3779B97F4A7C15ull;
        v = (v ^ (v >> 30)) * 0xBF58476D1CE4E5B9ull;
        v = (v ^ (v >> 27)) * 0x94D049BB133111EBull;
        return v ^ (v >> 31);
    };
    std::random_device device;
    std::uint64_t seed = mix((static_cast<std::uint64_t>(device()) << 32) | device());
    seed = mix(seed ^ static_cast<std::uint64_t>(std::chrono::system_clock::now().time_since_epoch().count()));
    seed = mix(seed ^ static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));
    return mix(seed ^ ++calls);
}

}  // namespace falcon
