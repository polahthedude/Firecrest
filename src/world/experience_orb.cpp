#include "falcon/world/experience_orb.hpp"
#include "falcon/util/floor.hpp"

#include "falcon/world/player.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

int blockFloor(double v) { return falcon::floorToInt(v); }

constexpr double kEyeHeight = ExperienceOrb::kSize * 0.85;  // (an entity's default eye height)
constexpr int kSizes[] = {2477, 1237, 617, 307, 149, 73, 37, 17, 7, 3};

}  // namespace

int ExperienceOrbs::orbValue(int amount) {
    for (const int size : kSizes) {
        if (amount >= size) return size;
    }
    return 1;
}

int ExperienceOrb::icon() const {
    for (int i = 0; i < 10; ++i) {
        if (value >= kSizes[i]) return 10 - i;
    }
    return 0;
}

void ExperienceOrbs::award(double x, double y, double z, int amount) {
    while (amount > 0) {
        const int value = orbValue(amount);
        amount -= value;
        // tryMergeExisting: an orb of the same value in the block-sized box round the point, picked by a random id class, takes it instead.
        const Aabb near{x - 0.5, y - 0.5, z - 0.5, x + 0.5, y + 0.5, z + 0.5};
        const int idClass = std::uniform_int_distribution<int>(0, 39)(rng_);
        const auto existing = std::find_if(orbs_.begin(), orbs_.end(), [&](const ExperienceOrb& o) {
            return o.count > 0 && o.value == value && (o.id - idClass) % 40 == 0 && o.box().intersects(near);
        });
        if (existing != orbs_.end()) {
            ++existing->count;
            existing->age = 0;
            continue;
        }
        ExperienceOrb& o = spawn(x, y, z, value);
        // (three draws, in this order)
        o.vx = (unit() * 0.2 - 0.1) * 2.0;
        o.vy = unit() * 0.2 * 2.0;
        o.vz = (unit() * 0.2 - 0.1) * 2.0;
    }
}

ExperienceOrb& ExperienceOrbs::spawn(double x, double y, double z, int value) {
    ExperienceOrb o;
    o.x = o.xo = x;
    o.y = o.yo = y;
    o.z = o.zo = z;
    o.value = value;
    o.id = nextId_++;
    orbs_.push_back(o);
    return orbs_.back();
}

NbtTag ExperienceOrbs::toNbt() const {
    const auto dbl = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Double;
        t.real = v;
        return t;
    };
    std::vector<NbtTag> list;
    for (const ExperienceOrb& o : orbs_) {
        NbtTag t = NbtTag::compound();
        t.put("Pos", NbtTag::ofList({dbl(o.x), dbl(o.y), dbl(o.z)})).put("Motion", NbtTag::ofList({dbl(o.vx), dbl(o.vy), dbl(o.vz)}));
        t.put("Value", NbtTag::ofInteger(NbtTag::Type::Short, o.value)).put("Count", NbtTag::ofInteger(NbtTag::Type::Int, o.count));
        t.put("Age", NbtTag::ofInteger(NbtTag::Type::Short, o.age));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void ExperienceOrbs::fromNbt(const NbtTag& list) {
    for (const NbtTag& t : list.items) {
        const NbtTag* pos = t.get("Pos");
        if (pos == nullptr || pos->items.size() != 3) continue;
        ExperienceOrb& o = spawn(pos->items[0].real, pos->items[1].real, pos->items[2].real, static_cast<int>(t.getInt("Value", 1)));
        if (const NbtTag* m = t.get("Motion"); m != nullptr && m->items.size() == 3) {
            o.vx = m->items[0].real;
            o.vy = m->items[1].real;
            o.vz = m->items[2].real;
        }
        o.count = std::max(1, static_cast<int>(t.getInt("Count", 1)));
        o.age = static_cast<int>(t.getInt("Age", 0));
    }
}

// ExperienceOrb.scanForMerges: like orbs within half a block, whose ids are a multiple of 40 apart, become this one.
void ExperienceOrbs::scanForMerges(ExperienceOrb& orb) {
    const Aabb b = orb.box();
    const Aabb near{b.minX - 0.5, b.minY - 0.5, b.minZ - 0.5, b.maxX + 0.5, b.maxY + 0.5, b.maxZ + 0.5};
    for (ExperienceOrb& other : orbs_) {
        if (&other == &orb || other.count <= 0 || other.value != orb.value || (other.id - orb.id) % 40 != 0 || !other.box().intersects(near)) continue;
        orb.count += other.count;
        orb.age = std::min(orb.age, other.age);
        other.count = 0;
    }
}

// ExperienceOrb.tick.
void ExperienceOrbs::tick(const Level& level, const std::optional<std::array<double, 3>>& first, double pullHeight,
                          const std::function<bool(int chunkX, int chunkZ)>& isChunkRendered, const std::optional<std::array<double, 3>>& second) {
    const BlockRegistry& registry = blockRegistry();
    for (ExperienceOrb& o : orbs_) {
        if (o.count <= 0) continue;
        if (isChunkRendered && !isChunkRendered(chunkOf(blockFloor(o.x)), chunkOf(blockFloor(o.z)))) {
            o.count = 0;
            continue;
        }
        ++o.tickCount;
        o.xo = o.x;
        o.yo = o.y;
        o.zo = o.z;
        if (registry.state(level.block(blockFloor(o.x), blockFloor(o.y + kEyeHeight), blockFloor(o.z))).has(kStateWater)) {  // setUnderwaterMovement
            o.vx *= 0.99;
            o.vy = std::min(o.vy + 5.0E-4, 0.06);
            o.vz *= 0.99;
        } else {
            o.vy -= 0.03;
        }
        // ponytail: lava burns an orb up at once (the game throws it up and its 5 health lasts two ticks of burning).
        if (registry.state(level.block(blockFloor(o.x), blockFloor(o.y), blockFloor(o.z))).has(kStateLava)) {
            o.count = 0;
            continue;
        }
        if (aabbCollides(level, o.box().deflated(1.0E-7))) {  // (the game pushes it to the nearest free space; here it is lifted out)
            o.y += 0.1;
            o.vy = 0.0;
        }
        if (o.tickCount % 20 == 1) scanForMerges(o);
        const auto far = [&o](const std::array<double, 3>& p) { return (p[0] - o.x) * (p[0] - o.x) + (p[1] - o.y) * (p[1] - o.y) + (p[2] - o.z) * (p[2] - o.z); };
        const auto& player = second && (!first || far(*second) < far(*first)) ? second : first;
        if (player) {
            const double ax = (*player)[0] - o.x, ay = (*player)[1] - o.y, az = (*player)[2] - o.z;
            if (ax * ax + ay * ay + az * az <= 64.0) {  // drawn in: the closer, the harder
                const double dx = ax / 8.0, dy = (ay + pullHeight) / 8.0, dz = az / 8.0;
                const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
                double pull = 1.0 - d;
                if (pull > 0.0 && d > 1.0E-4) {
                    pull *= pull;
                    o.vx += dx / d * pull * 0.1;
                    o.vy += dy / d * pull * 0.1;
                    o.vz += dz / d * pull * 0.1;
                }
            }
        }
        const auto actual = collideAabb(level, o.box(), o.vx, o.vy, o.vz);
        o.x += actual[0];
        o.y += actual[1];
        o.z += actual[2];
        if (std::abs(o.vx - actual[0]) > 1.0E-5) o.vx = 0.0;
        if (std::abs(o.vz - actual[2]) > 1.0E-5) o.vz = 0.0;
        const bool verticalHit = std::abs(o.vy - actual[1]) > 1.0E-5;
        o.onGround = verticalHit && o.vy < 0.0;
        if (verticalHit) o.vy = 0.0;
        double friction = 0.98;
        if (o.onGround) friction = static_cast<double>(registry.state(level.block(blockFloor(o.x), blockFloor(o.y - 0.500001), blockFloor(o.z))).friction()) * 0.98;
        o.vx *= friction;
        o.vy *= 0.98;
        o.vz *= friction;
        if (o.onGround) o.vy *= -0.9;
        if (++o.age >= ExperienceOrb::kLifetimeTicks || o.y < static_cast<double>(kMinY) - 64.0) o.count = 0;
    }
    std::erase_if(orbs_, [](const ExperienceOrb& o) { return o.count <= 0; });
}

}  // namespace falcon
