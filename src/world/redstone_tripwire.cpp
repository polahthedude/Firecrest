// Tripwire (TripWireHookBlock.calculateState, TripWireBlock.checkPressed): two hooks facing each other up to 41 blocks apart with string
// between them are attached; something in the string powers both hooks (strongly into the block each hangs on).
#include "falcon/world/redstone.hpp"

#include <array>

namespace falcon {
namespace {

constexpr int kDx[6] = {1, -1, 0, 0, 0, 0}, kDz[6] = {0, 0, 0, 0, 1, -1};  // E, W, U, D, S, N
constexpr int kHorizontal[4] = {5, 0, 4, 1};                                // north, east, south, west
int opp(int face) { return face ^ 1; }

}  // namespace

// TripWireHookBlock.calculateState: look along the hook for its partner; the string between decides attached and powered, and both hooks
// and the string are set to match.
// `from`: how far off along it a string changed, now `wire` (TripWireBlock.updateSource); the hook then looks again in 10 ticks.
void Redstone::updateHook(int x, int y, int z, Block hook, int from, Block wire) {
    const int facing = faceOf(hook);
    if (facing < 0) return;
    const bool wasAttached = isTrue(hook, "attached"), wasPowered = isTrue(hook, "powered");
    bool attached = true, powered = false;
    int partner = 0;
    std::array<Block, 42> wires{};
    std::array<bool, 42> isWire{};
    for (int j = 1; j < 42; ++j) {
        const int px = x + kDx[facing] * j, pz = z + kDz[facing] * j;
        const Block s = j == from ? wire : block(px, y, pz);
        if (kindOf(s) == kHook) {
            if (faceOf(s) == opp(facing)) partner = j;
            break;
        }
        if (kindOf(s) != kTripwire) {
            attached = false;
            continue;
        }
        isWire[static_cast<std::size_t>(j)] = true;
        wires[static_cast<std::size_t>(j)] = s;
        powered = powered || (!isTrue(s, "disarmed") && isTrue(s, "powered"));
        if (j == from) {
            schedule(x, y, z, 10);
            attached = attached && !isTrue(s, "disarmed");
        }
    }
    attached = attached && partner > 1;
    powered = powered && attached;
    const auto shaped = [&](Block b, int face) {
        return registry_.with(registry_.with(registry_.with(b, "attached", attached ? "true" : "false"), "powered", powered ? "true" : "false"), "facing",
                              face == 5 ? "north" : face == 4 ? "south" : face == 0 ? "east" : "west");
    };
    if (partner > 0) {
        const int ox = x + kDx[facing] * partner, oz = z + kDz[facing] * partner;
        const Block other = block(ox, y, oz);
        if (isTrue(other, "attached") != attached || isTrue(other, "powered") != powered) host_.setBlock(ox, y, oz, shaped(other, opp(facing)));
    }
    // TripWireHookBlock.emitState: the sounds of a hook that changes
    if (attached && !wasAttached) snd("block.tripwire.attach", 0.4f, 0.7f, x, y, z);
    else if (!attached && wasAttached) snd("block.tripwire.detach", 0.4f, 1.2f, x, y, z);
    if (powered && !wasPowered) snd("block.tripwire.click_on", 0.4f, 0.6f, x, y, z);
    else if (!powered && wasPowered) snd("block.tripwire.click_off", 0.4f, 0.5f, x, y, z);
    if (wasAttached != attached || wasPowered != powered) host_.setBlock(x, y, z, shaped(hook, facing));
    if (wasAttached != attached) {
        for (int k = 1; k < partner; ++k) {
            if (!isWire[static_cast<std::size_t>(k)]) continue;
            const Block w = wires[static_cast<std::size_t>(k)];
            host_.setBlock(x + kDx[facing] * k, y, z + kDz[facing] * k, registry_.with(w, "attached", attached ? "true" : "false"));
        }
    }
}

// TripWireBlock.updateSource: each hook within 42 that faces back along the line looks at it again.
void Redstone::tellHooks(int x, int y, int z, Block wire) {
    for (const int d : kHorizontal) {
        for (int j = 1; j < 42; ++j) {
            const int hx = x + kDx[d] * j, hz = z + kDz[d] * j;
            const Block s = block(hx, y, hz);
            if (kindOf(s) == kHook) {
                if (faceOf(s) == opp(d)) updateHook(hx, y, hz, s, j, wire);
                break;
            }
            if (kindOf(s) != kTripwire) break;
        }
    }
}

// TripWireHookBlock.affectNeighborsAfterRemoval: the other hook and the string between let go.
void Redstone::hookGone(int x, int y, int z, Block hook) {
    const int f = faceOf(hook);
    if (f < 0 || !isTrue(hook, "attached")) return;
    for (int j = 1; j < 42; ++j) {
        const int px = x + kDx[f] * j, pz = z + kDz[f] * j;
        const Block s = block(px, y, pz);
        if (kindOf(s) != kHook && kindOf(s) != kTripwire) continue;
        if (kindOf(s) == kTripwire || faceOf(s) == opp(f)) {
            const Block off = registry_.with(s, "attached", "false");
            host_.setBlock(px, y, pz, kindOf(s) == kHook ? registry_.with(off, "powered", "false") : off);
        }
        if (kindOf(s) == kHook) break;
    }
}

// TripWireBlock.checkPressed: anything in the string presses it; the hooks along its line are told.
void Redstone::wireCheck(int x, int y, int z) {
    const Block b = block(x, y, z);
    const bool attached = isTrue(b, "attached");
    const Aabb box{static_cast<double>(x), y + (attached ? 0.0625 : 0.0), static_cast<double>(z), x + 1.0, y + (attached ? 0.15625 : 0.5), z + 1.0};
    const bool inside = touching(box, false) > 0;
    if (inside != isTrue(b, "powered")) {
        const Block next = registry_.with(b, "powered", inside ? "true" : "false");
        host_.setBlock(x, y, z, next);
        tellHooks(x, y, z, next);
    }
    if (inside) schedule(x, y, z, 10);
}

}  // namespace falcon
