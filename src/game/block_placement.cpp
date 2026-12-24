#include "falcon/game/block_placement.hpp"

#include "falcon/world/block_render.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <optional>
#include <string>

namespace falcon {

namespace {

constexpr const char* kFaceName[6] = {"east", "west", "up", "down", "south", "north"};  // by Face: the side of a block

bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

bool hasProperty(const BlockType& type, const char* name) {
    return std::any_of(type.properties.begin(), type.properties.end(), [&](const BlockProperty& p) { return p.name == name; });
}

bool hasValue(const BlockType& type, const char* property, const char* value) {
    for (const BlockProperty& p : type.properties) {
        if (p.name == property) return std::find(p.values.begin(), p.values.end(), value) != p.values.end();
    }
    return false;
}

// Direction.fromYRot: 0 degrees looks south (+Z), 90 west, 180 north, 270 east.
int horizontalFace(float yaw) {
    const int quadrant = static_cast<int>(std::floor(yaw / 90.0f + 0.5f)) & 3;
    static constexpr int kByQuadrant[4] = {kSouth, kWest, kNorth, kEast};
    return kByQuadrant[quadrant];
}

int opposite(int face) { return face ^ 1; }  // east/west, up/down, south/north are pairs

// Direction.getNearestLookingDirection: the way the player looks, up and down included (the axis the look goes along most).
int lookingFace(float yaw, float pitch) {
    constexpr double kRad = 3.14159265358979 / 180.0;
    const double flat = std::cos(pitch * kRad), side = std::max(std::abs(std::sin(yaw * kRad)), std::abs(std::cos(yaw * kRad))) * flat;
    if (std::abs(std::sin(pitch * kRad)) > side) return pitch > 0.0f ? kDown : kUp;  // (positive pitch looks down)
    return horizontalFace(yaw);
}

int clockwise(int face) {  // Direction.getClockWise (about Y)
    switch (face) {
        case kNorth: return kEast;
        case kEast: return kSouth;
        case kSouth: return kWest;
        default: return kNorth;
    }
}

}  // namespace

Block blockStateForPlacement(const PlacementContext& context) {
    const BlockRegistry& registry = context.registry;
    const BlockType& type = registry.type(context.blockIndex);
    const std::string& name = type.name;
    Block state = registry.defaultState(context.blockIndex);
    const int clicked = context.hit.face;
    const bool sideClicked = clicked != kUp && clicked != kDown;
    const double cursorY = context.cursor[1];
    const int player = horizontalFace(context.yaw);
    const auto set = [&](const char* property, const char* value) { state = registry.with(state, property, value); };

    // StandingAndWallBlockItem: a torch used on the side of a block hangs there as the wall torch (facing away from the wall); on top of one it stands.
    const bool torch = endsWith(name, "torch") && name.find("wall_") == std::string::npos;
    if (torch && sideClicked) {
        // torch -> wall_torch, soul_torch -> soul_wall_torch, redstone_torch -> redstone_wall_torch
        const std::string wall = name.substr(0, name.size() - 5) + "wall_torch";
        if (const auto block = registry.findBlock(wall)) return registry.with(registry.defaultState(static_cast<int>(*block)), "facing", kFaceName[clicked]);
    }

    if (endsWith(name, "_coral_fan") && sideClicked) {
        if (const auto block = registry.findBlock(name.substr(0, name.size() - 3) + "wall_fan")) return registry.with(registry.defaultState(static_cast<int>(*block)), "facing", kFaceName[clicked]);
    }

    // StandingAndWallBlockItem for signs, banners, heads: on a side it is the wall block facing out; on top it turns to the player in
    // sixteenths (RotationSegment.convertToSegment: a sign's and a banner's back to the player, + 180; a head's as it is).
    if (hasProperty(type, "rotation")) {
        const bool hanging = endsWith(name, "_hanging_sign");
        if (sideClicked && !hanging) {
            std::string wall;
            for (const char* tail : {"_sign", "_banner", "_head", "_skull"}) {
                if (endsWith(name, tail)) wall = name.substr(0, name.size() - std::strlen(tail)) + "_wall" + tail;
            }
            if (const auto block = wall.empty() ? std::nullopt : registry.findBlock(wall)) {
                return registry.with(registry.defaultState(static_cast<int>(*block)), "facing", kFaceName[clicked]);
            }
        }
        if (hanging && sideClicked) {
            if (const auto block = registry.findBlock(name.substr(0, name.size() - 13) + "_wall_hanging_sign")) {
                return registry.with(registry.defaultState(static_cast<int>(*block)), "facing", kFaceName[player]);
            }
        }
        const bool head = endsWith(name, "_head") || endsWith(name, "_skull");
        const double yaw = static_cast<double>(context.yaw) + (head ? 0.0 : 180.0);
        set("rotation", std::to_string(static_cast<int>(std::floor(yaw / 22.5 + 0.5)) & 15).c_str());
        return state;
    }
    if (hasProperty(type, "axis") && !endsWith(name, "portal")) {  // logs, pillars, chains, hay: along the face that was clicked
        set("axis", clicked == kEast || clicked == kWest ? "x" : clicked == kUp || clicked == kDown ? "y" : "z");
        return state;
    }
    if (endsWith(name, "_stairs")) {  // StairBlock: faces the player, upside down from the lower half of a side or from underneath
        set("facing", kFaceName[player]);
        set("half", clicked == kDown || (sideClicked && cursorY > 0.5) ? "top" : "bottom");
        return state;
    }
    if (endsWith(name, "_slab") && hasProperty(type, "type")) {  // SlabBlock: the half of the block that was clicked
        set("type", clicked == kDown || (sideClicked && cursorY > 0.5) ? "top" : "bottom");
        return state;
    }
    if (endsWith(name, "_trapdoor")) {  // TrapDoorBlock
        if (sideClicked) {
            set("facing", kFaceName[clicked]);
            set("half", cursorY > 0.5 ? "top" : "bottom");
        } else {
            set("facing", kFaceName[opposite(player)]);
            set("half", clicked == kUp ? "bottom" : "top");
        }
        return state;
    }
    if (endsWith(name, "_door") && hasProperty(type, "hinge")) {  // DoorBlock: faces the player; the hinge is on the side the cursor is nearer to,
        // unless one side has a door (they make a pair) or more wall than the other (DoorBlock.getHinge)
        set("facing", kFaceName[player]);
        set("half", "lower");
        const double along = (player == kNorth || player == kSouth) ? context.cursor[0] : context.cursor[2];
        const bool leftIsLow = player == kNorth || player == kEast;  // (the player's left is the low end of the cross axis)
        bool left = along == 0.5 || (along < 0.5) == leftIsLow;
        if (context.at) {
            const auto beside = [&](int face, int up) {
                return context.at(context.place[0] + (face == kEast ? 1 : face == kWest ? -1 : 0), context.place[1] + up, context.place[2] + (face == kSouth ? 1 : face == kNorth ? -1 : 0));
            };
            const int onRight = clockwise(player), onLeft = opposite(onRight);
            const auto full = [&](int face, int up) { return registry.state(beside(face, up)).has(kStateFullCollision) ? 1 : 0; };
            const auto door = [&](int face) {
                const Block b = beside(face, 0);
                return endsWith(registry.type(b).name, "_door") && registry.get(b, "half") == "lower";
            };
            const int balance = full(onRight, 0) + full(onRight, 1) - full(onLeft, 0) - full(onLeft, 1);
            const bool doorLeft = door(onLeft), doorRight = door(onRight);
            if ((doorLeft && !doorRight) || balance > 0) left = false;
            else if ((doorRight && !doorLeft) || balance < 0) left = true;
        }
        set("hinge", left ? "left" : "right");
        return state;
    }
    if (endsWith(name, "_bed")) {  // BedBlock.getStateForPlacement: the foot, facing the way the player looks (the head goes there)
        set("facing", kFaceName[player]);
        set("part", "foot");
        return state;
    }
    if (endsWith(name, "_fence_gate")) {
        set("facing", kFaceName[player]);
        return state;
    }
    if ((name == "lever" || name == "grindstone" || endsWith(name, "_button")) && hasProperty(type, "face")) {  // FaceAttachedHorizontalDirectionalBlock
        if (sideClicked) {
            set("face", "wall");
            set("facing", kFaceName[clicked]);
        } else {
            set("face", clicked == kUp ? "floor" : "ceiling");
            set("facing", kFaceName[player]);
        }
        return state;
    }
    if (name == "repeater" || name == "comparator") {  // facing the player: the input is on the player's side
        set("facing", kFaceName[opposite(player)]);
        return state;
    }
    if (name == "anvil" || name == "chipped_anvil" || name == "damaged_anvil") {
        set("facing", kFaceName[clockwise(player)]);
        return state;
    }
    if (name == "redstone_wire") {  // RedStoneWireBlock: a cross, which then joins what is round it
        for (const char* side : {"north", "east", "south", "west"}) set(side, "side");
        return state;
    }
    if (hasProperty(type, "shape") && endsWith(name, "rail")) {  // BaseRailBlock: along the way the player looks, then it joins the rails round it
        set("shape", player == kEast || player == kWest ? "east_west" : "north_south");
        return state;
    }
    if (name == "hopper") {  // HopperBlock: its spout into the block that was clicked
        set("facing", sideClicked ? kFaceName[opposite(clicked)] : "down");
        return state;
    }
    if (name == "observer") {  // ObserverBlock: it watches the way the player looks
        set("facing", kFaceName[lookingFace(context.yaw, context.pitch)]);
        return state;
    }
    if (hasProperty(type, "orientation")) {  // CrafterBlock (and the jigsaw): the front toward the player, its top up
        const int front = opposite(lookingFace(context.yaw, context.pitch));
        const int top = front == kDown ? opposite(player) : front == kUp ? player : kUp;
        set("orientation", (std::string(kFaceName[front]) + "_" + kFaceName[top]).c_str());
        return state;
    }
    if (name == "bell") {  // BellBlock (put on a wall with another behind it, it hangs between the two: BlockSupport's shape update says so)
        set("facing", kFaceName[sideClicked ? opposite(clicked) : player]);
        set("attachment", sideClicked ? "single_wall" : clicked == kDown ? "ceiling" : "floor");
        return state;
    }
    if (hasProperty(type, "vertical_direction")) {  // SpeleothemBlock: away from what was clicked, the other way when that does not hold
        set("vertical_direction", clicked == kDown || (sideClicked && context.pitch < 0.0f) ? "down" : "up");
        return state;
    }
    if (name == "vine" || name == "glow_lichen" || name == "sculk_vein" || name == "resin_clump") {  // on the face that was clicked
        if (hasProperty(type, kFaceName[opposite(clicked)])) set(kFaceName[opposite(clicked)], "true");
        return state;
    }
    if (sideClicked && (name == "cocoa")) {
        set("facing", kFaceName[opposite(clicked)]);
        return state;
    }
    if (sideClicked && name == "tripwire_hook") {
        set("facing", kFaceName[clicked]);
        return state;
    }
    if (endsWith(name, "campfire") || name == "decorated_pot" || name == "calibrated_sculk_sensor") {
        set("facing", kFaceName[player]);
        return state;
    }
    if (name == "ladder" && sideClicked) {
        set("facing", kFaceName[clicked]);
        return state;
    }
    if (name == "end_rod" || endsWith(name, "lightning_rod") || endsWith(name, "shulker_box") || name == "amethyst_cluster" || name == "ice_crystal" || endsWith(name, "_amethyst_bud") || name == "shelf_mushroom") {
        set("facing", kFaceName[clicked]);
        return state;
    }
    if ((endsWith(name, "lantern")) && hasProperty(type, "hanging")) {
        set("hanging", clicked == kDown ? "true" : "false");
        return state;
    }
    if (hasProperty(type, "facing")) {
        if (hasValue(type, "facing", "up")) {  // pistons, dispensers, droppers, observers, barrels: the face is toward the player
            set("facing", kFaceName[opposite(lookingFace(context.yaw, context.pitch))]);
        } else {  // furnaces, chests, pumpkins ...: the front faces the player
            set("facing", kFaceName[opposite(player)]);
        }
        return state;
    }
    if (hasProperty(type, "horizontal_axis")) {
        set("horizontal_axis", player == kEast || player == kWest ? "x" : "z");
    }
    return state;
}

namespace {

struct Pieces {
    const char* property = nullptr;
    int max = 0;
};
// The count a block of this kind keeps (SegmentableBlock, CandleBlock, SeaPickleBlock, TurtleEggBlock, SnowLayerBlock).
Pieces piecesOf(const BlockType& type) {
    if (type.name == "snow" && hasProperty(type, "layers")) return {"layers", 8};
    for (const char* p : {"segment_amount", "flower_amount", "candles", "pickles", "eggs"}) {
        if (hasProperty(type, p)) return {p, 4};
    }
    return {};
}

int countIn(const BlockRegistry& registry, Block b, const char* property) {
    const std::string_view v = registry.get(b, property);
    int n = 0;
    for (const char c : v) n = n * 10 + (c - '0');
    return n;
}

}  // namespace

bool growsOnFaces(const BlockType& type) { return type.name == "vine" || type.name == "glow_lichen" || type.name == "sculk_vein" || type.name == "resin_clump"; }

Block withNextFace(const BlockRegistry& registry, Block existing, int heldBlock, const std::array<double, 3>& look, int clicked, const std::function<bool(Block)>& holds) {
    const bool more = static_cast<int>(registry.state(existing).block) == heldBlock;
    const Block none = registry.defaultState(heldBlock), base = more ? existing : none;
    std::array<int, 6> order{};  // Direction.orderedByNearest: the three faces looked toward, the nearest first, then the three behind
    std::array<int, 3> axes = {0, 1, 2};
    std::stable_sort(axes.begin(), axes.end(), [&](int a, int b) { return std::abs(look[static_cast<std::size_t>(a)]) > std::abs(look[static_cast<std::size_t>(b)]); });
    for (std::size_t i = 0; i < 3; ++i) {
        const int toward = axes[i] * 2 + (look[static_cast<std::size_t>(axes[i])] >= 0.0 ? 0 : 1);
        order[i] = toward;
        order[5 - i] = opposite(toward);
    }
    if (clicked >= 0) {  // (not into the clicked cell itself: the face that was clicked comes first)
        const auto it = std::find(order.begin(), order.end(), opposite(clicked));
        std::rotate(order.begin(), it, it + 1);
    }
    for (const int f : order) {
        if (!hasProperty(registry.type(heldBlock), kFaceName[f]) || registry.get(base, kFaceName[f]) == "true") continue;
        if (holds(registry.with(none, kFaceName[f], "true"))) return registry.with(base, kFaceName[f], "true");
    }
    return existing;
}

bool canBeReplacedBy(const BlockRegistry& registry, Block existing, int heldBlock, bool sneaking, bool clickedItself, int clickedFace) {
    const bool replaceable = registry.state(existing).has(kStateReplaceable);
    if (heldBlock < 0 || static_cast<int>(registry.state(existing).block) != heldBlock) return replaceable;
    if (growsOnFaces(registry.type(heldBlock))) {  // VineBlock / MultifaceBlock.canBeReplaced: while it has a side left
        for (const char* face : kFaceName) {
            if (registry.get(existing, face) == "false") return true;
        }
        return false;
    }
    const Pieces pieces = piecesOf(registry.type(heldBlock));
    if (pieces.property == nullptr) return replaceable;
    const int n = countIn(registry, existing, pieces.property);
    if (pieces.max == 8) {  // SnowLayerBlock.canBeReplaced: more snow goes on from above (or into the cell beside); a full block takes none
        if (n < 8) return clickedItself ? clickedFace == kUp : true;
        return n == 1;
    }
    return (!sneaking && n < pieces.max) || replaceable;
}

std::optional<Block> withOneMore(const BlockRegistry& registry, Block existing, int heldBlock) {
    if (heldBlock < 0 || static_cast<int>(registry.state(existing).block) != heldBlock) return std::nullopt;
    const Pieces pieces = piecesOf(registry.type(heldBlock));
    if (pieces.property == nullptr) return std::nullopt;
    const int n = countIn(registry, existing, pieces.property);
    if (n >= pieces.max) return existing;
    return registry.with(existing, pieces.property, std::to_string(n + 1).c_str());
}

}  // namespace falcon
