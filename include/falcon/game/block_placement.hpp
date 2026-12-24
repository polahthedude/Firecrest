#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/raycast.hpp"

#include <array>
#include <functional>
#include <optional>

namespace falcon {

// What a block item is about to place, and where: everything the game's BlockItem.getPlacementState looks at.
struct PlacementContext {
    const BlockRegistry& registry;
    int blockIndex;       // the block of the item (an index into BlockRegistry::blocks())
    const BlockHit& hit;  // the block and face aimed at (hit.placePosition() is where it goes)
    float yaw = 0.0f;     // the player's look, degrees (facing of stairs, logs' axis, ...)
    float pitch = 0.0f;
    bool sneaking = false;
    std::array<double, 3> cursor{0.5, 0.5, 0.5};  // where in the block the aim hit it, 0..1 on each axis (slabs and trapdoors go top or bottom by it)
    std::array<int, 3> place{};                   // the cell it goes into
    std::function<Block(int, int, int)> at{};     // the blocks round it (a door looks for another door and for walls); may be empty
};

// The one place that decides which STATE of a block is placed (BlockItem.getPlacementState): stairs facing the player and upside down from the upper
// half, logs along the face that was clicked, slabs top or bottom, doors and trapdoors, levers and buttons on the face they were put on, repeaters,
// pistons, observers, furnaces and the like facing the way the game turns them.
[[nodiscard]] Block blockStateForPlacement(const PlacementContext& context);

// Vines, glow lichen, sculk veins and resin clumps: they lie on the faces of their cell, one more each time (VineBlock, MultifaceBlock.getStateForPlacement).
[[nodiscard]] bool growsOnFaces(const BlockType& type);
// `existing` (or a new one of `heldBlock`, when the cell holds something else) with the first free face it can hold to: the clicked one, then
// those the player looks toward. `clicked` -1: aimed at the cell itself. `holds`: whether the block with that one face stands there.
// `existing` itself when there is none.
[[nodiscard]] Block withNextFace(const BlockRegistry& registry, Block existing, int heldBlock, const std::array<double, 3>& look, int clicked, const std::function<bool(Block)>& holds);

// Blocks that take more of themselves in one cell: leaf litter, pink petals and wildflowers (4 pieces), candles, sea pickles and
// turtle eggs (4), snow (8 layers). BlockState.canBeReplaced for an item of block `heldBlock`: whether it can go into the cell
// holding `existing` (`clickedItself`: the aim is on that block, not beside it). Without a sneak, the same block with room for
// more takes it (snow only from above when aimed at itself); otherwise whatever the game marks replaceable (grass, air, water ...).
[[nodiscard]] bool canBeReplacedBy(const BlockRegistry& registry, Block existing, int heldBlock, bool sneaking, bool clickedItself, int clickedFace);
// The state with one more piece when `existing` is a block of that kind (getStateForPlacement reads the cell: the facing and the
// rest stay); `existing` itself when it is full; nothing for any other block.
[[nodiscard]] std::optional<Block> withOneMore(const BlockRegistry& registry, Block existing, int heldBlock);

}  // namespace falcon
