#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/util/random_seed.hpp"

#include <array>
#include <functional>
#include <optional>
#include <random>
#include <vector>

namespace falcon {

// An experience orb (the game's ExperienceOrb): a 0.5 box worth `value` points (`count` orbs of that value merged into one) that falls,
// is drawn to a player within 8 blocks, bounces a little on the ground and is gone after five minutes.
struct ExperienceOrb {
    static constexpr double kSize = 0.5;
    static constexpr int kLifetimeTicks = 6000;

    double x = 0.0, y = 0.0, z = 0.0;  // the middle of the bottom of the box
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    int value = 1;
    int count = 1;
    int age = 0;
    int tickCount = 0;  // for the colour cycle and the merge scan
    int id = 0;
    bool onGround = false;

    [[nodiscard]] Aabb box() const { return {x - kSize / 2.0, y, z - kSize / 2.0, x + kSize / 2.0, y + kSize, z + kSize / 2.0}; }
    // ExperienceOrb.getIcon: which of the 16 pictures in entity/experience/experience_orb.png (0..10, bigger orbs for more points).
    [[nodiscard]] int icon() const;
};

class ExperienceOrbs {
public:
    // ExperienceOrb.award: `amount` points at x, y, z, split into orbs of the game's sizes; each joins a like orb there when one may take it.
    void award(double x, double y, double z, int amount);
    // One orb at rest (what /summon makes).
    ExperienceOrb& spawn(double x, double y, double z, int value);
    // One game tick. `player` is where the player's feet are (none for a spectator); orbs within 8 blocks fly to `pullHeight` above them
    // (half the eye height).
    void tick(const Level& level, const std::optional<std::array<double, 3>>& player, double pullHeight,
              const std::function<bool(int chunkX, int chunkZ)>& isChunkRendered = nullptr,
              const std::optional<std::array<double, 3>>& second = std::nullopt);  // (splitscreen's other player: an orb goes to the nearer)
    [[nodiscard]] std::vector<ExperienceOrb>& orbs() { return orbs_; }
    [[nodiscard]] const std::vector<ExperienceOrb>& orbs() const { return orbs_; }
    void clear() { orbs_.clear(); }
    // ExperienceOrb.addAdditionalSaveData: each orb's place, motion, Value, Count and Age (a list).
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& list);

    // ExperienceOrb.getExperienceValue: the biggest orb size that fits in `amount`.
    [[nodiscard]] static int orbValue(int amount);

private:
    [[nodiscard]] double unit() { return std::uniform_real_distribution<double>(0.0, 1.0)(rng_); }
    void scanForMerges(ExperienceOrb& orb);
    std::vector<ExperienceOrb> orbs_;
    std::mt19937 rng_{static_cast<std::mt19937::result_type>(randomSeed())};
    int nextId_ = 1;
};

}  // namespace falcon
