// The scattered structures of hand-placed blocks: jungle temples, desert pyramids, swamp huts (ScatteredFeaturePiece and its
// subclasses; docs/horizon-parity-gaps.md §1.5). Horizon is a behaviour reference only (LGPL).

#include "structure_temples.hpp"

namespace falcon::sdetail {

namespace {

// The live MOTION_BLOCKING_NO_LEAVES height of a column of the region (the y above its top). ponytail: a non-empty collision shape
// stands in for "blocks motion".
int motionNoLeavesHeight(const PieceWorld& w, int x, int z) {
    for (int y = kMaxY - 1; y >= kMinY; --y) {
        const Block b = w.get(x, y, z);
        if (w.s.tags->contains("leaves", w.s.registry->state(b).block)) continue;
        if (w.s.faceFull[stateId(b)] != 0 || w.s.isLiquid(b)) return y + 1;
    }
    return kMinY;
}

BoundingBox orientedBox(int x, int y, int z, int direction, int width, int height, int depth) {  // StructurePiece.makeBoundingBox
    if (direction == kNorth || direction == kSouth) return {x, y, z, x + width - 1, y + height - 1, z + depth - 1};
    return {x, y, z, x + depth - 1, y + height - 1, z + width - 1};
}

}  // namespace

// ScatteredFeaturePiece.updateAverageGroundHeight / updateHeightPositionToLowestGroundHeight. The game settles the height in the
// first chunk it places the piece in (from that chunk's part of the box for the average); Falcon from the whole box, so every
// chunk agrees (ponytail: the game's answer depends on which chunk came first).
Frame ScatteredPiece::settled(const PieceWorld& w, int offset, bool lowest) const {
    int total = 0, count = 0, low = kMaxY + 1;
    for (int z = box.minZ; z <= box.maxZ; ++z) {
        for (int x = box.minX; x <= box.maxX; ++x) {
            const int h = motionNoLeavesHeight(w, x, z);
            total += h;
            ++count;
            low = std::min(low, h);
        }
    }
    const int h = lowest ? low : total / std::max(count, 1);
    Frame f = frame;
    f.box = box.moved(0, h - box.minY + offset, 0);
    return f;
}

void ScatteredPiece::fillColumnDown(const PieceWorld& w, const Frame& f, Block state, int x, int y, int z) {
    f.fillColumnDown(w, state, x, y, z);
}

bool ScatteredPiece::createDispenser(const PieceWorld& w, const Frame& f, int x, int y, int z, int facing) {
    const int px = f.wx(x, z), py = f.wy(y), pz = f.wz(x, z);
    if (!w.chunkBox.isInside(px, py, pz) || w.s.nameOf(w.get(px, py, pz)) == "dispenser") return false;
    if (f.place(w, w.s.registry->with(w.s.block("dispenser"), "facing", dirName(facing)), x, y, z)) w.lootSeed(px, py, pz, "chests/jungle_temple_dispenser");
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Jungle temples (JungleTemplePiece)

void JungleTemplePiece::postProcess(const PieceWorld& w) const {
    const Frame f = settled(w, 0, false);
    const StructureSystem::Impl& s = w.s;
    const Block cobble = s.block("cobblestone"), mossy = s.block("mossy_cobblestone"), air = s.block("air");
    const auto stone = [&](int x0, int y0, int z0, int x1, int y1, int z1) {  // MossStoneSelector, block by block
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) f.place(w, w.random.nextFloat() < 0.4f ? cobble : mossy, x, y, z);
            }
        }
    };
    stone(0, -4, 0, 11, 0, 14);
    static constexpr int kWalls[12][6] = {{2, 1, 2, 9, 2, 2},  {2, 1, 12, 9, 2, 12}, {2, 1, 3, 2, 2, 11},  {9, 1, 3, 9, 2, 11},
                                          {1, 3, 1, 10, 6, 1}, {1, 3, 13, 10, 6, 13}, {1, 3, 2, 1, 6, 12}, {10, 3, 2, 10, 6, 12},
                                          {2, 3, 2, 9, 3, 12}, {2, 6, 2, 9, 6, 12},  {3, 7, 3, 8, 7, 11},  {4, 8, 4, 7, 8, 10}};
    for (const auto& b : kWalls) stone(b[0], b[1], b[2], b[3], b[4], b[5]);
    static constexpr int kHollow[9][6] = {{3, 1, 3, 8, 2, 11}, {4, 3, 6, 7, 3, 9}, {2, 4, 2, 9, 5, 12}, {4, 6, 5, 7, 6, 9}, {5, 7, 6, 6, 7, 8},
                                          {5, 1, 2, 6, 2, 2},  {5, 2, 12, 6, 2, 12}, {5, 5, 1, 6, 5, 1}, {5, 5, 13, 6, 5, 13}};
    for (const auto& b : kHollow) f.box3(w, b[0], b[1], b[2], b[3], b[4], b[5], air, air, false);
    f.place(w, air, 1, 5, 5);
    f.place(w, air, 10, 5, 5);
    f.place(w, air, 1, 5, 9);
    f.place(w, air, 10, 5, 9);
    for (const int z : {0, 14}) {
        for (const int x : {2, 4, 7, 9}) stone(x, 4, z, x, 5, z);
    }
    stone(5, 6, 0, 6, 6, 0);
    for (const int x : {0, 11}) {
        for (int z = 2; z <= 12; z += 2) stone(x, 4, z, x, 5, z);
        stone(x, 6, 5, x, 6, 5);
        stone(x, 6, 9, x, 6, 9);
    }
    static constexpr int kTop[9][6] = {{2, 7, 2, 2, 9, 2}, {9, 7, 2, 9, 9, 2}, {2, 7, 12, 2, 9, 12}, {9, 7, 12, 9, 9, 12}, {4, 9, 4, 4, 9, 4},
                                       {7, 9, 4, 7, 9, 4}, {4, 9, 10, 4, 9, 10}, {7, 9, 10, 7, 9, 10}, {5, 9, 7, 6, 9, 7}};
    for (const auto& b : kTop) stone(b[0], b[1], b[2], b[3], b[4], b[5]);
    const auto stairs = [&](const char* facing) { return s.registry->with(s.block("cobblestone_stairs"), "facing", facing); };
    const Block east = stairs("east"), west = stairs("west"), south = stairs("south"), north = stairs("north");
    f.place(w, north, 5, 9, 6);
    f.place(w, north, 6, 9, 6);
    f.place(w, south, 5, 9, 8);
    f.place(w, south, 6, 9, 8);
    for (const auto& p : {std::array<int, 3>{4, 0, 0}, {5, 0, 0}, {6, 0, 0}, {7, 0, 0}, {4, 1, 8}, {4, 2, 9}, {4, 3, 10}, {7, 1, 8}, {7, 2, 9}, {7, 3, 10}}) {
        f.place(w, north, p[0], p[1], p[2]);
    }
    stone(4, 1, 9, 4, 1, 9);
    stone(7, 1, 9, 7, 1, 9);
    stone(4, 1, 10, 7, 2, 10);
    stone(5, 4, 5, 6, 4, 5);
    f.place(w, east, 4, 4, 5);
    f.place(w, west, 7, 4, 5);
    for (int i = 0; i < 4; ++i) {
        f.place(w, south, 5, -i, 6 + i);
        f.place(w, south, 6, -i, 6 + i);
        f.box3(w, 5, -i, 7 + i, 6, -i, 9 + i, air, air, false);
    }
    f.box3(w, 1, -3, 12, 10, -1, 13, air, air, false);
    f.box3(w, 1, -3, 1, 3, -1, 13, air, air, false);
    f.box3(w, 1, -3, 1, 9, -1, 5, air, air, false);
    for (int z = 1; z <= 13; z += 2) stone(1, -3, z, 1, -2, z);
    for (int z = 2; z <= 12; z += 2) stone(1, -1, z, 3, -1, z);
    stone(2, -2, 1, 5, -2, 1);
    stone(7, -2, 1, 9, -2, 1);
    stone(6, -3, 1, 6, -3, 1);
    stone(6, -1, 1, 6, -1, 1);
    const auto hook = [&](const char* facing) { return s.registry->with(s.registry->with(s.block("tripwire_hook"), "facing", facing), "attached", "true"); };
    const auto wire = [&](const char* a, const char* b) {
        return s.registry->with(s.registry->with(s.registry->with(s.block("tripwire"), a, "true"), b, "true"), "attached", "true");
    };
    const auto redstone = [&](std::initializer_list<std::pair<const char*, const char*>> sides) {
        Block b = s.block("redstone_wire");
        for (const auto& [k, v] : sides) b = s.registry->with(b, k, v);
        return b;
    };
    f.place(w, hook("east"), 1, -3, 8);
    f.place(w, hook("west"), 4, -3, 8);
    f.place(w, wire("east", "west"), 2, -3, 8);
    f.place(w, wire("east", "west"), 3, -3, 8);
    const Block ns = redstone({{"north", "side"}, {"south", "side"}});
    for (int z = 7; z >= 2; --z) f.place(w, ns, 5, -3, z);
    f.place(w, redstone({{"north", "side"}, {"west", "side"}}), 5, -3, 1);
    f.place(w, redstone({{"east", "side"}, {"west", "side"}}), 4, -3, 1);
    f.place(w, mossy, 3, -3, 1);
    (void)createDispenser(w, f, 3, -2, 1, kNorth);
    f.place(w, s.registry->with(s.block("vine"), "south", "true"), 3, -2, 2);
    f.place(w, hook("north"), 7, -3, 1);
    f.place(w, hook("south"), 7, -3, 5);
    for (int z = 2; z <= 4; ++z) f.place(w, wire("north", "south"), 7, -3, z);
    f.place(w, redstone({{"east", "side"}, {"west", "side"}}), 8, -3, 6);
    f.place(w, redstone({{"west", "side"}, {"south", "side"}}), 9, -3, 6);
    f.place(w, redstone({{"north", "side"}, {"south", "up"}}), 9, -3, 5);
    f.place(w, mossy, 9, -3, 4);
    f.place(w, ns, 9, -2, 4);
    (void)createDispenser(w, f, 9, -2, 3, kWest);
    const Block vineEast = s.registry->with(s.block("vine"), "east", "true");
    f.place(w, vineEast, 8, -1, 3);
    f.place(w, vineEast, 8, -2, 3);
    (void)createChest(w, f.wx(8, 3), f.wy(-3), f.wz(8, 3), "chests/jungle_temple");
    for (const auto& p : {std::array<int, 3>{9, -3, 2}, {8, -3, 1}, {4, -3, 5}, {5, -2, 5}, {5, -1, 5}, {6, -3, 5}, {7, -2, 5}, {7, -1, 5}, {8, -3, 5}}) {
        f.place(w, mossy, p[0], p[1], p[2]);
    }
    stone(9, -1, 1, 9, -1, 5);
    f.box3(w, 8, -3, 8, 10, -1, 10, air, air, false);
    const Block chiseled = s.block("chiseled_stone_bricks");
    const Block lever = s.registry->with(s.registry->with(s.block("lever"), "facing", "north"), "face", "wall");
    for (int x = 8; x <= 10; ++x) f.place(w, chiseled, x, -2, 11);
    for (int x = 8; x <= 10; ++x) f.place(w, lever, x, -2, 12);
    stone(8, -3, 8, 8, -3, 10);
    stone(10, -3, 8, 10, -3, 10);
    f.place(w, mossy, 10, -2, 9);
    f.place(w, ns, 8, -2, 9);
    f.place(w, ns, 8, -2, 10);
    f.place(w, redstone({{"north", "side"}, {"south", "side"}, {"east", "side"}, {"west", "side"}}), 10, -1, 9);
    f.place(w, s.registry->with(s.block("sticky_piston"), "facing", "up"), 9, -2, 8);
    const Block pistonWest = s.registry->with(s.block("sticky_piston"), "facing", "west");
    f.place(w, pistonWest, 10, -2, 8);
    f.place(w, pistonWest, 10, -1, 8);
    f.place(w, s.registry->with(s.block("repeater"), "facing", "north"), 10, -2, 10);
    (void)createChest(w, f.wx(9, 10), f.wy(-3), f.wz(9, 10), "chests/jungle_temple");
}

// ---------------------------------------------------------------------------------------------------------------
// Swamp huts (SwampHutPiece)

void SwampHutPiece::postProcess(const PieceWorld& w) const {
    const Frame f = settled(w, 0, false);
    const StructureSystem::Impl& s = w.s;
    const Block planks = s.block("spruce_planks"), log = s.block("oak_log"), fence = s.block("oak_fence"), air = s.block("air");
    static constexpr int kPlanks[7][6] = {{1, 1, 1, 5, 1, 7}, {1, 4, 2, 5, 4, 7}, {2, 1, 0, 4, 1, 0}, {2, 2, 2, 3, 3, 2}, {1, 2, 3, 1, 3, 6}, {5, 2, 3, 5, 3, 6}, {2, 2, 7, 4, 3, 7}};
    for (const auto& b : kPlanks) f.box3(w, b[0], b[1], b[2], b[3], b[4], b[5], planks, planks, false);
    static constexpr int kLogs[4][6] = {{1, 0, 2, 1, 3, 2}, {5, 0, 2, 5, 3, 2}, {1, 0, 7, 1, 3, 7}, {5, 0, 7, 5, 3, 7}};
    for (const auto& b : kLogs) f.box3(w, b[0], b[1], b[2], b[3], b[4], b[5], log, log, false);
    f.place(w, fence, 2, 3, 2);
    f.place(w, fence, 3, 3, 7);
    f.place(w, air, 1, 3, 4);
    f.place(w, air, 5, 3, 4);
    f.place(w, air, 5, 3, 5);
    f.place(w, s.block("potted_red_mushroom"), 1, 3, 5);
    f.place(w, s.block("crafting_table"), 3, 2, 6);
    f.place(w, s.block("cauldron"), 4, 2, 6);
    f.place(w, fence, 1, 2, 1);
    f.place(w, fence, 5, 2, 1);
    const auto stairs = [&](const char* facing, const char* shape) {
        return s.registry->with(s.registry->with(s.block("spruce_stairs"), "facing", facing), "shape", shape);
    };
    const Block north = stairs("north", "straight"), east = stairs("east", "straight"), west = stairs("west", "straight"), south = stairs("south", "straight");
    f.box3(w, 0, 4, 1, 6, 4, 1, north, north, false);
    f.box3(w, 0, 4, 2, 0, 4, 7, east, east, false);
    f.box3(w, 6, 4, 2, 6, 4, 7, west, west, false);
    f.box3(w, 0, 4, 8, 6, 4, 8, south, south, false);
    f.place(w, stairs("north", "outer_right"), 0, 4, 1);
    f.place(w, stairs("north", "outer_left"), 6, 4, 1);
    f.place(w, stairs("south", "outer_left"), 0, 4, 8);
    f.place(w, stairs("south", "outer_right"), 6, 4, 8);
    for (const int z : {2, 7}) {
        for (const int x : {1, 5}) fillColumnDown(w, f, log, x, -1, z);
    }
    // The witch and her cat, at the same place (the cat a block up: what stands there once is known by its block, Mobs::placeOnce).
    const int px = f.wx(2, 5), py = f.wy(2), pz = f.wz(2, 5);
    if (!w.chunkBox.isInside(px, py, pz)) return;
    for (const auto& [id, up] : {std::pair{"minecraft:witch", 0}, {"minecraft:cat", 1}}) {
        auto nbt = std::make_shared<NbtTag>(NbtTag::compound());
        nbt->put("id", NbtTag::ofString(id));
        w.region.addEntity(px, py + up, pz, std::move(nbt));
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Desert pyramids (DesertPyramidPiece)

void DesertPyramidPiece::postProcess(const PieceWorld& w) const {
    const int offset = -w.random.nextInt(3);
    const Frame f = settled(w, offset, true);
    const StructureSystem::Impl& s = w.s;
    constexpr int W = 21, D = 21;
    const Block sandstone = s.block("sandstone"), cut = s.block("cut_sandstone"), chiseled = s.block("chiseled_sandstone"), air = s.block("air");
    const Block orange = s.block("orange_terracotta"), blue = s.block("blue_terracotta");
    const auto stairs = [&](const char* facing) { return s.registry->with(s.block("sandstone_stairs"), "facing", facing); };
    const Block north = stairs("north"), south = stairs("south"), east = stairs("east"), west = stairs("west");
    f.box3(w, 0, -4, 0, W - 1, 0, D - 1, sandstone, sandstone, false);
    for (int p = 1; p <= 9; ++p) {
        f.box3(w, p, p, p, W - 1 - p, p, D - 1 - p, sandstone, sandstone, false);
        f.box3(w, p + 1, p, p + 1, W - 2 - p, p, D - 2 - p, air, air, false);
    }
    for (int x = 0; x < W; ++x) {
        for (int z = 0; z < D; ++z) fillColumnDown(w, f, sandstone, x, -5, z);
    }
    f.box3(w, 0, 0, 0, 4, 9, 4, sandstone, air, false);
    f.box3(w, 1, 10, 1, 3, 10, 3, sandstone, sandstone, false);
    f.place(w, north, 2, 10, 0);
    f.place(w, south, 2, 10, 4);
    f.place(w, east, 0, 10, 2);
    f.place(w, west, 4, 10, 2);
    f.box3(w, W - 5, 0, 0, W - 1, 9, 4, sandstone, air, false);
    f.box3(w, W - 4, 10, 1, W - 2, 10, 3, sandstone, sandstone, false);
    f.place(w, north, W - 3, 10, 0);
    f.place(w, south, W - 3, 10, 4);
    f.place(w, east, W - 5, 10, 2);
    f.place(w, west, W - 1, 10, 2);
    f.box3(w, 8, 0, 0, 12, 4, 4, sandstone, air, false);
    f.box3(w, 9, 1, 0, 11, 3, 4, air, air, false);
    for (const auto& p : {std::array<int, 2>{9, 1}, {9, 2}, {9, 3}, {10, 3}, {11, 3}, {11, 2}, {11, 1}}) f.place(w, cut, p[0], p[1], 1);
    f.box3(w, 4, 1, 1, 8, 3, 3, sandstone, air, false);
    f.box3(w, 4, 1, 2, 8, 2, 2, air, air, false);
    f.box3(w, 12, 1, 1, 16, 3, 3, sandstone, air, false);
    f.box3(w, 12, 1, 2, 16, 2, 2, air, air, false);
    f.box3(w, 5, 4, 5, W - 6, 4, D - 6, sandstone, sandstone, false);
    f.box3(w, 9, 4, 9, 11, 4, 11, air, air, false);
    for (const auto& p : {std::array<int, 2>{8, 8}, {12, 8}, {8, 12}, {12, 12}}) f.box3(w, p[0], 1, p[1], p[0], 3, p[1], cut, cut, false);
    f.box3(w, 1, 1, 5, 4, 4, 11, sandstone, sandstone, false);
    f.box3(w, W - 5, 1, 5, W - 2, 4, 11, sandstone, sandstone, false);
    f.box3(w, 6, 7, 9, 6, 7, 11, sandstone, sandstone, false);
    f.box3(w, W - 7, 7, 9, W - 7, 7, 11, sandstone, sandstone, false);
    f.box3(w, 5, 5, 9, 5, 7, 11, cut, cut, false);
    f.box3(w, W - 6, 5, 9, W - 6, 7, 11, cut, cut, false);
    f.place(w, air, 5, 5, 10);
    f.place(w, air, 5, 6, 10);
    f.place(w, air, 6, 6, 10);
    f.place(w, air, W - 6, 5, 10);
    f.place(w, air, W - 6, 6, 10);
    f.place(w, air, W - 7, 6, 10);
    f.box3(w, 2, 4, 4, 2, 6, 4, air, air, false);
    f.box3(w, W - 3, 4, 4, W - 3, 6, 4, air, air, false);
    f.place(w, north, 2, 4, 5);
    f.place(w, north, 2, 3, 4);
    f.place(w, north, W - 3, 4, 5);
    f.place(w, north, W - 3, 3, 4);
    f.box3(w, 1, 1, 3, 2, 2, 3, sandstone, sandstone, false);
    f.box3(w, W - 3, 1, 3, W - 2, 2, 3, sandstone, sandstone, false);
    f.place(w, sandstone, 1, 1, 2);
    f.place(w, sandstone, W - 2, 1, 2);
    const Block slab = s.block("sandstone_slab");
    f.place(w, slab, 1, 2, 2);
    f.place(w, slab, W - 2, 2, 2);
    f.place(w, west, 2, 1, 2);
    f.place(w, east, W - 3, 1, 2);
    f.box3(w, 4, 3, 5, 4, 3, 17, sandstone, sandstone, false);
    f.box3(w, W - 5, 3, 5, W - 5, 3, 17, sandstone, sandstone, false);
    f.box3(w, 3, 1, 5, 4, 2, 16, air, air, false);
    f.box3(w, W - 6, 1, 5, W - 5, 2, 16, air, air, false);
    for (int z = 5; z <= 17; z += 2) {
        f.place(w, cut, 4, 1, z);
        f.place(w, chiseled, 4, 2, z);
        f.place(w, cut, W - 5, 1, z);
        f.place(w, chiseled, W - 5, 2, z);
    }
    for (const auto& p : {std::array<int, 2>{10, 7}, {10, 8}, {9, 9}, {11, 9}, {8, 10}, {12, 10}, {7, 10}, {13, 10}, {9, 11}, {11, 11}, {10, 12}, {10, 13}}) {
        f.place(w, orange, p[0], 0, p[1]);
    }
    f.place(w, blue, 10, 0, 10);
    const std::array<std::array<Block, 3>, 7> rows = {{{cut, orange, cut}, {cut, orange, cut}, {orange, chiseled, orange}, {cut, orange, cut}, {orange, chiseled, orange},
                                                        {orange, orange, orange}, {cut, cut, cut}}};
    for (const int x : {0, W - 1}) {
        for (int i = 0; i < 7; ++i) {
            for (int j = 0; j < 3; ++j) f.place(w, rows[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)], x, 2 + i, 1 + j);
        }
    }
    for (const int x : {2, W - 3}) {
        for (int i = 0; i < 7; ++i) {
            for (int j = 0; j < 3; ++j) f.place(w, rows[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)], x - 1 + j, 2 + i, 0);
        }
    }
    f.box3(w, 8, 4, 0, 12, 6, 0, cut, cut, false);
    f.place(w, air, 8, 6, 0);
    f.place(w, air, 12, 6, 0);
    f.place(w, orange, 9, 5, 0);
    f.place(w, chiseled, 10, 5, 0);
    f.place(w, orange, 11, 5, 0);
    f.box3(w, 8, -14, 8, 12, -11, 12, cut, cut, false);
    f.box3(w, 8, -10, 8, 12, -10, 12, chiseled, chiseled, false);
    f.box3(w, 8, -9, 8, 12, -9, 12, cut, cut, false);
    f.box3(w, 8, -8, 8, 12, -1, 12, sandstone, sandstone, false);
    f.box3(w, 9, -11, 9, 11, -1, 11, air, air, false);
    f.place(w, s.block("stone_pressure_plate"), 10, -11, 10);
    f.box3(w, 9, -13, 9, 11, -13, 11, s.block("tnt"), air, false);
    for (const auto& p : {std::array<int, 4>{8, 10, 7, 10}, {12, 10, 13, 10}, {10, 8, 10, 7}, {10, 12, 10, 13}}) {
        f.place(w, air, p[0], -11, p[1]);
        f.place(w, air, p[0], -10, p[1]);
        f.place(w, chiseled, p[2], -10, p[3]);
        f.place(w, cut, p[2], -11, p[3]);
    }
    for (const int d : kHorizontalDirs) (void)createChest(w, f.wx(10 + kStep[d][0] * 2, 10 + kStep[d][2] * 2), f.wy(-11), f.wz(10 + kStep[d][0] * 2, 10 + kStep[d][2] * 2), "chests/desert_pyramid");
    constexpr int x = 16, y = -4, z = 13;
    f.place(w, west, 13, -1, 17);
    f.place(w, west, 14, -2, 17);
    f.place(w, west, 15, -3, 17);
    const Block sand = s.block("sand");
    // ponytail: the game draws these from the region's own random (WorldGenRegion.getRandom); Falcon from one seeded by the piece.
    LegacyRandomSource region(positionSeed(f.wx(x, z), 0, f.wz(x, z)) ^ s.seed);
    const bool variant = region.nextBoolean();
    for (int dx = -4; dx <= 0; ++dx) f.place(w, sand, x + dx, y + 4, z + 4);
    f.place(w, sand, x - 2, y + 3, z + 4);
    f.place(w, variant ? sand : sandstone, x - 1, y + 3, z + 4);
    f.place(w, variant ? sandstone : sand, x, y + 3, z + 4);
    f.place(w, sand, x - 1, y + 2, z + 4);
    f.place(w, sandstone, x, y + 2, z + 4);
    f.place(w, sand, x, y + 1, z + 4);
    for (const auto& [state, yy] : {std::pair{cut, y + 1}, std::pair{chiseled, y + 2}, std::pair{cut, -1}}) {
        f.box3(w, x - 3, yy, z - 3, x - 3, yy, z + 2, state, state, true);
        f.box3(w, x + 3, yy, z - 3, x + 3, yy, z + 2, state, state, true);
        f.box3(w, x - 3, yy, z - 3, x + 3, yy, z - 2, state, state, true);
        f.box3(w, x - 3, yy, z + 3, x + 3, yy, z + 3, state, state, true);
    }
    for (int px = x - 2; px <= x + 2; ++px) {
        for (int pz = z - 2; pz <= z + 2; ++pz) f.place(w, region.nextFloat() < 0.33f ? sandstone : sand, px, y + 4, pz);
    }
    f.place(w, blue, x, y, z);
    for (const auto& p : {std::array<int, 2>{1, -1}, {1, 1}, {-1, -1}, {-1, 1}, {2, 0}, {-2, 0}, {0, 2}, {0, -2}}) f.place(w, orange, x + p[0], y, z + p[1]);
    f.place(w, orange, x + 3, y, z);
    f.place(w, cut, x + 4, y + 1, z);
    f.place(w, chiseled, x + 4, y + 2, z);
    f.place(w, orange, x - 3, y, z);
    f.place(w, cut, x - 4, y + 1, z);
    f.place(w, chiseled, x - 4, y + 2, z);
    f.place(w, orange, x, y, z + 3);
    f.place(w, orange, x, y, z - 3);
    f.place(w, cut, x, y + 1, z - 4);
    f.place(w, chiseled, x, -2, z - 4);

    // DesertPyramidStructure.afterPlace: suspicious sand in the collapsed roof and the hidden room, from the world seed.
    const auto suspicious = [&](const std::array<int, 3>& p) {
        if (w.chunkBox.isInside(p[0], p[1], p[2])) w.set(p[0], p[1], p[2], s.block("suspicious_sand")), w.region.addLoot(p[0], p[1], p[2], "archaeology:archaeology/desert_pyramid");
    };
    {
        const auto factory = LegacyRandomSource(s.seed).forkPositional();
        const auto r = factory->at(f.wx(14, 11), f.wy(0), f.wz(14, 11));
        const int rx = 14 + r->nextInt(5);
        const int rz = 11 + r->nextInt(5);
        suspicious({f.wx(rx, rz), f.wy(0), f.wz(rx, rz)});
    }
    std::vector<std::array<int, 3>> positions;
    for (int py = y + 1; py <= y + 3; ++py) {
        for (int px = x - 2; px <= x + 2; ++px) {
            for (int pz = z - 2; pz <= z + 2; ++pz) positions.push_back({f.wx(px, pz), f.wy(py), f.wz(px, pz)});
        }
    }
    for (const auto& p : {std::array<int, 2>{x + 3, z}, {x - 3, z}, {x, z + 3}, {x, z - 3}}) {
        positions.push_back({f.wx(p[0], p[1]), f.wy(y + 1), f.wz(p[0], p[1])});
        positions.push_back({f.wx(p[0], p[1]), f.wy(y + 2), f.wz(p[0], p[1])});
    }
    std::sort(positions.begin(), positions.end(), [](const auto& a, const auto& b) { return std::tie(a[1], a[2], a[0]) < std::tie(b[1], b[2], b[0]); });
    positions.erase(std::unique(positions.begin(), positions.end()), positions.end());
    const auto center = f.box.center();
    const auto factory = LegacyRandomSource(s.seed).forkPositional();
    const auto r = factory->at(center[0], center[1], center[2]);
    for (int i = static_cast<int>(positions.size()); i > 1; --i) std::swap(positions[static_cast<std::size_t>(i - 1)], positions[static_cast<std::size_t>(r->nextInt(i))]);
    int remaining = std::min(static_cast<int>(positions.size()), 5 + r->nextInt(3));
    for (const auto& p : positions) {
        if (remaining > 0) {
            --remaining;
            suspicious(p);
        } else if (w.chunkBox.isInside(p[0], p[1], p[2])) {
            w.set(p[0], p[1], p[2], sand);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Starts

bool templeStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                     StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    using Kind = StructureSystem::Impl::Kind;
    (void)s;
    const int x = chunkX * 16, z = chunkZ * 16;
    const auto firstOccupied = [&](int px, int pz) { return context.baseHeight(px, pz, false) - 1; };
    if (def.kind == Kind::SwampHut) {
        stub = {x + 8, firstOccupied(x + 8, z + 8), z + 8};
        const int direction = kHorizontalDirs[r.nextInt(4)];
        auto piece = std::make_unique<SwampHutPiece>();
        piece->box = orientedBox(x, 64, z, direction, 7, 7, 9);
        piece->frame = Frame::make(piece->box, direction);
        start.pieces.push_back(std::move(piece));
        return true;
    }
    if (def.kind != Kind::DesertPyramid && def.kind != Kind::JungleTemple) return false;
    const bool desert = def.kind == Kind::DesertPyramid;
    const int width = desert ? 21 : 12, depth = desert ? 21 : 15;
    const int lowest = std::min({firstOccupied(x, z), firstOccupied(x, z + depth), firstOccupied(x + width, z), firstOccupied(x + width, z + depth)});
    if (lowest < 63) return false;
    stub = {x + 8, firstOccupied(x + 8, z + 8), z + 8};
    const int direction = kHorizontalDirs[r.nextInt(4)];
    std::unique_ptr<ScatteredPiece> piece;
    if (desert) piece = std::make_unique<DesertPyramidPiece>();
    else piece = std::make_unique<JungleTemplePiece>();
    piece->box = orientedBox(x, 64, z, direction, width, desert ? 15 : 10, depth);
    piece->frame = Frame::make(piece->box, direction);
    start.pieces.push_back(std::move(piece));
    return true;
}

}  // namespace falcon::sdetail
