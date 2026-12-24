#pragma once

#include "falcon/worldgen/material.hpp"

#include <cstdint>
#include <vector>

namespace falcon::worldgen {

// The Nether's caves: the game's cave carver with the settings of data/<namespace>/worldgen/carver/nether_cave.json (the 26.3 carver, reconstructed from observed behaviour): one chance in five
// per chunk of up to nine caves at any height from 0 to 126, each a tunnel of 0 to 6 blocks thick whose height is five times its width (start_vertical_radius_multiplier 5, the branches
// after a split are round again), now and then with a round room at its start, cut out of the netherrack and the blocks laid on it. A cell below the lava sea (y < 32) is filled with
// lava, the rest is air. The random numbers are the game's own (LegacyRandomSource, setLargeFeatureSeed, one tunnel seed each), so a seed gives the game's caves in the game's places:
// every chunk replays the caves of the 17 x 17 chunks round it and keeps what reaches into itself. NOT checked against the reference client's blocks.
class NetherCarver {
public:
    explicit NetherCarver(std::int64_t seed) : seed_(seed) {}

    // Marks the cells of a chunk that the caves cut (see OverworldGenerator::setCarver). Thread-safe (nothing here is changed).
    void carve(CarveMask& mask, int chunkX, int chunkZ) const;

    static constexpr int kHeight = 128;

private:
    struct Context;
    void tunnel(Context& c, std::int64_t tunnelSeed, double x, double y, double z, float thickness, float yaw, float pitch, int step, int distance, double yScale) const;
    void carveEllipsoid(Context& c, double x, double y, double z, double hr, double vr) const;

    std::int64_t seed_;
};

}  // namespace falcon::worldgen
