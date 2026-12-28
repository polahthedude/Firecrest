#pragma once

// What the parts of the player's physics share (player*.cpp): the game's Mth functions, the traits of blocks that movement looks at, the size of the body
// in each pose and the walk over the shapes a box may touch.
#include "falcon/world/player.hpp"

#include "falcon/world/block_position.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/worldgen/java_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace falcon {
namespace player_detail {

inline constexpr float kDegToRad = 0.017453292f;

inline int mthFloor(double v) {
    const int i = static_cast<int>(v);
    return v < static_cast<double>(i) ? i - 1 : i;
}
inline int mthCeil(double v) {
    const int i = static_cast<int>(v);
    return v > static_cast<double>(i) ? i + 1 : i;
}
inline bool mthEqual(double a, double b) { return std::abs(b - a) < 9.999999747378752E-6; }
inline double signum(double v) { return v > 0.0 ? 1.0 : v < 0.0 ? -1.0 : 0.0; }

using worldgen::mthCos;
using worldgen::mthSin;

// LivingEntity.computeModifiedFriction.
inline float computeModifiedFriction(float friction, float modifier) { return std::clamp(1.0f - (1.0f - friction) * modifier, 0.0f, 1.0f); }

// A block's special behaviour in movement, found by name once per registry (the game uses block tags and classes).
enum Trait : std::uint32_t {
    kClimbable = 1u << 0,
    kScaffolding = 1u << 1,
    kTrapdoor = 1u << 2,
    kLadder = 1u << 3,
    kCobweb = 1u << 4,
    kSweetBerry = 1u << 5,
    kPowderSnow = 1u << 6,
    kBubbleColumn = 1u << 7,
    kWaterBlock = 1u << 8,
    kHay = 1u << 9,
    kHoney = 1u << 10,
    kSlime = 1u << 11,
    kFence = 1u << 12,
    kWall = 1u << 13,
    kFenceGate = 1u << 14,
    kDripstone = 1u << 15,
};

inline bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

inline std::uint32_t traitsOf(const BlockRegistry& registry, Block b) {
    struct Cache {
        const BlockRegistry* registry = nullptr;
        std::size_t blocks = 0;
        std::vector<std::uint32_t> flags;
    };
    static Cache cache;
    if (cache.registry != &registry || cache.blocks != registry.blocks().size()) {
        cache.registry = &registry;
        cache.blocks = registry.blocks().size();
        cache.flags.assign(cache.blocks, 0);
        for (std::size_t i = 0; i < cache.blocks; ++i) {
            const std::string& n = registry.blocks()[i].name;
            std::uint32_t f = 0;
            if (n == "ladder" || n == "vine" || n == "scaffolding" || n == "weeping_vines" || n == "weeping_vines_plant" || n == "twisting_vines" ||
                n == "twisting_vines_plant" || n == "cave_vines" || n == "cave_vines_plant")
                f |= kClimbable;
            if (n == "scaffolding") f |= kScaffolding;
            if (endsWith(n, "_trapdoor")) f |= kTrapdoor;
            if (n == "ladder") f |= kLadder;
            if (n == "cobweb") f |= kCobweb;
            if (n == "sweet_berry_bush") f |= kSweetBerry;
            if (n == "powder_snow") f |= kPowderSnow;
            if (n == "bubble_column") f |= kBubbleColumn;
            if (n == "water") f |= kWaterBlock;
            if (n == "hay_block") f |= kHay;
            if (n == "honey_block") f |= kHoney;
            if (n == "slime_block") f |= kSlime;
            if (endsWith(n, "_fence")) f |= kFence;
            if (endsWith(n, "_wall")) f |= kWall;
            if (endsWith(n, "_fence_gate")) f |= kFenceGate;
            if (n == "pointed_dripstone" || n == "icicle") f |= kDripstone;  // (not sulfur spikes: they hurt no more than a floor)
            cache.flags[i] = f;
        }
    }
    return cache.flags[registry.state(b).block];
}

struct Dims {
    float width, height, eye;
};
inline Dims dimensionsOf(PlayerPose pose, double scale = 1.0) {
    if (scale != 1.0) {
        const Dims d = dimensionsOf(pose);
        const float by = static_cast<float>(scale);
        return {d.width * by, d.height * by, d.eye * by};
    }
    switch (pose) {
        case PlayerPose::Crouching: return {0.6f, 1.5f, 1.27f};
        case PlayerPose::Swimming:
        case PlayerPose::FallFlying: return {0.6f, 0.6f, 0.4f};
        case PlayerPose::Standing: break;
    }
    return {0.6f, 1.8f, 1.62f};
}

// EntityDimensions.makeBoundingBox: half the (float) width either side, the (float) height up.
inline Aabb makeBox(double px, double py, double pz, const Dims& d) {
    const double half = static_cast<double>(d.width / 2.0f);
    return {px - half, py, pz - half, px + half, py + static_cast<double>(d.height), pz + half};
}

// FluidState.getHeight of the fluid in a block (water or lava): a full block when the same fluid is above it, else its own height (a source is 8/9).
inline float fluidHeightAt(const Level& level, const BlockRegistry& registry, int bx, int by, int bz, const StateInfo& s, bool lava) {
    const StateInfo& above = registry.state(level.block(bx, by + 1, bz));
    if (lava ? above.has(kStateLava) : above.has(kStateWater)) return 1.0f;
    const int level8 = s.fluidLevel;
    const int amount = level8 == 0 || level8 >= 8 ? 8 : 8 - level8;
    return static_cast<float>(amount) / 9.0f;
}

// Every block shape the box may touch (BlockCollisions): the box grown by a block on every side, but the outer shell
// only counts for shapes that stick out of their block (fences). A chunk that is not loaded is a solid cube, so
// nobody falls through the world while it is arriving. `fn` returns true to stop; the result says whether it did.
template <typename Collider, typename Fn>
inline bool forEachCollider(const Level& level, const Aabb& box, Fn&& fn) {
    const CollisionShapes& shapes = collisionShapes();
    const std::vector<MovingCollider>& moving = movingColliders(level);
    const int x0 = mthFloor(box.minX - 1.0E-7) - 1;
    const int y0 = mthFloor(box.minY - 1.0E-7) - 1;
    const int z0 = mthFloor(box.minZ - 1.0E-7) - 1;
    const int x1 = mthFloor(box.maxX + 1.0E-7) + 1;
    const int y1 = mthFloor(box.maxY + 1.0E-7) + 1;
    const int z1 = mthFloor(box.maxZ + 1.0E-7) + 1;
    for (int bz = z0; bz <= z1; ++bz) {
        const Chunk* const whole = moving.empty() && x0 >> 4 == x1 >> 4 ? level.chunk({x0 >> 4, bz >> 4}) : nullptr;
        for (int by = y0; by <= y1; ++by) {
            // (nothing to look at in a row in a section of air, nor in the outer shell where no block's shape sticks out of it: most of the cells)
            int first = x0, last = x1;
            if (whole != nullptr) {
                if (by < kMinY || by >= kMaxY) continue;
                const SectionData* const section = whole->sections[static_cast<std::size_t>(sectionOf(by))].get();
                if (section == nullptr) continue;
                if (!shapes.anyLarge(*section)) {
                    if (by == y0 || by == y1 || bz == z0 || bz == z1) continue;
                    ++first, --last;
                }
            }
            for (int bx = first; bx <= last; ++bx) {
                const int type = (bx == x0 || bx == x1 ? 1 : 0) + (by == y0 || by == y1 ? 1 : 0) + (bz == z0 || bz == z1 ? 1 : 0);
                if (type >= 2) continue;
                const Block block = level.block(bx, by, bz);
                if (moving.empty() && (shapes.isEmpty(block) ? type != 0 || by < kMinY || by >= kMaxY || level.isLoaded(bx, bz) : type == 1 && !shapes.isLarge(block))) continue;
                VoxelShape shape = shapes.shape(block);
                if (const double most = shape.maxOffset(); most > 0.0) {
                    const std::array<double, 2> off = blockOffset(bx, bz);
                    shape = shape.shifted(std::clamp(off[0], -most, most), 0.0, std::clamp(off[1], -most, most));
                }
                if (shape.empty() && !moving.empty()) {  // (a block sliding: its own shape where it has got to)
                    for (const MovingCollider& m : moving) {
                        if (m.pos[0] == bx && m.pos[1] == by && m.pos[2] == bz) shape = shapes.shape(m.block).shifted(m.shift[0], m.shift[1], m.shift[2]);
                    }
                }
                if (shape.empty()) {
                    if (type != 0 || by < kMinY || by >= kMaxY || level.isLoaded(bx, bz)) continue;
                    shape = shapes.unitCube();
                } else if (type == 1 && !shape.isLarge()) {
                    continue;
                }
                if (shape.isUnitCube()) {
                    if (!box.intersects({static_cast<double>(bx), static_cast<double>(by), static_cast<double>(bz), static_cast<double>(bx) + 1.0,
                                         static_cast<double>(by) + 1.0, static_cast<double>(bz) + 1.0}))
                        continue;
                } else if (!shape.intersects(box, bx, by, bz)) {
                    continue;
                }
                if (fn(Collider{shape, bx, by, bz})) return true;
            }
        }
    }
    return false;
}

}  // namespace player_detail
using namespace player_detail;
}  // namespace falcon
