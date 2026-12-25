// The Nether portal's shape and place, on any world that can be read block by block: what counts as a frame (the game's PortalShape), where a new
// portal is built (PortalForcer) and where in the opening someone comes out (NetherPortalBlock's exit).
#pragma once

#include "falcon/world/block_registry.hpp"

#include <array>
#include <functional>
#include <optional>

namespace falcon {

class PortalShapes {
public:
    using BlockAt = std::function<Block(int x, int y, int z)>;

    struct Frame {
        int x = 0, y = 0, z = 0;  // the lowest cell of the opening, at its low end along the axis
        int axis = 0;             // 0: the opening is in the plane of x, 1: of z
        int width = 0, height = 0;
        int lit = 0;              // how many of its cells are portal already
    };
    // Where in an opening someone is: 0 to 1 along it and up it (of the room their size leaves), and how far in front of its middle.
    struct Place {
        double along = 0.5, up = 0.0, front = 0.0;
    };
    // Where a new portal may go: the world's lowest y, the highest a portal may reach, and what of it may be built on (loaded, inside the border).
    struct Room {
        int minY = 0, top = 127;
        std::function<bool(int x, int z)> allowed;
    };

    explicit PortalShapes(const BlockRegistry& registry);

    [[nodiscard]] bool isPortal(Block b) const { return registry_->state(b).block == portal_; }
    [[nodiscard]] bool isFrame(Block b) const { return registry_->state(b).block == obsidian_; }
    [[nodiscard]] bool isEmpty(Block b) const;  // air, fire or portal

    // The frame of obsidian round (x, y, z) in the plane of `axis`: 2 to 21 wide and 3 to 21 high (its corners do not matter).
    [[nodiscard]] std::optional<Frame> frameAt(const BlockAt& at, int x, int y, int z, int axis) const;
    // An unlit frame there, in either plane.
    [[nodiscard]] std::optional<Frame> unlitFrameAt(const BlockAt& at, int x, int y, int z) const;
    // The sheet of portal blocks that (x, y, z) is part of.
    [[nodiscard]] Frame sheetAt(const BlockAt& at, int x, int y, int z) const;

    // A new portal's place near `origin`, and whether it needs ground of its own made under it. None when the world is too low for one.
    struct Site {
        Frame frame;
        bool platform = false;
    };
    [[nodiscard]] std::optional<Site> findSite(const BlockAt& at, const std::array<int, 3>& origin, int axis, const Room& room) const;
    // Every block a new portal there sets, in the game's order.
    void build(const Site& site, const std::function<void(int x, int y, int z, Block b)>& set) const;

    // Where someone at (x, y, z) is in this opening, and where that is in another one.
    [[nodiscard]] static Place placeIn(const Frame& frame, double x, double y, double z, double width, double height);
    [[nodiscard]] static std::array<double, 3> positionOf(const Frame& frame, const Place& place, double width, double height);

private:
    [[nodiscard]] bool replaceable(Block b) const;  // PortalForcer.canPortalReplaceBlock: gives way to a block and is dry
    [[nodiscard]] bool solid(Block b) const;        // BlockState.isSolid
    [[nodiscard]] bool canHost(const BlockAt& at, int x, int y, int z, int axis, int side) const;

    const BlockRegistry* registry_;
    int portal_ = -1, obsidian_ = -1, fire_ = -1, soulFire_ = -1;
};

}  // namespace falcon
