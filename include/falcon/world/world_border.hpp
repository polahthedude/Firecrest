#pragma once

#include "falcon/assets/nbt.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

// The world border (WorldBorder): a square round a centre that the player cannot walk out of, that hurts beyond its safe zone, and that can
// grow or shrink over time (/worldborder). The game's defaults: 59,999,968 blocks wide round 0, 0; 0.2 damage a block past 5 blocks out;
// a warning at 5 blocks or 15 seconds.
struct WorldBorder {
    double centerX = 0.0, centerZ = 0.0;
    double fromSize = 59999968.0, toSize = 59999968.0;
    long long lerpTotal = 0, lerpLeft = 0;  // ticks of a moving border (0: still)
    double damagePerBlock = 0.2, safeZone = 5.0;
    int warningBlocks = 5, warningTime = 15;

    static constexpr double kMaxSize = 59999968.0;

    [[nodiscard]] double size() const {
        if (lerpLeft <= 0 || lerpTotal <= 0) return toSize;
        const double t = 1.0 - static_cast<double>(lerpLeft) / static_cast<double>(lerpTotal);
        return fromSize + (toSize - fromSize) * t;
    }
    [[nodiscard]] double minX() const { return std::clamp(centerX - size() / 2.0, -kMaxSize / 2.0, kMaxSize / 2.0); }
    [[nodiscard]] double maxX() const { return std::clamp(centerX + size() / 2.0, -kMaxSize / 2.0, kMaxSize / 2.0); }
    [[nodiscard]] double minZ() const { return std::clamp(centerZ - size() / 2.0, -kMaxSize / 2.0, kMaxSize / 2.0); }
    [[nodiscard]] double maxZ() const { return std::clamp(centerZ + size() / 2.0, -kMaxSize / 2.0, kMaxSize / 2.0); }
    [[nodiscard]] bool inside(double x, double z) const { return x >= minX() && x < maxX() && z >= minZ() && z < maxZ(); }
    // WorldBorder.getDistanceToBorder: how far inside (negative: outside) a point is.
    [[nodiscard]] double distanceInside(double x, double z) const { return std::min(std::min(x - minX(), maxX() - x), std::min(z - minZ(), maxZ() - z)); }

    void setSize(double size, long long ticks) {
        fromSize = this->size();
        toSize = std::clamp(size, 1.0, kMaxSize);
        lerpTotal = lerpLeft = ticks;
    }
    void tick() {
        if (lerpLeft > 0 && --lerpLeft == 0) fromSize = toSize;
    }

    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& t);
};

// Level.getWorldBorderAdjustedRespawnData: the world spawn at (x, z) gives way to the border's centre when its block is outside the border.
[[nodiscard]] inline bool spawnGivesWay(const WorldBorder& b, double x, double z) { return !b.inside(std::floor(x), std::floor(z)); }

}  // namespace falcon
