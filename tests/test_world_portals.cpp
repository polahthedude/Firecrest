// The Nether portal's shape, where a new one is built and where in it someone comes out (world/portal_shape.hpp), as the game does it.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/portal_shape.hpp"

#include <cmath>
#include <cstdio>
#include <map>
#include <tuple>

using namespace falcon;

int testPortals(const BlockRegistry& blocks) {
    int failures = 0;
    const auto check = [&](bool ok, const char* what, int line) {
        if (ok) return;
        std::fprintf(stderr, "%s:%d: %s\n", __FILE__, line, what);
        ++failures;
    };
#define PORTAL_CHECK(x) check((x), #x, __LINE__)
    const Block obsidian = *blocks.find("obsidian"), stone = *blocks.find("stone"), water = *blocks.find("water"), soulSand = *blocks.find("soul_sand");
    const Block fire = *blocks.find("fire"), portal = *blocks.find("nether_portal");
    std::map<std::tuple<int, int, int>, Block> set;
    int ground = 0;         // stone up to here (exclusive), air over it
    bool hollow = false;    // no ground at all
    const PortalShapes::BlockAt at = [&](int x, int y, int z) {
        const auto it = set.find({x, y, z});
        return it != set.end() ? it->second : !hollow && y < ground ? stone : Block::Air;
    };
    const auto put = [&](int x, int y, int z, Block b) { set[{x, y, z}] = b; };
    const PortalShapes shapes(blocks);

    // A frame of ten blocks, without its corners, in both planes.
    for (int axis = 0; axis < 2; ++axis) {
        set.clear();
        const auto cell = [&](int along, int up, Block b) { put(axis == 0 ? along : 0, 50 + up, axis == 0 ? 0 : along, b); };
        for (int i = 0; i < 2; ++i) cell(i, -1, obsidian), cell(i, 3, obsidian);
        for (int i = 0; i < 3; ++i) cell(-1, i, obsidian), cell(2, i, obsidian);
        cell(1, 0, fire);
        const auto f = shapes.unlitFrameAt(at, axis == 0 ? 1 : 0, 51, axis == 0 ? 0 : 1);
        PORTAL_CHECK(f && f->axis == axis && f->x == 0 && f->y == 50 && f->z == 0 && f->width == 2 && f->height == 3);
        cell(0, 2, blocks.with(portal, "axis", axis == 0 ? "x" : "z"));
        PORTAL_CHECK(!shapes.unlitFrameAt(at, 0, 50, 0));  // (lit in part)
        cell(0, 2, stone);
        PORTAL_CHECK(!shapes.unlitFrameAt(at, 0, 50, 0));
        cell(0, 2, Block::Air), cell(1, 3, stone);
        PORTAL_CHECK(!shapes.unlitFrameAt(at, 0, 50, 0));
    }

    PortalShapes::Room room;
    room.minY = 0, room.top = 127;
    room.allowed = [](int, int) { return true; };
    const auto build = [&](const PortalShapes::Site& s) { shapes.build(s, put); };

    // Open ground: right at the point, one step along from it nothing better, standing on the ground in the plane asked for.
    set.clear(), ground = 40;
    for (int axis = 0; axis < 2; ++axis) {
        const auto s = shapes.findSite(at, {100, 90, -20}, axis, room);
        PORTAL_CHECK(s && !s->platform && s->frame.axis == axis && s->frame.x == 100 && s->frame.y == 40 && s->frame.z == -20);
    }
    // Up and down count: a floor in a cave near the point is taken before the surface far above it.
    ground = 100;
    for (int x = -4; x <= 4; ++x)
        for (int z = -4; z <= 4; ++z)
            for (int y = 30; y < 36; ++y) put(x, y, z, Block::Air);
    const auto cave = shapes.findSite(at, {0, 32, 0}, 0, room);
    PORTAL_CHECK(cave && cave->frame.x == 0 && cave->frame.y == 30 && cave->frame.z == 0);
    // Water is no room, soul sand is ground.
    for (int x = -20; x <= 20; ++x)
        for (int z = -20; z <= 20; ++z) put(x, 100, z, water), put(x, 101, z, soulSand);
    set.erase({0, 30, 0});
    for (int x = -4; x <= 4; ++x)
        for (int z = -4; z <= 4; ++z)
            for (int y = 30; y < 36; ++y) put(x, y, z, water);
    const auto sand = shapes.findSite(at, {0, 32, 0}, 1, room);
    PORTAL_CHECK(sand && sand->frame.y == 102 && sand->frame.x == 0 && sand->frame.z == 0);
    // A slot one block deep: only room for the frame.
    set.clear(), ground = 120, room.top = 100;  // (all rock but for the slot: open ground anywhere would be taken first)
    for (int x = -1; x <= 2; ++x)
        for (int y = 60; y < 64; ++y) put(x, y, 0, Block::Air);
    room.allowed = [](int x, int z) { return std::abs(x) < 6 && std::abs(z) < 6; };
    const auto slot = shapes.findSite(at, {0, 60, 0}, 0, room);
    PORTAL_CHECK(slot && !slot->platform && slot->frame.x == 0 && slot->frame.y == 60 && slot->frame.z == 0);
    // Nothing to stand on: at 70 or higher with a platform, six blocks of floor and their room, and then it is a frame that is lit.
    set.clear(), hollow = true, room.top = 127;
    room.allowed = [](int, int) { return true; };
    for (int axis = 0; axis < 2; ++axis) {
        set.clear();
        const auto s = shapes.findSite(at, {10, 20, 10}, axis, room);
        PORTAL_CHECK(s && s->platform && s->frame.y == 70 && s->frame.x == (axis == 0 ? 9 : 10) && s->frame.z == (axis == 0 ? 10 : 9));
        if (!s) continue;
        build(*s);
        int floor = 0;
        for (const auto& [p, b] : set) floor += std::get<1>(p) == 69 && b == obsidian;
        PORTAL_CHECK(floor == 8);  // (the frame's four and two on each side)
        const auto f = shapes.frameAt(at, s->frame.x, 71, s->frame.z, axis);
        PORTAL_CHECK(f && f->lit == 6);
        const PortalShapes::Frame sheet = shapes.sheetAt(at, s->frame.x + (axis == 0 ? 1 : 0), 72, s->frame.z + (axis == 0 ? 0 : 1));
        PORTAL_CHECK(sheet.x == s->frame.x && sheet.y == 70 && sheet.z == s->frame.z && sheet.width == 2 && sheet.height == 3 && sheet.axis == axis);
    }
    // In at the right edge of a wide portal along x, out at the same edge of a small one along z.
    const PortalShapes::Frame wide{0, 10, 0, 0, 5, 5, 25}, small{50, 70, 60, 1, 2, 3, 6};
    const PortalShapes::Place place = PortalShapes::placeIn(wide, 4.7, 10.0, 0.5, 0.6, 1.8);
    const auto out = PortalShapes::positionOf(small, place, 0.6, 1.8);
    PORTAL_CHECK(std::abs(out[0] - 50.5) < 1e-9 && std::abs(out[1] - 70.0) < 1e-9 && std::abs(out[2] - 61.7) < 1e-9);
#undef PORTAL_CHECK
    return failures;
}
