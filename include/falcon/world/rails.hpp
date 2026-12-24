#pragma once
// Rails (BaseRailBlock, RailState): the shapes, where each leads (the minecart's exits), and the shape a rail takes from the rails round it.
#include "falcon/world/block_registry.hpp"

#include <array>
#include <functional>
#include <string>
#include <string_view>

namespace falcon::rails {

[[nodiscard]] bool isRail(std::string_view name);  // rail, powered_rail, detector_rail, activator_rail
// AbstractMinecart's EXITS: the two neighbours a shape joins (x, y, z steps; y -1 on a slope's low end). False for an unknown shape.
bool exits(std::string_view shape, std::array<std::array<int, 3>, 2>& out);

using Reader = std::function<Block(int, int, int)>;
// How many of the four sides have a rail (at this height, one up or one down): RailState.countPotentialConnections.
[[nodiscard]] int railsBeside(const Reader& at, const BlockRegistry& registry, int x, int y, int z);
// RailState.place: the rail at (x, y, z) takes its shape from the rails round it that have an end free (`powered` turns a junction of three the
// other way), and each of those turns to meet it. `isNew`: it was just put down, so its neighbours turn even when its own shape stays.
// Calls `set` for every rail whose shape changes.
void placed(const Reader& at, const BlockRegistry& registry, int x, int y, int z, const std::function<void(int, int, int, Block)>& set, bool powered = false, bool isNew = true);

}  // namespace falcon::rails
