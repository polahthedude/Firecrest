#include "falcon/worldgen/nether_carver.hpp"

#include "falcon/worldgen/java_math.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace falcon::worldgen {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kMaxY = NetherCarver::kHeight - 1;
constexpr int kTunnelRange = (4 * 2 - 1) * 16;  // CaveWorldCarver: the longest tunnel, 112 blocks
constexpr float kProbability = 0.2f;            // nether_cave.json
constexpr double kFloorLevel = -0.7;            // floor_level: below this part of its height a cave is not cut
constexpr double kStartVerticalRadius = 5.0;    // start_vertical_radius_multiplier: the first tunnel of a cave is five times as high as it is wide
constexpr double kRoomVerticalRadius = 0.5;     // room_vertical_radius_multiplier

// WorldgenRandom.setLargeFeatureSeed.
void setLargeFeatureSeed(LegacyRandomSource& random, std::int64_t seed, int chunkX, int chunkZ) {
    random.setSeed(seed);
    const std::uint64_t a = static_cast<std::uint64_t>(random.nextLong());
    const std::uint64_t b = static_cast<std::uint64_t>(random.nextLong());
    random.setSeed(static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>(chunkX)) * a ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(chunkZ)) * b ^
                                              static_cast<std::uint64_t>(seed)));
}

// (a - b) * c * scale, the draws in the order Java makes them.
float wobble(RandomSource& r, float scale) {
    const float a = r.nextFloat();
    const float b = r.nextFloat();
    const float c = r.nextFloat();
    return (a - b) * c * scale;
}

}  // namespace

struct NetherCarver::Context {
    CarveMask& mask;
    int minX, minZ;  // the chunk's corner
};

// WorldCarver.carveEllipsoid, with the game's cave skip (the lower part of the ellipsoid, under floor_level, is left) marking each cell it keeps.
void NetherCarver::carveEllipsoid(Context& c, double x, double y, double z, double hr, double vr) const {
    const int midX = c.minX + 8, midZ = c.minZ + 8;
    if (std::abs(x - midX) > 16.0 + hr * 2.0 || std::abs(z - midZ) > 16.0 + hr * 2.0) return;
    const int x0 = std::max(javaFloor(x - hr) - c.minX - 1, 0), x1 = std::min(javaFloor(x + hr) - c.minX, 15);
    const int y0 = std::max(javaFloor(y - vr) - 1, 1), y1 = std::min(javaFloor(y + vr) + 1, kMaxY - 7);  // (from one above the bottom, exclusive, to 7 below the top)
    const int z0 = std::max(javaFloor(z - hr) - c.minZ - 1, 0), z1 = std::min(javaFloor(z + hr) - c.minZ, 15);
    if (y1 <= y0) return;
    std::array<double, kMaxY + 1> heights;  // (one for every column: a division is 31 cycles on the Wii)
    for (int wy = y1; wy > y0; --wy) heights[static_cast<std::size_t>(wy)] = (wy - 0.5 - y) / vr;
    for (int lx = x0; lx <= x1; ++lx) {
        const double dx = (c.minX + lx + 0.5 - x) / hr;
        for (int lz = z0; lz <= z1; ++lz) {
            const double dz = (c.minZ + lz + 0.5 - z) / hr;
            if (dx * dx + dz * dz >= 1.0) continue;
            for (int wy = y1; wy > y0; --wy) {
                const double dy = heights[static_cast<std::size_t>(wy)];
                if (dy <= kFloorLevel) break;  // (the lower ones are too)
                if (dx * dx + dy * dy + dz * dz >= 1.0) continue;  // (shouldSkip)
                c.mask.set(lx, wy, lz);
            }
        }
    }
}

// CaveWorldCarver.createTunnel: a random walk that carves an ellipsoid at most steps (a quarter of the steps are skipped), and may split in two once into round branches.
void NetherCarver::tunnel(Context& c, std::int64_t tunnelSeed, double x, double y, double z, float thickness, float yaw, float pitch, int step, int distance, double yScale) const {
    LegacyRandomSource r(tunnelSeed);
    const int splitAt = r.nextInt(distance / 2) + distance / 4;
    const bool steep = r.nextInt(6) == 0;
    float f = 0.0f, g = 0.0f;
    const int midX = c.minX + 8, midZ = c.minZ + 8;
    for (int j = step; j < distance; ++j) {
        const double d = 1.5 + static_cast<double>(mthSin(static_cast<float>(j) * kPi / static_cast<float>(distance)) * thickness);
        const double e = d * yScale;
        const float h = mthCos(pitch);
        x += static_cast<double>(mthCos(yaw) * h);
        y += static_cast<double>(mthSin(pitch));
        z += static_cast<double>(mthSin(yaw) * h);
        pitch *= steep ? 0.92f : 0.7f;
        pitch += g * 0.1f;
        yaw += f * 0.1f;
        g *= 0.9f;
        f *= 0.75f;
        g += wobble(r, 2.0f);
        f += wobble(r, 4.0f);
        if (j == splitAt && thickness > 1.0f) {
            // The branches have generators of their own: both are drawn first, then walked (round: the y scale of a branch is 1).
            const std::int64_t seedA = r.nextLong();
            const float thicknessA = r.nextFloat() * 0.5f + 0.5f;
            const std::int64_t seedB = r.nextLong();
            const float thicknessB = r.nextFloat() * 0.5f + 0.5f;
            tunnel(c, seedA, x, y, z, thicknessA, yaw - kPi / 2.0f, pitch / 3.0f, j, distance, 1.0);
            tunnel(c, seedB, x, y, z, thicknessB, yaw + kPi / 2.0f, pitch / 3.0f, j, distance, 1.0);
            return;
        }
        if (r.nextInt(4) == 0) continue;
        // WorldCarver.canReach: a tunnel that can no longer come near this chunk ends here.
        const double dx = midX - x, dz = midZ - z;
        const double left = distance - j;
        const double reach = thickness + 2.0f + 16.0f;
        if (dx * dx + dz * dz - left * left > reach * reach) return;
        carveEllipsoid(c, x, y, z, d, e);  // (horizontal_radius_multiplier and vertical_radius_multiplier are 1)
    }
}

void NetherCarver::carve(CarveMask& mask, int chunkX, int chunkZ) const {
    Context c{mask, chunkX * 16, chunkZ * 16};
    LegacyRandomSource random(0);
    for (int dz = -8; dz <= 8; ++dz) {  // the carvers of every chunk within eight, as the game replays them
        for (int dx = -8; dx <= 8; ++dx) {
            const int sourceX = chunkX + dx, sourceZ = chunkZ + dz;
            setLargeFeatureSeed(random, seed_, sourceX, sourceZ);  // (the biome's first carver: index 0)
            if (!(random.nextFloat() <= kProbability)) continue;
            // count: very_biased_to_bottom 0..9 = nextInt(nextInt(nextInt(10) + 1) + 1)
            const int count = random.nextInt(random.nextInt(random.nextInt(10) + 1) + 1);
            for (int k = 0; k < count; ++k) {
                const double x = sourceX * 16 + random.nextInt(16);
                const double y = static_cast<double>(random.nextInt(126 - 0 + 1));  // y: uniform from 0 to 1 below the top
                const double z = sourceZ * 16 + random.nextInt(16);
                int tunnels = 1;
                if (random.nextInt(4) == 0) {  // a round room first, then a few more tunnels
                    const float roomRadius = 1.0f + random.nextFloat() * 6.0f;
                    const double d = 1.5 + static_cast<double>(mthSin(1.5707963705062866f) * roomRadius);
                    carveEllipsoid(c, x + 1.0, y, z, d, d * kRoomVerticalRadius);
                    tunnels += random.nextInt(4);
                }
                for (int p = 0; p < tunnels; ++p) {
                    const float yaw = random.nextFloat() * (kPi * 2.0f);
                    const float pitch = (random.nextFloat() - 0.5f) / 4.0f;
                    // thickness: trapezoid(0, 6, plateau 2) = a roll of 4 and a roll of 2 (no weird bias in the Nether)
                    const float t1 = random.nextFloat() * 4.0f;
                    const float thickness = t1 + random.nextFloat() * 2.0f;
                    const int distance = kTunnelRange - random.nextInt(kTunnelRange / 4);
                    const std::int64_t tunnelSeed = random.nextLong();
                    tunnel(c, tunnelSeed, x, y, z, thickness, yaw, pitch, 0, distance, kStartVerticalRadius);
                }
            }
        }
    }
}

}  // namespace falcon::worldgen
