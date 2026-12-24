// Ocean monuments (OceanMonumentStructure, OceanMonumentPieces; docs/horizon-parity-gaps.md §1.5). Horizon is a behaviour
// reference only (LGPL).

#include "structure_monument.hpp"

namespace falcon::sdetail {

namespace {

constexpr int DOWN = 0, UP = 1, NORTH = 2, SOUTH = 3, WEST = 4, EAST = 5;
constexpr int kOpposite[6] = {UP, DOWN, SOUTH, NORTH, EAST, WEST};
constexpr int kSteps[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

int roomIndex(int x, int y, int z) { return y * 25 + z * 5 + x; }

BoundingBox orientedBox(int x, int y, int z, int direction, int width, int height, int depth) {
    if (direction == kNorth || direction == kSouth) return {x, y, z, x + width - 1, y + height - 1, z + depth - 1};
    return {x, y, z, x + depth - 1, y + height - 1, z + width - 1};
}

// OceanMonumentPieces.OceanMonumentPiece.makeBoundingBox for a room of w x h x d cells.
BoundingBox roomBox(int direction, int index, int w, int h, int d) {
    const int rx = index % 5, rz = index / 5 % 5, ry = index / 25;
    const BoundingBox b = orientedBox(0, 0, 0, direction, w * 8, h * 4, d * 8);
    switch (direction) {
        case kNorth: return b.moved(rx * 8, ry * 4, -(rz + d) * 8 + 1);
        case kSouth: return b.moved(rx * 8, ry * 4, rz * 8);
        case kWest: return b.moved(-(rz + d) * 8 + 1, ry * 4, rx * 8);
        default: return b.moved(rz * 8, ry * 4, rx * 8);
    }
}

struct Graph {
    std::vector<MonumentRoom>& rooms;
    void connect(int a, int d, int b) {
        rooms[static_cast<std::size_t>(a)].conn[d] = b;
        rooms[static_cast<std::size_t>(b)].conn[kOpposite[d]] = a;
    }
    bool findSource(int a, int scan) {  // RoomDefinition.findSource
        MonumentRoom& r = rooms[static_cast<std::size_t>(a)];
        if (r.source) return true;
        r.scan = scan;
        for (int i = 0; i < 6; ++i) {
            const int n = r.conn[i];
            if (n >= 0 && r.open[i] && rooms[static_cast<std::size_t>(n)].scan != scan && findSource(n, scan)) return true;
        }
        return false;
    }
    [[nodiscard]] int conn(int a, int d) const {
        const int c = rooms[static_cast<std::size_t>(a)].conn[d];
        return c >= 0 ? c : a;
    }
    [[nodiscard]] bool open(int a, int d) const { return rooms[static_cast<std::size_t>(a)].open[d]; }
    void claim(int a) { rooms[static_cast<std::size_t>(a)].claimed = true; }
    [[nodiscard]] bool claimed(int a) const { return rooms[static_cast<std::size_t>(a)].claimed; }
};

// The helpers of OceanMonumentPiece, bound to one frame.
struct W {
    const PieceWorld& w;
    Frame f;
    Block water, air;
    void bx(int x0, int y0, int z0, int x1, int y1, int z1, Block s) const { f.box3(w, x0, y0, z0, x1, y1, z1, s, s, false); }
    void put(Block s, int x, int y, int z) const { f.place(w, s, x, y, z); }
    void wet(int x0, int y0, int z0, int x1, int y1, int z1) const {  // generateWaterBox
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    const Block s = f.get(w, x, y, z);
                    const std::string& n = w.s.nameOf(s);
                    if (n == "ice" || n == "packed_ice" || n == "blue_ice" || n == "water") continue;
                    f.place(w, f.wy(y) >= 63 && s != water ? air : water, x, y, z);
                }
            }
        }
    }
    void fillOnly(int x0, int y0, int z0, int x1, int y1, int z1, Block s) const {  // generateBoxOnFillOnly
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    if (f.get(w, x, y, z) == water) f.place(w, s, x, y, z);
                }
            }
        }
    }
    void floor(int xo, int zo, bool down, Block g, Block l) const {  // generateDefaultFloor
        if (!down) {
            bx(xo, 0, zo, xo + 7, 0, zo + 7, g);
            return;
        }
        bx(xo, 0, zo, xo + 2, 0, zo + 7, g);
        bx(xo + 5, 0, zo, xo + 7, 0, zo + 7, g);
        bx(xo + 3, 0, zo, xo + 4, 0, zo + 2, g);
        bx(xo + 3, 0, zo + 5, xo + 4, 0, zo + 7, g);
        bx(xo + 3, 0, zo + 2, xo + 4, 0, zo + 2, l);
        bx(xo + 3, 0, zo + 5, xo + 4, 0, zo + 5, l);
        bx(xo + 2, 0, zo + 3, xo + 2, 0, zo + 4, l);
        bx(xo + 5, 0, zo + 3, xo + 5, 0, zo + 4, l);
    }
    void elder(int x, int y, int z) const {  // OceanMonumentPiece.spawnElder: an elder guardian there, if it is in this chunk
        const int px = f.wx(x, z), py = f.wy(y), pz = f.wz(x, z);
        if (!w.chunkBox.isInside(px, py, pz)) return;
        auto nbt = std::make_shared<NbtTag>(NbtTag::compound());
        nbt->put("id", NbtTag::ofString("minecraft:elder_guardian"));
        w.region.addEntity(px, py, pz, std::move(nbt));
    }
    [[nodiscard]] bool hits(int x0, int z0, int x1, int z1) const {  // chunkIntersects
        const int ax = f.wx(x0, z0), az = f.wz(x0, z0), bxx = f.wx(x1, z1), bzz = f.wz(x1, z1);
        const BoundingBox& b = w.chunkBox;
        return b.maxX >= std::min(ax, bxx) && b.minX <= std::max(ax, bxx) && b.maxZ >= std::min(az, bzz) && b.minZ <= std::max(az, bzz);
    }
    void columnDown(Block s, int x, int y, int z) const {  // fillColumnDown
        int px = f.wx(x, z), py = f.wy(y), pz = f.wz(x, z);
        if (!w.chunkBox.isInside(px, py, pz)) return;
        for (;;) {
            const Block b = w.get(px, py, pz);
            const std::string& n = w.s.nameOf(b);
            if (!(w.s.isAir(b) || w.s.isLiquid(b) || n == "glow_lichen" || n == "seagrass" || n == "tall_seagrass") || py <= kMinY + 1) break;
            w.set(px, py, pz, s);
            --py;
        }
    }
    void doorways(std::initializer_list<std::pair<bool, std::array<int, 6>>> list) const {
        for (const auto& [isOpen, b] : list) {
            if (isOpen) wet(b[0], b[1], b[2], b[3], b[4], b[5]);
        }
    }
};

struct Palette {
    Block g, l, k, lamp;
};

void wing(const W& w, const Palette& p, bool flipped, int xo) {
    const Block g = p.g, l = p.l;
    if (!w.hits(xo, 0, xo + 23, 20)) return;
    w.bx(xo, 0, 0, xo + 24, 0, 20, g);
    w.wet(xo, 1, 0, xo + 24, 10, 20);
    for (int i = 0; i < 4; ++i) {
        w.bx(xo + i, i + 1, i, xo + i, i + 1, 20, l);
        w.bx(xo + i + 7, i + 5, i + 7, xo + i + 7, i + 5, 20, l);
        w.bx(xo + 17 - i, i + 5, i + 7, xo + 17 - i, i + 5, 20, l);
        w.bx(xo + 24 - i, i + 1, i, xo + 24 - i, i + 1, 20, l);
        w.bx(xo + i + 1, i + 1, i, xo + 23 - i, i + 1, i, l);
        w.bx(xo + i + 8, i + 5, i + 7, xo + 16 - i, i + 5, i + 7, l);
    }
    w.bx(xo + 4, 4, 4, xo + 6, 4, 20, g);
    w.bx(xo + 7, 4, 4, xo + 17, 4, 6, g);
    w.bx(xo + 18, 4, 4, xo + 20, 4, 20, g);
    w.bx(xo + 11, 8, 11, xo + 13, 8, 20, g);
    w.put(l, xo + 12, 9, 12);
    w.put(l, xo + 12, 9, 15);
    w.put(l, xo + 12, 9, 18);
    const int left = xo + (flipped ? 19 : 5), right = xo + (flipped ? 5 : 19);
    for (int z = 20; z >= 5; z -= 3) w.put(l, left, 5, z);
    for (int z = 19; z >= 7; z -= 3) w.put(l, right, 5, z);
    for (int i = 0; i < 4; ++i) w.put(l, flipped ? xo + 24 - (17 - i * 3) : xo + 17 - i * 3, 5, 5);
    w.put(l, right, 5, 5);
    w.bx(xo + 11, 1, 12, xo + 13, 7, 12, g);
    w.bx(xo + 12, 1, 11, xo + 12, 7, 13, g);
}

void building(const W& w, const Palette& p) {
    const Block g = p.g, l = p.l, k = p.k, lamp = p.lamp;
    wing(w, p, false, 0);
    wing(w, p, true, 33);
    if (w.hits(22, 5, 35, 17)) {  // generateEntranceArchs
        w.wet(25, 0, 0, 32, 8, 20);
        for (int i = 0; i < 4; ++i) {
            const int z = 5 + i * 4;
            w.bx(24, 2, z, 24, 4, z, l);
            w.bx(22, 4, z, 23, 4, z, l);
            w.put(l, 25, 5, z);
            w.put(l, 26, 6, z);
            w.put(lamp, 26, 5, z);
            w.bx(33, 2, z, 33, 4, z, l);
            w.bx(34, 4, z, 35, 4, z, l);
            w.put(l, 32, 5, z);
            w.put(l, 31, 6, z);
            w.put(lamp, 31, 5, z);
            w.bx(27, 6, z, 30, 6, z, g);
        }
    }
    if (w.hits(15, 20, 42, 21)) {  // generateEntranceWall
        w.bx(15, 0, 21, 42, 0, 21, g);
        w.wet(26, 1, 21, 31, 3, 21);
        for (const auto& r : {std::array<int, 3>{21, 12, 36}, {17, 11, 40}, {16, 10, 41}}) w.bx(r[0], r[1], 21, r[2], r[1], 21, g);
        w.bx(15, 7, 21, 42, 9, 21, g);
        for (const auto& r : {std::array<int, 3>{16, 6, 41}, {17, 5, 40}, {21, 4, 36}, {22, 3, 26}, {31, 3, 35}, {23, 2, 25}, {32, 2, 34}}) w.bx(r[0], r[1], 21, r[2], r[1], 21, g);
        w.bx(28, 4, 20, 29, 4, 21, l);
        for (const auto& r : {std::array<int, 2>{27, 3}, {30, 3}, {26, 2}, {31, 2}, {25, 1}, {32, 1}}) w.put(l, r[0], r[1], 21);
        for (int i = 0; i < 7; ++i) {
            w.put(k, 28 - i, 6 + i, 21);
            w.put(k, 29 + i, 6 + i, 21);
        }
        for (int i = 0; i < 4; ++i) {
            w.put(k, 28 - i, 9 + i, 21);
            w.put(k, 29 + i, 9 + i, 21);
        }
        w.put(k, 28, 12, 21);
        w.put(k, 29, 12, 21);
        for (int i = 0; i < 3; ++i) {
            w.put(k, 22 - i * 2, 8, 21);
            w.put(k, 22 - i * 2, 9, 21);
            w.put(k, 35 + i * 2, 8, 21);
            w.put(k, 35 + i * 2, 9, 21);
        }
        w.wet(15, 13, 21, 42, 15, 21);
        for (const auto& r : {std::array<int, 3>{15, 6, 15}, {16, 5, 16}, {17, 4, 20}, {21, 3, 21}, {22, 2, 22}, {23, 1, 24}, {42, 6, 42}, {41, 5, 41}, {37, 4, 40},
                              {36, 3, 36}, {33, 1, 34}, {35, 2, 35}}) {
            w.wet(r[0], 1, 21, r[2], r[1], 21);
        }
    }
    if (w.hits(21, 21, 36, 36)) {  // generateRoofPiece
        w.bx(21, 0, 22, 36, 0, 36, g);
        w.wet(21, 1, 22, 36, 23, 36);
        for (int i = 0; i < 4; ++i) {
            w.bx(21 + i, 13 + i, 21 + i, 36 - i, 13 + i, 21 + i, l);
            w.bx(21 + i, 13 + i, 36 - i, 36 - i, 13 + i, 36 - i, l);
            w.bx(21 + i, 13 + i, 22 + i, 21 + i, 13 + i, 35 - i, l);
            w.bx(36 - i, 13 + i, 22 + i, 36 - i, 13 + i, 35 - i, l);
        }
        w.bx(25, 16, 25, 32, 16, 32, g);
        w.bx(25, 17, 25, 25, 19, 25, l);
        w.bx(32, 17, 25, 32, 19, 25, l);
        w.bx(25, 17, 32, 25, 19, 32, l);
        w.bx(32, 17, 32, 32, 19, 32, l);
        for (const auto& r : {std::array<int, 4>{26, 26, 27, 27}, {26, 31, 27, 30}, {31, 31, 30, 30}, {31, 26, 30, 27}}) {
            w.put(l, r[0], 20, r[1]);
            w.put(l, r[2], 21, r[3]);
            w.put(lamp, r[2], 20, r[3]);
        }
        w.bx(28, 21, 27, 29, 21, 27, g);
        w.bx(27, 21, 28, 27, 21, 29, g);
        w.bx(28, 21, 30, 29, 21, 30, g);
        w.bx(30, 21, 28, 30, 21, 29, g);
    }
    // generateLowerWall
    if (w.hits(0, 21, 6, 58)) {
        w.bx(0, 0, 21, 6, 0, 57, g);
        w.wet(0, 1, 21, 6, 7, 57);
        w.bx(4, 4, 21, 6, 4, 53, g);
        for (int i = 0; i < 4; ++i) w.bx(i, i + 1, 21, i, i + 1, 57 - i, l);
        for (int z = 23; z < 53; z += 3) w.put(l, 5, 5, z);
        w.put(l, 5, 5, 52);
        for (int i = 0; i < 4; ++i) w.bx(i, i + 1, 21, i, i + 1, 57 - i, l);
        w.bx(4, 1, 52, 6, 3, 52, g);
        w.bx(5, 1, 51, 5, 3, 53, g);
    }
    if (w.hits(51, 21, 58, 58)) {
        w.bx(51, 0, 21, 57, 0, 57, g);
        w.wet(51, 1, 21, 57, 7, 57);
        w.bx(51, 4, 21, 53, 4, 53, g);
        for (int i = 0; i < 4; ++i) w.bx(57 - i, i + 1, 21, 57 - i, i + 1, 57 - i, l);
        for (int z = 23; z < 53; z += 3) w.put(l, 52, 5, z);
        w.put(l, 52, 5, 52);
        w.bx(51, 1, 52, 53, 3, 52, g);
        w.bx(52, 1, 51, 52, 3, 53, g);
    }
    if (w.hits(0, 51, 57, 57)) {
        w.bx(7, 0, 51, 50, 0, 57, g);
        w.wet(7, 1, 51, 50, 10, 57);
        for (int i = 0; i < 4; ++i) w.bx(i + 1, i + 1, 57 - i, 56 - i, i + 1, 57 - i, l);
    }
    // generateMiddleWall
    if (w.hits(7, 21, 13, 50)) {
        w.bx(7, 0, 21, 13, 0, 50, g);
        w.wet(7, 1, 21, 13, 10, 50);
        w.bx(11, 8, 21, 13, 8, 53, g);
        for (int i = 0; i < 4; ++i) w.bx(i + 7, i + 5, 21, i + 7, i + 5, 54, l);
        for (int z = 21; z <= 45; z += 3) w.put(l, 12, 9, z);
    }
    if (w.hits(44, 21, 50, 54)) {
        w.bx(44, 0, 21, 50, 0, 50, g);
        w.wet(44, 1, 21, 50, 10, 50);
        w.bx(44, 8, 21, 46, 8, 53, g);
        for (int i = 0; i < 4; ++i) w.bx(50 - i, i + 5, 21, 50 - i, i + 5, 54, l);
        for (int z = 21; z <= 45; z += 3) w.put(l, 45, 9, z);
    }
    if (w.hits(8, 44, 49, 54)) {
        w.bx(14, 0, 44, 43, 0, 50, g);
        w.wet(14, 1, 44, 43, 10, 50);
        for (int x = 12; x <= 45; x += 3) {
            w.put(l, x, 9, 45);
            w.put(l, x, 9, 52);
            if (x == 12 || x == 18 || x == 24 || x == 33 || x == 39 || x == 45) {
                for (const auto& r : {std::array<int, 2>{9, 47}, {9, 50}, {10, 45}, {10, 46}, {10, 51}, {10, 52}, {11, 47}, {11, 50}, {12, 48}, {12, 49}}) w.put(l, x, r[0], r[1]);
            }
        }
        for (int i = 0; i < 3; ++i) w.bx(8 + i, 5 + i, 54, 49 - i, 5 + i, 54, g);
        w.bx(11, 8, 54, 46, 8, 54, l);
        w.bx(14, 8, 44, 43, 8, 53, g);
    }
    // generateUpperWall
    if (w.hits(14, 21, 20, 43)) {
        w.bx(14, 0, 21, 20, 0, 43, g);
        w.wet(14, 1, 22, 20, 14, 43);
        w.bx(18, 12, 22, 20, 12, 39, g);
        w.bx(18, 12, 21, 20, 12, 21, l);
        for (int i = 0; i < 4; ++i) w.bx(i + 14, i + 9, 21, i + 14, i + 9, 43 - i, l);
        for (int z = 23; z <= 39; z += 3) w.put(l, 19, 13, z);
    }
    if (w.hits(37, 21, 43, 43)) {
        w.bx(37, 0, 21, 43, 0, 43, g);
        w.wet(37, 1, 22, 43, 14, 43);
        w.bx(37, 12, 22, 39, 12, 39, g);
        w.bx(37, 12, 21, 39, 12, 21, l);
        for (int i = 0; i < 4; ++i) w.bx(43 - i, i + 9, 21, 43 - i, i + 9, 43 - i, l);
        for (int z = 23; z <= 39; z += 3) w.put(l, 38, 13, z);
    }
    if (w.hits(15, 37, 42, 43)) {
        w.bx(21, 0, 37, 36, 0, 43, g);
        w.wet(21, 1, 37, 36, 14, 43);
        w.bx(21, 12, 37, 36, 12, 39, g);
        for (int i = 0; i < 4; ++i) w.bx(15 + i, i + 9, 43 - i, 42 - i, i + 9, 43 - i, l);
        for (int x = 21; x <= 36; x += 3) w.put(l, x, 13, 38);
    }
    for (int px = 0; px < 7; ++px) {  // the pillars under the building
        for (int pz = 0; pz < 7;) {
            if (pz == 0 && px == 3) pz = 6;
            const int bxx = px * 9, bzz = pz * 9;
            for (int dx = 0; dx < 4; ++dx) {
                for (int dz = 0; dz < 4; ++dz) {
                    w.put(l, bxx + dx, 0, bzz + dz);
                    w.columnDown(l, bxx + dx, -1, bzz + dz);
                }
            }
            pz += (px != 0 && px != 6) ? 6 : 1;
        }
    }
    for (int i = 0; i < 5; ++i) {
        w.wet(-1 - i, i * 2, -1 - i, -1 - i, 23, 58 + i);
        w.wet(58 + i, i * 2, -1 - i, 58 + i, 23, 58 + i);
        w.wet(-i, i * 2, -1 - i, 57 + i, 23, -1 - i);
        w.wet(-i, i * 2, 58 + i, 57 + i, 23, 58 + i);
    }
}

void room(const W& w, const Palette& p, const MonumentChild& child, const std::vector<MonumentRoom>& rooms) {
    const Block g = p.g, l = p.l, k = p.k, lamp = p.lamp;
    const MonumentRoom& r = rooms[static_cast<std::size_t>(child.room)];
    const auto conn = [&](const MonumentRoom& a, int d) -> const MonumentRoom& { return a.conn[d] >= 0 ? rooms[static_cast<std::size_t>(a.conn[d])] : r; };
    const bool upper = r.index / 25 > 0;
    const auto box6 = [&](std::initializer_list<std::array<int, 6>> list, Block s) {
        for (const auto& b : list) w.bx(b[0], b[1], b[2], b[3], b[4], b[5], s);
    };
    switch (child.kind) {
        case MonumentChild::Kind::Core: {
            w.fillOnly(1, 8, 0, 14, 8, 14, g);
            w.bx(0, 7, 0, 0, 7, 15, l);
            w.bx(15, 7, 0, 15, 7, 15, l);
            w.bx(1, 7, 0, 15, 7, 0, l);
            w.bx(1, 7, 15, 14, 7, 15, l);
            for (int y = 1; y <= 6; ++y) {
                const Block b = y == 2 || y == 6 ? g : l;
                for (const int x : {0, 15}) {
                    w.bx(x, y, 0, x, y, 1, b);
                    w.bx(x, y, 6, x, y, 9, b);
                    w.bx(x, y, 14, x, y, 15, b);
                }
                w.bx(1, y, 0, 1, y, 0, b);
                w.bx(6, y, 0, 9, y, 0, b);
                w.bx(14, y, 0, 14, y, 0, b);
                w.bx(1, y, 15, 14, y, 15, b);
            }
            w.bx(6, 3, 6, 9, 6, 9, k);
            w.bx(7, 4, 7, 8, 5, 8, w.w.s.block("gold_block"));
            for (const int y : {3, 6}) {
                for (const int x : {6, 9}) {
                    w.put(lamp, x, y, 6);
                    w.put(lamp, x, y, 9);
                }
            }
            box6({{5, 1, 6, 5, 2, 6},   {5, 1, 9, 5, 2, 9},   {10, 1, 6, 10, 2, 6}, {10, 1, 9, 10, 2, 9}, {6, 1, 5, 6, 2, 5},   {9, 1, 5, 9, 2, 5},
                  {6, 1, 10, 6, 2, 10}, {9, 1, 10, 9, 2, 10}, {5, 2, 5, 5, 6, 5},   {5, 2, 10, 5, 6, 10}, {10, 2, 5, 10, 6, 5}, {10, 2, 10, 10, 6, 10},
                  {5, 7, 1, 5, 7, 6},   {10, 7, 1, 10, 7, 6}, {5, 7, 9, 5, 7, 14},  {10, 7, 9, 10, 7, 14}, {1, 7, 5, 6, 7, 5},  {1, 7, 10, 6, 7, 10},
                  {9, 7, 5, 14, 7, 5},  {9, 7, 10, 14, 7, 10}, {2, 1, 2, 2, 1, 3},  {3, 1, 2, 3, 1, 2},   {13, 1, 2, 13, 1, 3}, {12, 1, 2, 12, 1, 2},
                  {2, 1, 12, 2, 1, 13}, {3, 1, 13, 3, 1, 13}, {13, 1, 12, 13, 1, 13}, {12, 1, 13, 12, 1, 13}},
                 l);
            break;
        }
        case MonumentChild::Kind::DoubleX: {
            const MonumentRoom& east = conn(r, EAST);
            const MonumentRoom& west = r;
            if (upper) {
                w.floor(8, 0, east.open[DOWN], g, l);
                w.floor(0, 0, west.open[DOWN], g, l);
            }
            if (west.conn[UP] < 0) w.fillOnly(1, 4, 1, 7, 4, 6, g);
            if (east.conn[UP] < 0) w.fillOnly(8, 4, 1, 14, 4, 6, g);
            for (const auto& [y, b] : {std::pair{3, l}, std::pair{2, g}, std::pair{1, l}}) {
                w.bx(0, y, 0, 0, y, 7, b);
                w.bx(15, y, 0, 15, y, 7, b);
                w.bx(1, y, 0, 15, y, 0, b);
                w.bx(1, y, 7, 14, y, 7, b);
            }
            w.bx(5, 1, 0, 10, 1, 4, l);
            w.bx(6, 2, 0, 9, 2, 3, g);
            w.bx(5, 3, 0, 10, 3, 4, l);
            w.put(lamp, 6, 2, 3);
            w.put(lamp, 9, 2, 3);
            w.doorways({{west.open[SOUTH], {3, 1, 0, 4, 2, 0}},
                        {west.open[NORTH], {3, 1, 7, 4, 2, 7}},
                        {west.open[WEST], {0, 1, 3, 0, 2, 4}},
                        {east.open[SOUTH], {11, 1, 0, 12, 2, 0}},
                        {east.open[NORTH], {11, 1, 7, 12, 2, 7}},
                        {east.open[EAST], {15, 1, 3, 15, 2, 4}}});
            break;
        }
        case MonumentChild::Kind::DoubleXY: {
            const MonumentRoom& east = conn(r, EAST);
            const MonumentRoom& west = r;
            const MonumentRoom& westUp = conn(west, UP);
            const MonumentRoom& eastUp = conn(east, UP);
            if (upper) {
                w.floor(8, 0, east.open[DOWN], g, l);
                w.floor(0, 0, west.open[DOWN], g, l);
            }
            if (westUp.conn[UP] < 0) w.fillOnly(1, 8, 1, 7, 8, 6, g);
            if (eastUp.conn[UP] < 0) w.fillOnly(8, 8, 1, 14, 8, 6, g);
            for (int y = 1; y <= 7; ++y) {
                const Block b = y == 2 || y == 6 ? g : l;
                w.bx(0, y, 0, 0, y, 7, b);
                w.bx(15, y, 0, 15, y, 7, b);
                w.bx(1, y, 0, 15, y, 0, b);
                w.bx(1, y, 7, 14, y, 7, b);
            }
            box6({{2, 1, 3, 2, 7, 4}, {3, 1, 2, 4, 7, 2}, {3, 1, 5, 4, 7, 5}, {13, 1, 3, 13, 7, 4}, {11, 1, 2, 12, 7, 2}, {11, 1, 5, 12, 7, 5}, {5, 1, 3, 5, 3, 4},
                  {10, 1, 3, 10, 3, 4}, {5, 7, 2, 10, 7, 5}, {5, 5, 2, 5, 7, 2}, {10, 5, 2, 10, 7, 2}, {5, 5, 5, 5, 7, 5}, {10, 5, 5, 10, 7, 5}},
                 l);
            w.put(l, 6, 6, 2);
            w.put(l, 9, 6, 2);
            w.put(l, 6, 6, 5);
            w.put(l, 9, 6, 5);
            w.bx(5, 4, 3, 6, 4, 4, l);
            w.bx(9, 4, 3, 10, 4, 4, l);
            w.put(lamp, 5, 4, 2);
            w.put(lamp, 5, 4, 5);
            w.put(lamp, 10, 4, 2);
            w.put(lamp, 10, 4, 5);
            w.doorways({{west.open[SOUTH], {3, 1, 0, 4, 2, 0}},     {west.open[NORTH], {3, 1, 7, 4, 2, 7}},     {west.open[WEST], {0, 1, 3, 0, 2, 4}},
                        {east.open[SOUTH], {11, 1, 0, 12, 2, 0}},   {east.open[NORTH], {11, 1, 7, 12, 2, 7}},   {east.open[EAST], {15, 1, 3, 15, 2, 4}},
                        {westUp.open[SOUTH], {3, 5, 0, 4, 6, 0}},   {westUp.open[NORTH], {3, 5, 7, 4, 6, 7}},   {westUp.open[WEST], {0, 5, 3, 0, 6, 4}},
                        {eastUp.open[SOUTH], {11, 5, 0, 12, 6, 0}}, {eastUp.open[NORTH], {11, 5, 7, 12, 6, 7}}, {eastUp.open[EAST], {15, 5, 3, 15, 6, 4}}});
            break;
        }
        case MonumentChild::Kind::DoubleY: {
            if (upper) w.floor(0, 0, r.open[DOWN], g, l);
            const MonumentRoom& above = conn(r, UP);
            if (above.conn[UP] < 0) w.fillOnly(1, 8, 1, 6, 8, 6, g);
            for (const auto& b : {std::array<int, 4>{0, 0, 0, 7}, {7, 0, 7, 7}, {1, 0, 6, 0}, {1, 7, 6, 7}, {2, 1, 2, 2}, {1, 2, 1, 2}, {5, 1, 5, 2}, {6, 2, 6, 2},
                                  {2, 5, 2, 6}, {1, 5, 1, 5}, {5, 5, 5, 6}, {6, 5, 6, 5}}) {
                w.bx(b[0], 4, b[1], b[2], 4, b[3], l);
            }
            const MonumentRoom* def = &r;
            for (const int y : {1, 5}) {
                for (const auto& [side, z] : {std::pair{SOUTH, 0}, std::pair{NORTH, 7}}) {
                    if (def->open[side]) {
                        w.bx(2, y, z, 2, y + 2, z, l);
                        w.bx(5, y, z, 5, y + 2, z, l);
                        w.bx(3, y + 2, z, 4, y + 2, z, l);
                    } else {
                        w.bx(0, y, z, 7, y + 2, z, l);
                        w.bx(0, y + 1, z, 7, y + 1, z, g);
                    }
                }
                for (const auto& [side, x] : {std::pair{WEST, 0}, std::pair{EAST, 7}}) {
                    if (def->open[side]) {
                        w.bx(x, y, 2, x, y + 2, 2, l);
                        w.bx(x, y, 5, x, y + 2, 5, l);
                        w.bx(x, y + 2, 3, x, y + 2, 4, l);
                    } else {
                        w.bx(x, y, 0, x, y + 2, 7, l);
                        w.bx(x, y + 1, 0, x, y + 1, 7, g);
                    }
                }
                def = &above;
            }
            break;
        }
        case MonumentChild::Kind::DoubleYZ: {
            const MonumentRoom& north = conn(r, NORTH);
            const MonumentRoom& south = r;
            const MonumentRoom& northUp = conn(north, UP);
            const MonumentRoom& southUp = conn(south, UP);
            if (upper) {
                w.floor(0, 8, north.open[DOWN], g, l);
                w.floor(0, 0, south.open[DOWN], g, l);
            }
            if (southUp.conn[UP] < 0) w.fillOnly(1, 8, 1, 6, 8, 7, g);
            if (northUp.conn[UP] < 0) w.fillOnly(1, 8, 8, 6, 8, 14, g);
            for (int y = 1; y <= 7; ++y) {
                const Block b = y == 2 || y == 6 ? g : l;
                w.bx(0, y, 0, 0, y, 15, b);
                w.bx(7, y, 0, 7, y, 15, b);
                w.bx(1, y, 0, 6, y, 0, b);
                w.bx(1, y, 15, 6, y, 15, b);
            }
            for (int y = 1; y <= 7; ++y) w.bx(3, y, 7, 4, y, 8, y == 2 || y == 6 ? lamp : k);
            w.doorways({{south.open[SOUTH], {3, 1, 0, 4, 2, 0}},
                        {south.open[EAST], {7, 1, 3, 7, 2, 4}},
                        {south.open[WEST], {0, 1, 3, 0, 2, 4}},
                        {north.open[NORTH], {3, 1, 15, 4, 2, 15}},
                        {north.open[WEST], {0, 1, 11, 0, 2, 12}},
                        {north.open[EAST], {7, 1, 11, 7, 2, 12}},
                        {southUp.open[SOUTH], {3, 5, 0, 4, 6, 0}}});
            if (southUp.open[EAST]) {
                w.wet(7, 5, 3, 7, 6, 4);
                w.bx(5, 4, 2, 6, 4, 5, l);
                w.bx(6, 1, 2, 6, 3, 2, l);
                w.bx(6, 1, 5, 6, 3, 5, l);
            }
            if (southUp.open[WEST]) {
                w.wet(0, 5, 3, 0, 6, 4);
                w.bx(1, 4, 2, 2, 4, 5, l);
                w.bx(1, 1, 2, 1, 3, 2, l);
                w.bx(1, 1, 5, 1, 3, 5, l);
            }
            if (northUp.open[NORTH]) w.wet(3, 5, 15, 4, 6, 15);
            if (northUp.open[WEST]) {
                w.wet(0, 5, 11, 0, 6, 12);
                w.bx(1, 4, 10, 2, 4, 13, l);
                w.bx(1, 1, 10, 1, 3, 10, l);
                w.bx(1, 1, 13, 1, 3, 13, l);
            }
            if (northUp.open[EAST]) {
                w.wet(7, 5, 11, 7, 6, 12);
                w.bx(5, 4, 10, 6, 4, 13, l);
                w.bx(6, 1, 10, 6, 3, 10, l);
                w.bx(6, 1, 13, 6, 3, 13, l);
            }
            break;
        }
        case MonumentChild::Kind::DoubleZ: {
            const MonumentRoom& north = conn(r, NORTH);
            const MonumentRoom& south = r;
            if (upper) {
                w.floor(0, 8, north.open[DOWN], g, l);
                w.floor(0, 0, south.open[DOWN], g, l);
            }
            if (south.conn[UP] < 0) w.fillOnly(1, 4, 1, 6, 4, 7, g);
            if (north.conn[UP] < 0) w.fillOnly(1, 4, 8, 6, 4, 14, g);
            for (const auto& [y, b] : {std::pair{3, l}, std::pair{2, g}, std::pair{1, l}}) {
                w.bx(0, y, 0, 0, y, 15, b);
                w.bx(7, y, 0, 7, y, 15, b);
                w.bx(1, y, 0, 7, y, 0, b);
                w.bx(1, y, 15, 6, y, 15, b);
            }
            box6({{1, 1, 1, 1, 1, 2},   {6, 1, 1, 6, 1, 2},   {1, 3, 1, 1, 3, 2},   {6, 3, 1, 6, 3, 2}, {1, 1, 13, 1, 1, 14}, {6, 1, 13, 6, 1, 14},
                  {1, 3, 13, 1, 3, 14}, {6, 3, 13, 6, 3, 14}, {2, 1, 6, 2, 3, 6},   {5, 1, 6, 5, 3, 6}, {2, 1, 9, 2, 3, 9},   {5, 1, 9, 5, 3, 9},
                  {3, 2, 6, 4, 2, 6},   {3, 2, 9, 4, 2, 9},   {2, 2, 7, 2, 2, 8},   {5, 2, 7, 5, 2, 8}},
                 l);
            for (const auto& b : {std::array<int, 2>{2, 5}, {5, 5}, {2, 10}, {5, 10}}) w.put(lamp, b[0], 2, b[1]);
            for (const auto& b : {std::array<int, 2>{2, 5}, {5, 5}, {2, 10}, {5, 10}}) w.put(l, b[0], 3, b[1]);
            w.doorways({{south.open[SOUTH], {3, 1, 0, 4, 2, 0}},
                        {south.open[EAST], {7, 1, 3, 7, 2, 4}},
                        {south.open[WEST], {0, 1, 3, 0, 2, 4}},
                        {north.open[NORTH], {3, 1, 15, 4, 2, 15}},
                        {north.open[WEST], {0, 1, 11, 0, 2, 12}},
                        {north.open[EAST], {7, 1, 11, 7, 2, 12}}});
            break;
        }
        case MonumentChild::Kind::Entry: {
            box6({{0, 3, 0, 2, 3, 7}, {5, 3, 0, 7, 3, 7}, {0, 2, 0, 1, 2, 7}, {6, 2, 0, 7, 2, 7}, {0, 1, 0, 0, 1, 7}, {7, 1, 0, 7, 1, 7}, {0, 1, 7, 7, 3, 7},
                  {1, 1, 0, 2, 3, 0}, {5, 1, 0, 6, 3, 0}},
                 l);
            w.doorways({{r.open[NORTH], {3, 1, 7, 4, 2, 7}}, {r.open[WEST], {0, 1, 3, 1, 2, 4}}, {r.open[EAST], {6, 1, 3, 7, 2, 4}}});
            break;
        }
        case MonumentChild::Kind::Penthouse: {
            w.bx(2, -1, 2, 11, -1, 11, l);
            w.bx(0, -1, 0, 1, -1, 11, g);
            w.bx(12, -1, 0, 13, -1, 11, g);
            w.bx(2, -1, 0, 11, -1, 1, g);
            w.bx(2, -1, 12, 11, -1, 13, g);
            w.bx(0, 0, 0, 0, 0, 13, l);
            w.bx(13, 0, 0, 13, 0, 13, l);
            w.bx(1, 0, 0, 12, 0, 0, l);
            w.bx(1, 0, 13, 12, 0, 13, l);
            for (int i = 2; i <= 11; i += 3) {
                w.put(lamp, 0, 0, i);
                w.put(lamp, 13, 0, i);
                w.put(lamp, i, 0, 0);
            }
            w.bx(2, 0, 3, 4, 0, 9, l);
            w.bx(9, 0, 3, 11, 0, 9, l);
            w.bx(4, 0, 9, 9, 0, 11, l);
            w.put(l, 5, 0, 8);
            w.put(l, 8, 0, 8);
            w.put(l, 10, 0, 10);
            w.put(l, 3, 0, 10);
            w.bx(3, 0, 3, 3, 0, 7, k);
            w.bx(10, 0, 3, 10, 0, 7, k);
            w.bx(6, 0, 10, 7, 0, 10, k);
            for (const int x : {3, 10}) {
                for (int z = 2; z <= 8; z += 3) w.bx(x, 0, z, x, 2, z, l);
            }
            w.bx(5, 0, 10, 5, 2, 10, l);
            w.bx(8, 0, 10, 8, 2, 10, l);
            w.bx(6, -1, 7, 7, -1, 8, k);
            w.wet(6, -1, 3, 7, -1, 4);
            w.elder(6, 1, 6);
            break;
        }
        case MonumentChild::Kind::Simple: {
            if (upper) w.floor(0, 0, r.open[DOWN], g, l);
            if (r.conn[UP] < 0) w.fillOnly(1, 4, 1, 6, 4, 6, g);
            const int design = child.design;
            int opened = 0;
            for (const bool o : r.open) opened += o ? 1 : 0;
            const bool pillar = design != 0 && w.w.random.nextBoolean() && !r.open[DOWN] && !r.open[UP] && opened > 1;
            if (design == 0) {
                struct Corner {
                    int xa, xb, za, zb;
                    std::array<int, 4> gx, gz;
                    int lx, lz;
                };
                static constexpr Corner kCorners[4] = {{0, 2, 0, 2, {0, 0, 0, 2}, {1, 2, 0, 0}, 1, 1},
                                                       {5, 7, 0, 2, {7, 7, 0, 2}, {5, 6, 0, 0}, 6, 1},
                                                       {0, 2, 5, 7, {0, 0, 5, 7}, {1, 2, 7, 7}, 1, 6},
                                                       {5, 7, 5, 7, {7, 7, 5, 7}, {5, 6, 7, 7}, 6, 6}};
                for (const Corner& c : kCorners) {
                    w.bx(c.xa, 1, c.za, c.xb, 1, c.zb, l);
                    w.bx(c.xa, 3, c.za, c.xb, 3, c.zb, l);
                    w.bx(c.gx[0], 2, c.gx[2], c.gx[1], 2, c.gx[3], g);
                    w.bx(c.gz[0], 2, c.gz[2], c.gz[1], 2, c.gz[3], g);
                    w.put(lamp, c.lx, 2, c.lz);
                }
                if (r.open[SOUTH]) w.bx(3, 3, 0, 4, 3, 0, l);
                else w.bx(3, 3, 0, 4, 3, 1, l), w.bx(3, 2, 0, 4, 2, 0, g), w.bx(3, 1, 0, 4, 1, 1, l);
                if (r.open[NORTH]) w.bx(3, 3, 7, 4, 3, 7, l);
                else w.bx(3, 3, 6, 4, 3, 7, l), w.bx(3, 2, 7, 4, 2, 7, g), w.bx(3, 1, 6, 4, 1, 7, l);
                if (r.open[WEST]) w.bx(0, 3, 3, 0, 3, 4, l);
                else w.bx(0, 3, 3, 1, 3, 4, l), w.bx(0, 2, 3, 0, 2, 4, g), w.bx(0, 1, 3, 1, 1, 4, l);
                if (r.open[EAST]) w.bx(7, 3, 3, 7, 3, 4, l);
                else w.bx(6, 3, 3, 7, 3, 4, l), w.bx(7, 2, 3, 7, 2, 4, g), w.bx(6, 1, 3, 7, 1, 4, l);
            } else if (design == 1) {
                for (const auto& b : {std::array<int, 2>{2, 2}, {2, 5}, {5, 5}, {5, 2}}) w.bx(b[0], 1, b[1], b[0], 3, b[1], l);
                for (const auto& b : {std::array<int, 2>{2, 2}, {2, 5}, {5, 5}, {5, 2}}) w.put(lamp, b[0], 2, b[1]);
                for (const auto& b : {std::array<int, 4>{0, 0, 1, 0}, {0, 1, 0, 1}, {0, 7, 1, 7}, {0, 6, 0, 6}, {6, 7, 7, 7}, {7, 6, 7, 6}, {6, 0, 7, 0}, {7, 1, 7, 1}}) {
                    w.bx(b[0], 1, b[1], b[2], 3, b[3], l);
                }
                for (const auto& b : {std::array<int, 2>{1, 0}, {0, 1}, {1, 7}, {0, 6}, {6, 7}, {7, 6}, {6, 0}, {7, 1}}) w.put(g, b[0], 2, b[1]);
                for (const auto& [side, b] : {std::pair{SOUTH, std::array<int, 4>{1, 0, 6, 0}}, std::pair{NORTH, std::array<int, 4>{1, 7, 6, 7}},
                                              std::pair{WEST, std::array<int, 4>{0, 1, 0, 6}}, std::pair{EAST, std::array<int, 4>{7, 1, 7, 6}}}) {
                    if (r.open[side]) continue;
                    w.bx(b[0], 3, b[1], b[2], 3, b[3], l);
                    w.bx(b[0], 2, b[1], b[2], 2, b[3], g);
                    w.bx(b[0], 1, b[1], b[2], 1, b[3], l);
                }
            } else if (design == 2) {
                for (const auto& [y, b] : {std::pair{1, l}, std::pair{2, k}, std::pair{3, l}}) {
                    w.bx(0, y, 0, 0, y, 7, b);
                    w.bx(7, y, 0, 7, y, 7, b);
                    w.bx(1, y, 0, 6, y, 0, b);
                    w.bx(1, y, 7, 6, y, 7, b);
                }
                w.bx(0, 1, 3, 0, 2, 4, k);
                w.bx(7, 1, 3, 7, 2, 4, k);
                w.bx(3, 1, 0, 4, 2, 0, k);
                w.bx(3, 1, 7, 4, 2, 7, k);
                w.doorways({{r.open[SOUTH], {3, 1, 0, 4, 2, 0}}, {r.open[NORTH], {3, 1, 7, 4, 2, 7}}, {r.open[WEST], {0, 1, 3, 0, 2, 4}}, {r.open[EAST], {7, 1, 3, 7, 2, 4}}});
            }
            if (pillar) {
                w.bx(3, 1, 3, 4, 1, 4, l);
                w.bx(3, 2, 3, 4, 2, 4, g);
                w.bx(3, 3, 3, 4, 3, 4, l);
            }
            break;
        }
        case MonumentChild::Kind::SimpleTop: {
            if (upper) w.floor(0, 0, r.open[DOWN], g, l);
            if (r.conn[UP] < 0) w.fillOnly(1, 4, 1, 6, 4, 6, g);
            const Block sponge = w.w.s.block("wet_sponge");
            for (int x = 1; x <= 6; ++x) {
                for (int z = 1; z <= 6; ++z) {
                    if (w.w.random.nextInt(3) == 0) continue;
                    const int y0 = 2 + (w.w.random.nextInt(4) == 0 ? 0 : 1);
                    w.bx(x, y0, z, x, 3, z, sponge);
                }
            }
            for (const auto& [y, b] : {std::pair{1, l}, std::pair{2, k}, std::pair{3, l}}) {
                w.bx(0, y, 0, 0, y, 7, b);
                w.bx(7, y, 0, 7, y, 7, b);
                w.bx(1, y, 0, 6, y, 0, b);
                w.bx(1, y, 7, 6, y, 7, b);
            }
            w.bx(0, 1, 3, 0, 2, 4, k);
            w.bx(7, 1, 3, 7, 2, 4, k);
            w.bx(3, 1, 0, 4, 2, 0, k);
            w.bx(3, 1, 7, 4, 2, 7, k);
            if (r.open[SOUTH]) w.wet(3, 1, 0, 4, 2, 0);
            break;
        }
        case MonumentChild::Kind::Wing: {
            if (child.design == 0) {
                for (int i = 0; i < 4; ++i) w.bx(10 - i, 3 - i, 20 - i, 12 + i, 3 - i, 20, l);
                box6({{7, 0, 6, 15, 0, 16}, {6, 0, 6, 6, 3, 20}, {16, 0, 6, 16, 3, 20}, {7, 1, 7, 7, 1, 20}, {15, 1, 7, 15, 1, 20}, {7, 1, 6, 9, 3, 6},
                      {13, 1, 6, 15, 3, 6}, {8, 1, 7, 9, 1, 7}, {13, 1, 7, 14, 1, 7}, {9, 0, 5, 13, 0, 5}},
                     l);
                w.bx(10, 0, 7, 12, 0, 7, k);
                w.bx(8, 0, 10, 8, 0, 12, k);
                w.bx(14, 0, 10, 14, 0, 12, k);
                for (int z = 18; z >= 7; z -= 3) {
                    w.put(lamp, 6, 3, z);
                    w.put(lamp, 16, 3, z);
                }
                for (const auto& b : {std::array<int, 3>{10, 0, 10}, {12, 0, 10}, {10, 0, 12}, {12, 0, 12}, {8, 3, 6}, {14, 3, 6}}) w.put(lamp, b[0], b[1], b[2]);
                for (const auto& b : {std::array<int, 2>{4, 4}, {18, 4}, {4, 18}, {18, 18}}) {
                    w.put(l, b[0], 2, b[1]);
                    w.put(lamp, b[0], 1, b[1]);
                    w.put(l, b[0], 0, b[1]);
                }
                w.put(l, 9, 7, 20);
                w.put(l, 13, 7, 20);
                w.bx(6, 0, 21, 7, 4, 21, l);
                w.bx(15, 0, 21, 16, 4, 21, l);
                w.elder(11, 2, 16);
            } else {
                w.bx(9, 3, 18, 13, 3, 20, l);
                w.bx(9, 0, 18, 9, 2, 18, l);
                w.bx(13, 0, 18, 13, 2, 18, l);
                for (const int x : {9, 13}) {
                    w.put(l, x, 6, 20);
                    w.put(lamp, x, 5, 20);
                    w.put(l, x, 4, 20);
                }
                w.bx(7, 3, 7, 15, 3, 14, l);
                for (const int x : {10, 12}) {
                    w.bx(x, 0, 10, x, 6, 10, l);
                    w.bx(x, 0, 12, x, 6, 12, l);
                    w.put(lamp, x, 0, 10);
                    w.put(lamp, x, 0, 12);
                    w.put(lamp, x, 4, 10);
                    w.put(lamp, x, 4, 12);
                }
                for (const int x : {8, 14}) {
                    w.bx(x, 0, 7, x, 2, 7, l);
                    w.bx(x, 0, 14, x, 2, 14, l);
                }
                w.bx(8, 3, 8, 8, 3, 13, k);
                w.bx(14, 3, 8, 14, 3, 13, k);
                w.elder(11, 5, 13);
            }
            break;
        }
    }
}

}  // namespace

// OceanMonumentPieces.MonumentBuilding: the rooms laid out on a 5 x 5 x 3 grid, some doors closed at random (each room still
// reaching the entrance), then fitted with room shapes from the largest down.
void MonumentPiece::build(LegacyRandomSource& random, int west, int north, int direction) {
    box = orientedBox(west, 39, north, direction, 58, 23, 58);
    frame = Frame::make(box, direction);
    std::array<int, 75> grid{};
    grid.fill(-1);
    const auto add = [&](int x, int y, int z) {
        const int i = roomIndex(x, y, z);
        grid[static_cast<std::size_t>(i)] = static_cast<int>(rooms.size());
        MonumentRoom r;
        r.index = i;
        rooms.push_back(r);
    };
    for (int x = 0; x < 5; ++x) {
        for (int z = 0; z < 4; ++z) add(x, 0, z);
    }
    for (int x = 0; x < 5; ++x) {
        for (int z = 0; z < 4; ++z) add(x, 1, z);
    }
    for (int x = 1; x < 4; ++x) {
        for (int z = 0; z < 2; ++z) add(x, 2, z);
    }
    Graph g{rooms};
    const int source = grid[static_cast<std::size_t>(roomIndex(2, 0, 0))];
    for (int x = 0; x < 5; ++x) {
        for (int z = 0; z < 5; ++z) {
            for (int y = 0; y < 3; ++y) {
                const int a = grid[static_cast<std::size_t>(roomIndex(x, y, z))];
                if (a < 0) continue;
                for (int d = 0; d < 6; ++d) {
                    const int nx = x + kSteps[d][0], ny = y + kSteps[d][1], nz = z + kSteps[d][2];
                    if (nx < 0 || nx >= 5 || nz < 0 || nz >= 5 || ny < 0 || ny >= 3) continue;
                    const int b = grid[static_cast<std::size_t>(roomIndex(nx, ny, nz))];
                    if (b >= 0) g.connect(a, nz == z ? d : kOpposite[d], b);  // (the game's grid runs z the other way)
                }
            }
        }
    }
    const auto addSpecial = [&](int index) {
        MonumentRoom r;
        r.index = index;
        rooms.push_back(r);
        return static_cast<int>(rooms.size()) - 1;
    };
    const int roof = addSpecial(1003), left = addSpecial(1001), right = addSpecial(1002);
    g.connect(grid[static_cast<std::size_t>(roomIndex(2, 2, 0))], UP, roof);
    g.connect(grid[static_cast<std::size_t>(roomIndex(0, 1, 0))], SOUTH, left);
    g.connect(grid[static_cast<std::size_t>(roomIndex(4, 1, 0))], SOUTH, right);
    g.claim(roof);
    g.claim(left);
    g.claim(right);
    rooms[static_cast<std::size_t>(source)].source = true;
    const int core = grid[static_cast<std::size_t>(roomIndex(random.nextInt(4), 0, 2))];
    const int ce = g.conn(core, EAST), cn = g.conn(core, NORTH), cu = g.conn(core, UP);
    const int cen = g.conn(ce, NORTH);
    for (const int r : {core, ce, cn, cen, cu, g.conn(ce, UP), g.conn(cn, UP), g.conn(cen, UP)}) g.claim(r);
    std::vector<int> defs;
    for (const int r : grid) {
        if (r < 0) continue;
        for (int d = 0; d < 6; ++d) rooms[static_cast<std::size_t>(r)].open[d] = rooms[static_cast<std::size_t>(r)].conn[d] >= 0;
        defs.push_back(r);
    }
    for (int d = 0; d < 6; ++d) rooms[static_cast<std::size_t>(roof)].open[d] = rooms[static_cast<std::size_t>(roof)].conn[d] >= 0;
    for (int i = static_cast<int>(defs.size()); i > 1; --i) std::swap(defs[static_cast<std::size_t>(i - 1)], defs[static_cast<std::size_t>(random.nextInt(i))]);
    int scan = 1;
    for (const int def : defs) {
        int closed = 0, attempts = 0;
        while (closed < 2 && attempts < 5) {
            ++attempts;
            const int f = random.nextInt(6);
            if (!rooms[static_cast<std::size_t>(def)].open[f]) continue;
            const int of = kOpposite[f];
            const int other = g.conn(def, f);
            rooms[static_cast<std::size_t>(def)].open[f] = false;
            rooms[static_cast<std::size_t>(other)].open[of] = false;
            const bool a = g.findSource(def, scan++);
            const bool ok = a && g.findSource(other, scan++);
            if (ok) {
                ++closed;
            } else {
                rooms[static_cast<std::size_t>(def)].open[f] = true;
                rooms[static_cast<std::size_t>(other)].open[of] = true;
            }
        }
    }
    defs.push_back(roof);
    defs.push_back(left);
    defs.push_back(right);
    g.claim(source);
    const auto child = [&](MonumentChild::Kind kind, int room, int w, int h, int d, int design = 0) {
        MonumentChild c;
        c.kind = kind;
        c.room = room;
        c.design = design;
        c.frame = Frame::make(roomBox(direction, rooms[static_cast<std::size_t>(room)].index, w, h, d), direction);
        children.push_back(c);
    };
    child(MonumentChild::Kind::Entry, source, 1, 1, 1);
    child(MonumentChild::Kind::Core, core, 2, 2, 2);
    for (const int def : defs) {
        if (g.claimed(def) || rooms[static_cast<std::size_t>(def)].index >= 75) continue;
        const auto free = [&](int r, int d) { return g.open(r, d) && !g.claimed(g.conn(r, d)); };
        if (free(def, EAST) && free(def, UP) && free(g.conn(def, EAST), UP)) {
            const int e = g.conn(def, EAST);
            for (const int r : {def, e, g.conn(def, UP), g.conn(e, UP)}) g.claim(r);
            child(MonumentChild::Kind::DoubleXY, def, 2, 2, 1);
        } else if (free(def, NORTH) && free(def, UP) && free(g.conn(def, NORTH), UP)) {
            const int n = g.conn(def, NORTH);
            for (const int r : {def, n, g.conn(def, UP), g.conn(n, UP)}) g.claim(r);
            child(MonumentChild::Kind::DoubleYZ, def, 1, 2, 2);
        } else if (free(def, NORTH)) {
            g.claim(def);
            g.claim(g.conn(def, NORTH));
            child(MonumentChild::Kind::DoubleZ, def, 1, 1, 2);
        } else if (free(def, EAST)) {
            g.claim(def);
            g.claim(g.conn(def, EAST));
            child(MonumentChild::Kind::DoubleX, def, 2, 1, 1);
        } else if (free(def, UP)) {
            g.claim(def);
            g.claim(g.conn(def, UP));
            child(MonumentChild::Kind::DoubleY, def, 1, 2, 1);
        } else if (!g.open(def, WEST) && !g.open(def, EAST) && !g.open(def, NORTH) && !g.open(def, SOUTH) && !g.open(def, UP)) {
            g.claim(def);
            child(MonumentChild::Kind::SimpleTop, def, 1, 1, 1);
        } else {
            g.claim(def);
            child(MonumentChild::Kind::Simple, def, 1, 1, 1, random.nextInt(3));
        }
    }
    const int ox = frame.wx(9, 22), oy = frame.wy(0), oz = frame.wz(9, 22);
    for (MonumentChild& c : children) {
        c.frame.box = c.frame.box.moved(ox, oy, oz);
    }
    const auto corners = [&](std::array<int, 3> a, std::array<int, 3> b) {
        return BoundingBox::fromCorners(frame.wx(a[0], a[2]), frame.wy(a[1]), frame.wz(a[0], a[2]), frame.wx(b[0], b[2]), frame.wy(b[1]), frame.wz(b[0], b[2]));
    };
    const int wingRandom = random.nextInt();
    const BoundingBox wings[2] = {corners({1, 1, 1}, {23, 8, 21}), corners({34, 1, 1}, {56, 8, 21})};
    for (int i = 0; i < 2; ++i) {
        MonumentChild c;
        c.kind = MonumentChild::Kind::Wing;
        c.design = static_cast<int>(static_cast<std::uint32_t>(wingRandom) + static_cast<std::uint32_t>(i)) & 1;
        c.room = source;
        c.frame = Frame::make(wings[i], direction);
        children.push_back(c);
    }
    MonumentChild pent;
    pent.kind = MonumentChild::Kind::Penthouse;
    pent.room = source;
    pent.frame = Frame::make(corners({22, 13, 22}, {35, 17, 35}), direction);
    children.push_back(pent);
}

void MonumentPiece::postProcess(const PieceWorld& pw) const {
    const StructureSystem::Impl& s = pw.s;
    const Palette p{s.block("prismarine"), s.block("prismarine_bricks"), s.block("dark_prismarine"), s.block("sea_lantern")};
    const W w{pw, frame, s.block("water"), s.block("air")};
    const int waterHeight = std::max(63, 64) - box.minY;
    w.wet(0, 0, 0, 58, waterHeight, 58);
    building(w, p);
    for (const MonumentChild& c : children) {
        if (c.frame.box.intersects(pw.chunkBox)) room(W{pw, c.frame, w.water, w.air}, p, c, rooms);
    }
}

bool monumentStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                       StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    if (def.kind != StructureSystem::Impl::Kind::Monument) return false;
    const int x = chunkX * 16 + 9, z = chunkZ * 16 + 9, y = 63, radius = 29;
    for (int qz = (z - radius) >> 2; qz <= (z + radius) >> 2; ++qz) {  // (#required_ocean_monument_surrounding all round)
        for (int qx = (x - radius) >> 2; qx <= (x + radius) >> 2; ++qx) {
            for (int qy = (y - radius) >> 2; qy <= (y + radius) >> 2; ++qy) {
                const BiomeId b = context.noiseBiome(qx, qy, qz);
                if (b >= s.monumentSurrounding.size() || !s.monumentSurrounding[b]) return false;
            }
        }
    }
    const int cx = chunkX * 16 + 8, cz = chunkZ * 16 + 8;
    stub = {cx, context.baseHeight(cx, cz, true) - 1, cz};
    const int direction = kHorizontalDirs[r.nextInt(4)];
    auto piece = std::make_unique<MonumentPiece>();
    piece->build(r, chunkX * 16 - 29, chunkZ * 16 - 29, direction);
    start.pieces.push_back(std::move(piece));
    return true;
}

}  // namespace falcon::sdetail
