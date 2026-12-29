#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_stack.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace falcon {

// An item lying in the world (the game's ItemEntity): a stack in a 0.25 box that falls, slides and settles, can be picked up by the player after a
// short delay, joins a neighbouring stack of the same item, and is gone after five minutes. Positions are doubles, velocities blocks per tick.
struct ItemEntity {
    static constexpr double kSize = 0.25;
    static constexpr int kLifetimeTicks = 6000;
    static constexpr int kNeverPickUp = 32767;

    ItemStack stack;
    double x = 0.0, y = 0.0, z = 0.0;  // the middle of the bottom of the box
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;  // where it was a tick ago, for drawing between ticks
    int age = 0;
    int pickupDelay = 10;  // ticks until the player may take it (a dropped block 10, a thrown item 40)
    int id = 0;
    int health = 5;        // ItemEntity.health: fire, a cactus and lava take it
    int burn = 0;          // ticks it still burns
    int portalWait = 0;    // Entity.portalCooldown: ticks before a portal takes it (again)
    std::vector<std::string> tags;  // (/tag)
    int thrower = 0;       // ItemEntity.thrower: the mob that let go of it, -1 the player, 0 nobody (not saved)
    bool onGround = false;
    float bobOffset = 0.0f;  // radians: where in its bobbing and spinning this item starts
    float yaw = 0.0f;  // degrees: the way it faces, random when it appears (ItemEntity's constructor)
    // Not an item but a Marker: a place data packs remember, never seen nor touched, with this data. (The session keeps those apart, so nothing else meets one.)
    std::shared_ptr<NbtTag> marker;
    float pitch = 0.0f;  // (a marker's)
    float grown = 1.0f;        // drawn this big (an ominous item spawner's grows into being)
    float thrownScale = 0.0f;  // above 0: not an item lying about but a thrown one (ThrownItemRenderer: this size, facing the camera, still)

    [[nodiscard]] bool gone() const { return stack.isEmpty() && !marker; }
    [[nodiscard]] Aabb box() const { return {x - kSize / 2.0, y, z - kSize / 2.0, x + kSize / 2.0, y + kSize, z + kSize / 2.0}; }
};

class ItemEntities {
public:
    // Puts an item in the world. `bobOffset` is a random angle in radians (the caller owns the random numbers).
    ItemEntity& spawn(ItemStack stack, double x, double y, double z, double vx, double vy, double vz, int pickupDelay, float bobOffset);
    void add(ItemEntity item) { item.id = nextId_++, items_.push_back(std::move(item)); }  // (one that was kept: its number was another run's)
    // One game tick for every item: gravity, water and lava, the move and its friction, merging, ageing, despawning.
    void tick(const Level& level, const std::function<bool(int chunkX, int chunkZ)>& isChunkRendered = nullptr);
    [[nodiscard]] std::vector<ItemEntity>& items() { return items_; }
    [[nodiscard]] const std::vector<ItemEntity>& items() const { return items_; }
    void clear() { items_.clear(); }
    std::function<void(const ItemEntity&)> landed;  // one came down on the ground (a sculk sensor hears it)

    // How many copies of an item the game draws for a stack of `count` (ItemEntity.getRenderedAmount).
    [[nodiscard]] static int renderedAmount(int count) { return count <= 1 ? 1 : count <= 16 ? 2 : count <= 32 ? 3 : count <= 48 ? 4 : 5; }

private:
    bool harmed(const Level& level, ItemEntity& item);
    void mergeWithNeighbours(ItemEntity& item);
    std::vector<ItemEntity> items_;
    int nextId_ = 1;
    std::uint32_t yawSeed_ = 0x2545F491u;  // (the yaw's own little generator: the caller's random numbers are for the bob)
    long long tickCount_ = 0;
};

}  // namespace falcon
