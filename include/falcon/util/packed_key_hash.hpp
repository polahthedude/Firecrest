#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace falcon {

// A hash for 64-bit keys that pack two coordinates (x << 32 | z, and the like). Where size_t is 32 bits (the Wii) std::hash<uint64_t>
// keeps only the low half, so every key with the same z shares a bucket (a chunk lookup walked ~11 keys, a biome column ~40): the
// halves are mixed there. Where it is 64 bits, std::hash as before (the same buckets and iteration order).
struct PackedKeyHash {
    std::size_t operator()(std::uint64_t k) const {
        if constexpr (sizeof(std::size_t) >= 8) return std::hash<std::uint64_t>()(k);
        else return static_cast<std::size_t>((k ^ (k >> 32)) * 0x9E3779B97F4A7C15ULL >> 32);
    }
};

}  // namespace falcon
