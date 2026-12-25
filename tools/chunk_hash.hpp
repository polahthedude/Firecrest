#pragma once

// One value for everything in a chunk (or its light), the same on every machine: the chunk tests of the PC (tools/bench_chunks.cpp), the
// Wii (ports/wii/main.cpp) and the 3DS (ports/3ds/main.cpp) compare their sums over the chunks, which do not depend on the order.
#include "falcon/world/chunk.hpp"
#include "falcon/world/light.hpp"

#include <cstdint>
#include <vector>

struct Hasher {
    std::uint64_t h = 0xcbf29ce484222325ull;
    void add(std::uint64_t v) {
        h ^= v;
        h *= 0x100000001b3ull;
    }
};

// One value that depends on the chunk's place and everything in it; the sum over the chunks does not depend on the order they were made in.
inline std::uint64_t hashChunk(int cx, int cz, const falcon::Chunk& chunk) {
    Hasher h;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32 | static_cast<std::uint32_t>(cz));
    std::vector<falcon::Block> blocks(falcon::kSectionVolume);
    for (const falcon::SectionPtr& section : chunk.sections) {
        if (!section) {
            h.add(0xFFFFFFFFull);
            continue;
        }
        section->decode(blocks.data());
        for (const falcon::Block b : blocks) h.add(static_cast<std::uint64_t>(falcon::stateId(b)));
    }
    if (chunk.biomes) {
        for (const std::uint8_t id : chunk.biomes->ids) h.add(id);
    }
    return h.h;
}

inline std::uint64_t hashLight(int cx, int cz, const falcon::ChunkLight& light) {
    Hasher h;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32 | static_cast<std::uint32_t>(cz));
    for (int s = 0; s < falcon::kSectionCount; ++s) {
        const auto i = static_cast<std::size_t>(s);
        h.add(light.skyFill[i]);
        h.add(light.blockFill[i]);
        for (const auto* arrays : {&light.sky, &light.block}) {
            const auto& a = (*arrays)[i];
            h.add(a ? 1u : 0u);
            if (a) {
                for (const std::uint8_t byte : a->data) h.add(byte);
            }
        }
    }
    return h.h;
}
