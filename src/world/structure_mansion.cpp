// Woodland mansions (WoodlandMansionStructure, WoodlandMansionPieces; docs/horizon-parity-gaps.md §1.5). Horizon is a behaviour
// reference only (LGPL).

#include "structure_mansion.hpp"

namespace falcon::sdetail {

namespace {

constexpr int CORRIDOR_FLAG = 8388608, STAIRS_FLAG = 4194304, DOOR_FLAG = 2097152, ORIGIN_FLAG = 1048576;
constexpr int TYPE_MASK = 983040, ID_MASK = 65535, ROOM_1X1 = 65536, ROOM_1X2 = 131072, ROOM_2X2 = 262144;

// Directions as horizontal Dirs; rotations 0 none, 1 clockwise 90, 2 180, 3 counterclockwise 90.
int turn(int d, int rotation) {
    for (int i = 0; i < rotation; ++i) d = clockwise(d);
    return d;
}
int counterClockwise(int d) { return turn(d, 3); }
int addRotation(int a, int b) { return (a + b) & 3; }
std::array<int, 2> step2(int d) { return {kStep[d][0], kStep[d][2]}; }
std::array<int, 3> offset(std::array<int, 3> p, int d, int n) { return {p[0] + kStep[d][0] * n, p[1] + kStep[d][1] * n, p[2] + kStep[d][2] * n}; }
std::array<int, 3> up(std::array<int, 3> p, int n) { return {p[0], p[1] + n, p[2]}; }
std::array<int, 3> rel(std::array<int, 3> p, int rotation, int d, int n) { return offset(p, turn(d, rotation), n); }

struct Grid {  // WoodlandMansionPieces.SimpleGrid
    std::vector<int> cells;
    int width = 0, height = 0, outside = 0;
    Grid() = default;
    Grid(int w, int h, int o) : cells(static_cast<std::size_t>(w * h), 0), width(w), height(h), outside(o) {}
    void set(int x, int y, int v) {
        if (x >= 0 && x < width && y >= 0 && y < height) cells[static_cast<std::size_t>(x * height + y)] = v;
    }
    void fill(int x0, int y0, int x1, int y1, int v) {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) set(x, y, v);
        }
    }
    [[nodiscard]] int get(int x, int y) const { return x >= 0 && x < width && y >= 0 && y < height ? cells[static_cast<std::size_t>(x * height + y)] : outside; }
    void setIf(int x, int y, int ifValue, int v) {
        if (get(x, y) == ifValue) set(x, y, v);
    }
    [[nodiscard]] bool edgesTo(int x, int y, int v) const { return get(x - 1, y) == v || get(x + 1, y) == v || get(x, y + 1) == v || get(x, y - 1) == v; }
};
bool isHouse(const Grid& g, int x, int y) {
    const int v = g.get(x, y);
    return v >= 1 && v <= 4;
}
int from2d(int v) {
    static constexpr int kDirs2d[4] = {kSouth, kWest, kNorth, kEast};
    return kDirs2d[v & 3];
}

void corridor(Grid& g, LegacyRandomSource& r, int x, int y, int heading, int depth) {
    if (depth <= 0) return;
    const auto h = step2(heading);
    g.set(x, y, 1);
    g.setIf(x + h[0], y + h[1], 0, 1);
    for (int attempt = 0; attempt < 8; ++attempt) {
        const int next = from2d(r.nextInt(4));
        if (next == (heading ^ 1) || (next == kEast && r.nextBoolean())) continue;
        const int nx = x + h[0], ny = y + h[1];
        const auto d = step2(next);
        if (g.get(nx + d[0], ny + d[1]) == 0 && g.get(nx + d[0] * 2, ny + d[1] * 2) == 0) {
            corridor(g, r, x + h[0] + d[0], y + h[1] + d[1], next, depth - 1);
            break;
        }
    }
    const auto c = step2(clockwise(heading)), a = step2(counterClockwise(heading));
    g.setIf(x + c[0], y + c[1], 0, 2);
    g.setIf(x + a[0], y + a[1], 0, 2);
    g.setIf(x + h[0] + c[0], y + h[1] + c[1], 0, 2);
    g.setIf(x + h[0] + a[0], y + h[1] + a[1], 0, 2);
    g.setIf(x + h[0] * 2, y + h[1] * 2, 0, 2);
    g.setIf(x + c[0] * 2, y + c[1] * 2, 0, 2);
    g.setIf(x + a[0] * 2, y + a[1] * 2, 0, 2);
}

bool cleanEdges(Grid& g) {
    bool touched = false;
    for (int y = 0; y < g.height; ++y) {
        for (int x = 0; x < g.width; ++x) {
            if (g.get(x, y) != 0) continue;
            const auto house = [&](int px, int py) { return isHouse(g, px, py) ? 1 : 0; };
            const int direct = house(x + 1, y) + house(x - 1, y) + house(x, y + 1) + house(x, y - 1);
            if (direct >= 3) {
                g.set(x, y, 2);
                touched = true;
            } else if (direct == 2 && house(x + 1, y + 1) + house(x - 1, y + 1) + house(x + 1, y - 1) + house(x - 1, y - 1) <= 1) {
                g.set(x, y, 2);
                touched = true;
            }
        }
    }
    return touched;
}

void identifyRooms(const Grid& from, Grid& rooms, LegacyRandomSource& r) {
    std::vector<std::pair<int, int>> positions;
    for (int y = 0; y < from.height; ++y) {
        for (int x = 0; x < from.width; ++x) {
            if (from.get(x, y) == 2) positions.emplace_back(x, y);
        }
    }
    for (int i = static_cast<int>(positions.size()); i > 1; --i) std::swap(positions[static_cast<std::size_t>(i - 1)], positions[static_cast<std::size_t>(r.nextInt(i))]);
    int id = 10;
    for (const auto& [x, y] : positions) {
        if (rooms.get(x, y) != 0) continue;
        int x0 = x, x1 = x, y0 = y, y1 = y, kind = ROOM_1X1;
        const auto free = [&](int dx, int dy) { return rooms.get(x + dx, y + dy) == 0 && from.get(x + dx, y + dy) == 2; };
        if (free(1, 0) && free(0, 1) && free(1, 1)) ++x1, ++y1, kind = ROOM_2X2;
        else if (free(-1, 0) && free(0, 1) && free(-1, 1)) --x0, ++y1, kind = ROOM_2X2;
        else if (free(-1, 0) && free(0, -1) && free(-1, -1)) --x0, --y0, kind = ROOM_2X2;
        else if (free(1, 0)) ++x1, kind = ROOM_1X2;
        else if (free(0, 1)) ++y1, kind = ROOM_1X2;
        else if (free(-1, 0)) --x0, kind = ROOM_1X2;
        else if (free(0, -1)) --y0, kind = ROOM_1X2;
        int doorX = r.nextBoolean() ? x0 : x1;
        int doorY = r.nextBoolean() ? y0 : y1;
        int door = DOOR_FLAG;
        const auto swap = [](int v, int a, int b) { return v == a ? b : a; };
        if (!from.edgesTo(doorX, doorY, 1)) {
            doorX = swap(doorX, x0, x1);
            doorY = swap(doorY, y0, y1);
            if (!from.edgesTo(doorX, doorY, 1)) {
                doorY = swap(doorY, y0, y1);
                if (!from.edgesTo(doorX, doorY, 1)) {
                    doorX = swap(doorX, x0, x1);
                    doorY = swap(doorY, y0, y1);
                    if (!from.edgesTo(doorX, doorY, 1)) {
                        door = 0;
                        doorX = x0;
                        doorY = y0;
                    }
                }
            }
        }
        for (int ry = y0; ry <= y1; ++ry) {
            for (int rx = x0; rx <= x1; ++rx) rooms.set(rx, ry, rx == doorX && ry == doorY ? (ORIGIN_FLAG | door | kind | id) : (kind | id));
        }
        ++id;
    }
}

struct MansionGrid {  // WoodlandMansionPieces.MansionGrid
    Grid base, third;
    std::array<Grid, 3> rooms;
    int entranceX = 7, entranceY = 4;

    explicit MansionGrid(LegacyRandomSource& r) {
        const int ex = entranceX, ey = entranceY;
        base = Grid(11, 11, 5);
        base.fill(ex, ey, ex + 1, ey + 1, 3);
        base.fill(ex - 1, ey, ex - 1, ey + 1, 2);
        base.fill(ex + 2, ey - 2, ex + 3, ey + 3, 5);
        base.fill(ex + 1, ey - 2, ex + 1, ey - 1, 1);
        base.fill(ex + 1, ey + 2, ex + 1, ey + 3, 1);
        base.set(ex - 1, ey - 1, 1);
        base.set(ex - 1, ey + 2, 1);
        base.fill(0, 0, 11, 1, 5);
        base.fill(0, 9, 11, 11, 5);
        corridor(base, r, ex, ey - 2, kWest, 6);
        corridor(base, r, ex, ey + 3, kWest, 6);
        corridor(base, r, ex - 2, ey - 1, kWest, 3);
        corridor(base, r, ex - 2, ey + 2, kWest, 3);
        while (cleanEdges(base)) {
        }
        for (Grid& g : rooms) g = Grid(11, 11, 5);
        identifyRooms(base, rooms[0], r);
        identifyRooms(base, rooms[1], r);
        rooms[0].fill(ex + 1, ey, ex + 1, ey + 1, CORRIDOR_FLAG);
        rooms[1].fill(ex + 1, ey, ex + 1, ey + 1, CORRIDOR_FLAG);
        third = Grid(base.width, base.height, 5);
        setupThirdFloor(r);
        identifyRooms(third, rooms[2], r);
    }
    [[nodiscard]] bool isRoomId(int x, int y, int floor, int id) const { return (rooms[static_cast<std::size_t>(floor)].get(x, y) & ID_MASK) == id; }
    [[nodiscard]] int roomDirection1x2(int x, int y, int floor, int id) const {
        for (const int d : kHorizontalDirs) {
            const auto s = step2(d);
            if (isRoomId(x + s[0], y + s[1], floor, id)) return d;
        }
        return -1;
    }
    void setupThirdFloor(LegacyRandomSource& r) {
        std::vector<std::pair<int, int>> potential;
        for (int y = 0; y < third.height; ++y) {
            for (int x = 0; x < third.width; ++x) {
                const int data = rooms[1].get(x, y);
                if ((data & TYPE_MASK) == ROOM_1X2 && (data & DOOR_FLAG) == DOOR_FLAG) potential.emplace_back(x, y);
            }
        }
        const int w = third.width, h = third.height;
        if (potential.empty()) {
            third.fill(0, 0, w, h, 5);
            return;
        }
        const auto [rx, ry] = potential[static_cast<std::size_t>(r.nextInt(static_cast<int>(potential.size())))];
        const int data = rooms[1].get(rx, ry);
        rooms[1].set(rx, ry, data | STAIRS_FLAG);
        const int dir = roomDirection1x2(rx, ry, 1, data & ID_MASK);
        if (dir < 0) return;
        const auto s = step2(dir);
        const int ex = rx + s[0], ey = ry + s[1];
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (!isHouse(base, x, y)) {
                    third.set(x, y, 5);
                } else if (x == rx && y == ry) {
                    third.set(x, y, 3);
                } else if (x == ex && y == ey) {
                    third.set(x, y, 3);
                    rooms[2].set(x, y, CORRIDOR_FLAG);
                }
            }
        }
        std::vector<int> corridors;
        for (const int d : kHorizontalDirs) {
            const auto t = step2(d);
            if (third.get(ex + t[0], ey + t[1]) == 0) corridors.push_back(d);
        }
        if (corridors.empty()) {
            third.fill(0, 0, w, h, 5);
            rooms[1].set(rx, ry, data);
        } else {
            const int d = corridors[static_cast<std::size_t>(r.nextInt(static_cast<int>(corridors.size())))];
            const auto t = step2(d);
            corridor(third, r, ex + t[0], ey + t[1], d, 4);
            while (cleanEdges(third)) {
            }
        }
    }
};

struct PieceSpec {
    std::string name;
    std::array<int, 3> position;
    int rotation, mirror;  // mirror: 0 none, 1 left-right, 2 front-back
};

// WoodlandMansionPieces.MansionPiecePlacer.
struct Placer {
    LegacyRandomSource& r;
    std::vector<PieceSpec> pieces;
    int startX = 0, startY = 0;
    struct Placement {
        std::array<int, 3> position;
        int rotation;
        const char* wall;
    };

    void add(std::string name, std::array<int, 3> pos, int rotation, int mirror = 0) { pieces.push_back({std::move(name), pos, rotation, mirror}); }
    [[nodiscard]] std::array<int, 3> gridPos(std::array<int, 3> origin, int rotation, int x, int y, int east) const {
        return rel(rel(origin, rotation, kSouth, 8 + (y - startY) * 8), rotation, kEast, east + (x - startX) * 8);
    }
    std::string roomName(int floor, const std::string& kind, bool stairs) {
        const auto n = [&](int b) { return std::to_string(r.nextInt(b) + 1); };
        if (floor == 0) {
            if (kind == "1x1") return "1x1_a" + n(5);
            if (kind == "1x1s") return "1x1_as" + n(4);
            if (kind == "side") return "1x2_a" + n(9);
            if (kind == "front") return "1x2_b" + n(5);
            if (kind == "1x2s") return "1x2_s" + n(2);
            if (kind == "2x2") return "2x2_a" + n(4);
            return "2x2_s1";
        }
        if (kind == "1x1") return "1x1_b" + n(5);
        if (kind == "1x1s") return "1x1_as" + n(4);
        if (kind == "side") return stairs ? std::string("1x2_c_stairs") : "1x2_c" + n(4);
        if (kind == "front") return stairs ? std::string("1x2_d_stairs") : "1x2_d" + n(5);
        if (kind == "1x2s") return "1x2_se" + n(1);
        if (kind == "2x2") return "2x2_b" + n(5);
        return "2x2_s1";
    }
    void wallPiece(Placement& data) {
        add(data.wall, rel(data.position, data.rotation, kEast, 7), data.rotation);
        data.position = rel(data.position, data.rotation, kSouth, 8);
    }
    void outerWalls(Placement& data, const Grid& grid, int direction, int sx, int sy, int ex, int ey) {
        int gx = sx, gy = sy, dir = direction;
        const int startDir = direction;
        for (;;) {
            const auto d = step2(dir), c = step2(counterClockwise(dir));
            const bool innerCorner = isHouse(grid, gx + d[0] + c[0], gy + d[1] + c[1]);
            if (!isHouse(grid, gx + d[0], gy + d[1])) {
                data.position = rel(data.position, data.rotation, kSouth, -1);
                add("wall_corner", data.position, data.rotation);
                data.position = rel(data.position, data.rotation, kSouth, -7);
                data.position = rel(data.position, data.rotation, kWest, -6);
                data.rotation = addRotation(data.rotation, 1);
                dir = clockwise(dir);
                if (gx != ex || gy != ey || startDir != dir) wallPiece(data);
            } else if (innerCorner) {
                data.position = rel(data.position, data.rotation, kSouth, 6);
                data.position = rel(data.position, data.rotation, kEast, 8);
                data.rotation = addRotation(data.rotation, 3);
                gx += d[0];
                gy += d[1];
                dir = counterClockwise(dir);
            } else {
                gx += d[0];
                gy += d[1];
                if (gx != ex || gy != ey || startDir != dir) wallPiece(data);
            }
            if (gx == ex && gy == ey && startDir == dir) break;
        }
    }
    void roof(std::array<int, 3> origin, int rotation, const Grid& grid, const Grid* above) {
        const int cw90 = addRotation(rotation, 1), cw180 = addRotation(rotation, 2), ccw90 = addRotation(rotation, 3);
        for (int y = 0; y < grid.height; ++y) {
            for (int x = 0; x < grid.width; ++x) {
                const auto pos = gridPos(origin, rotation, x, y, 0);
                if (!isHouse(grid, x, y) || (above != nullptr && isHouse(*above, x, y))) continue;
                add("roof", up(pos, 3), rotation);
                if (!isHouse(grid, x + 1, y)) add("roof_front", rel(pos, rotation, kEast, 6), rotation);
                if (!isHouse(grid, x - 1, y)) add("roof_front", rel(rel(pos, rotation, kEast, 0), rotation, kSouth, 7), cw180);
                if (!isHouse(grid, x, y - 1)) add("roof_front", rel(pos, rotation, kWest, 1), ccw90);
                if (!isHouse(grid, x, y + 1)) add("roof_front", rel(rel(pos, rotation, kEast, 6), rotation, kSouth, 6), cw90);
            }
        }
        if (above != nullptr) {
            for (int y = 0; y < grid.height; ++y) {
                for (int x = 0; x < grid.width; ++x) {
                    const auto pos = gridPos(origin, rotation, x, y, 0);
                    if (!(isHouse(grid, x, y) && isHouse(*above, x, y))) continue;
                    if (!isHouse(grid, x + 1, y)) add("small_wall", rel(pos, rotation, kEast, 7), rotation);
                    if (!isHouse(grid, x - 1, y)) add("small_wall", rel(rel(pos, rotation, kWest, 1), rotation, kSouth, 6), cw180);
                    if (!isHouse(grid, x, y - 1)) add("small_wall", rel(rel(pos, rotation, kWest, 0), rotation, kNorth, 1), ccw90);
                    if (!isHouse(grid, x, y + 1)) add("small_wall", rel(rel(pos, rotation, kEast, 6), rotation, kSouth, 7), cw90);
                    if (!isHouse(grid, x + 1, y)) {
                        if (!isHouse(grid, x, y - 1)) add("small_wall_corner", rel(rel(pos, rotation, kEast, 7), rotation, kNorth, 2), rotation);
                        if (!isHouse(grid, x, y + 1)) add("small_wall_corner", rel(rel(pos, rotation, kEast, 8), rotation, kSouth, 7), cw90);
                    }
                    if (!isHouse(grid, x - 1, y)) {
                        if (!isHouse(grid, x, y - 1)) add("small_wall_corner", rel(rel(pos, rotation, kWest, 2), rotation, kNorth, 1), ccw90);
                        if (!isHouse(grid, x, y + 1)) add("small_wall_corner", rel(rel(pos, rotation, kWest, 1), rotation, kSouth, 8), cw180);
                    }
                }
            }
        }
        for (int y = 0; y < grid.height; ++y) {
            for (int x = 0; x < grid.width; ++x) {
                const auto pos = gridPos(origin, rotation, x, y, 0);
                if (!isHouse(grid, x, y) || (above != nullptr && isHouse(*above, x, y))) continue;
                if (!isHouse(grid, x + 1, y)) {
                    const auto p2 = rel(pos, rotation, kEast, 6);
                    if (!isHouse(grid, x, y + 1)) add("roof_corner", rel(p2, rotation, kSouth, 6), rotation);
                    else if (isHouse(grid, x + 1, y + 1)) add("roof_inner_corner", rel(p2, rotation, kSouth, 5), rotation);
                    if (!isHouse(grid, x, y - 1)) add("roof_corner", p2, ccw90);
                    else if (isHouse(grid, x + 1, y - 1)) add("roof_inner_corner", rel(rel(pos, rotation, kEast, 9), rotation, kNorth, 2), cw90);
                }
                if (!isHouse(grid, x - 1, y)) {
                    const auto p2 = rel(rel(pos, rotation, kEast, 0), rotation, kSouth, 0);
                    if (!isHouse(grid, x, y + 1)) add("roof_corner", rel(p2, rotation, kSouth, 6), cw90);
                    else if (isHouse(grid, x - 1, y + 1)) add("roof_inner_corner", rel(rel(p2, rotation, kSouth, 8), rotation, kWest, 3), ccw90);
                    if (!isHouse(grid, x, y - 1)) add("roof_corner", p2, cw180);
                    else if (isHouse(grid, x - 1, y - 1)) add("roof_inner_corner", rel(p2, rotation, kSouth, 1), cw180);
                }
            }
        }
    }
    void room1x1(std::array<int, 3> roomPos, int rotation, int door, int floor) {
        int pieceRot = 0;
        std::string name = roomName(floor, "1x1", false);
        if (door != kEast) {
            if (door == kNorth) pieceRot = 3;
            else if (door == kWest) pieceRot = 2;
            else if (door == kSouth) pieceRot = 1;
            else name = roomName(floor, "1x1s", false);
        }
        std::array<int, 3> o = pieceRot == 3 ? std::array<int, 3>{1, 0, 6} : pieceRot == 1 ? std::array<int, 3>{7, 0, 0} : pieceRot == 2 ? std::array<int, 3>{7, 0, 6} : std::array<int, 3>{1, 0, 0};
        pieceRot = addRotation(pieceRot, rotation);
        if (rotation == 1) o = {-o[2], o[1], o[0]};
        else if (rotation == 2) o = {-o[0], o[1], -o[2]};
        else if (rotation == 3) o = {o[2], o[1], -o[0]};
        add(name, {roomPos[0] + o[0], roomPos[1], roomPos[2] + o[2]}, pieceRot);
    }
    void room1x2(std::array<int, 3> roomPos, int rotation, int room, int door, int floor, bool stairs) {
        const auto at = [&](int east, int south) { return rel(rel(roomPos, rotation, kEast, east), rotation, kSouth, south); };
        const auto rr = [&](int r) { return addRotation(rotation, r); };
        const char* kind = nullptr;
        std::array<int, 3> pos{};
        int rot = rotation, mirror = 0;
        if (door == kEast && room == kSouth) kind = "side", pos = at(1, 0);
        else if (door == kEast && room == kNorth) kind = "side", pos = at(1, 6), mirror = 1;
        else if (door == kWest && room == kNorth) kind = "side", pos = at(7, 6), rot = rr(2);
        else if (door == kWest && room == kSouth) kind = "side", pos = at(7, 0), mirror = 2;
        else if (door == kSouth && room == kEast) kind = "side", pos = at(1, 0), rot = rr(1), mirror = 1;
        else if (door == kSouth && room == kWest) kind = "side", pos = at(7, 0), rot = rr(1);
        else if (door == kNorth && room == kWest) kind = "side", pos = at(7, 6), rot = rr(1), mirror = 2;
        else if (door == kNorth && room == kEast) kind = "side", pos = at(1, 6), rot = rr(3);
        else if (door == kSouth && room == kNorth) kind = "front", pos = at(1, -8);
        else if (door == kNorth && room == kSouth) kind = "front", pos = at(7, 14), rot = rr(2);
        else if (door == kWest && room == kEast) kind = "front", pos = at(15, 0), rot = rr(1);
        else if (door == kEast && room == kWest) kind = "front", pos = at(-7, 6), rot = rr(3);
        else if (door == kUp && room == kEast) kind = "1x2s", pos = at(15, 0), rot = rr(1);
        else if (door == kUp && room == kSouth) kind = "1x2s", pos = at(1, 0);
        else return;
        add(roomName(floor, kind, stairs), pos, rot, mirror);
    }
    void room2x2(std::array<int, 3> roomPos, int rotation, int room, int door, int floor) {
        const auto rr = [&](int r) { return addRotation(rotation, r); };
        int east = 0, south = 0, rot = rotation, mirror = 0;
        if (door == kEast && room == kSouth) east = -7, south = 0;
        else if (door == kEast && room == kNorth) east = -7, south = 6, mirror = 1;
        else if (door == kNorth && room == kEast) east = 1, south = 14, rot = rr(3);
        else if (door == kNorth && room == kWest) east = 7, south = 14, rot = rr(3), mirror = 1;
        else if (door == kSouth && room == kWest) east = 7, south = -8, rot = rr(1);
        else if (door == kSouth && room == kEast) east = 1, south = -8, rot = rr(1), mirror = 1;
        else if (door == kWest && room == kNorth) east = 15, south = 6, rot = rr(2);
        else if (door == kWest && room == kSouth) east = 15, south = 0, mirror = 2;
        add(roomName(floor, "2x2", false), rel(rel(roomPos, rotation, kEast, east), rotation, kSouth, south), rot, mirror);
    }

    void create(std::array<int, 3> origin, int rotation, const MansionGrid& m) {
        Placement data{origin, rotation, "wall_flat"};
        add("entrance", offset(data.position, turn(kWest, rotation), 9), rotation);
        data.position = rel(data.position, rotation, kSouth, 16);
        Placement second{up(data.position, 8), data.rotation, "wall_window"};
        const Grid& base = m.base;
        const Grid& third = m.third;
        startX = m.entranceX + 1;
        startY = m.entranceY + 1;
        const int endX = m.entranceX + 1, endY = m.entranceY;
        outerWalls(data, base, kSouth, startX, startY, endX, endY);
        outerWalls(second, base, kSouth, startX, startY, endX, endY);
        Placement thirdData{up(data.position, 19), data.rotation, "wall_window"};
        bool found = false;
        for (int y = 0; y < third.height && !found; ++y) {
            for (int x = third.width - 1; x >= 0; --x) {
                if (!isHouse(third, x, y)) continue;
                thirdData.position = gridPos(thirdData.position, rotation, x, y, 0);
                wallPiece(thirdData);
                outerWalls(thirdData, third, kSouth, x, y, x, y);
                found = true;
                break;
            }
        }
        roof(up(origin, 16), rotation, base, &third);
        roof(up(origin, 27), rotation, third, nullptr);
        for (int floor = 0; floor < 3; ++floor) {
            const auto floorOrigin = up(origin, 8 * floor + (floor == 2 ? 3 : 0));
            const Grid& rooms = m.rooms[static_cast<std::size_t>(floor)];
            const Grid& grid = floor == 2 ? third : base;
            const char* southPiece = floor == 0 ? "carpet_south_1" : "carpet_south_2";
            const char* westPiece = floor == 0 ? "carpet_west_1" : "carpet_west_2";
            const auto isCorridor = [&](int x, int y) { return grid.get(x, y) == 1 || (rooms.get(x, y) & CORRIDOR_FLAG) == CORRIDOR_FLAG; };
            for (int y = 0; y < grid.height; ++y) {
                for (int x = 0; x < grid.width; ++x) {
                    if (grid.get(x, y) != 1) continue;
                    const auto pos = gridPos(floorOrigin, rotation, x, y, 0);
                    add("corridor_floor", pos, rotation);
                    if (isCorridor(x, y - 1)) add("carpet_north", up(rel(pos, rotation, kEast, 1), 1), rotation);
                    if (isCorridor(x + 1, y)) add("carpet_east", up(rel(rel(pos, rotation, kSouth, 1), rotation, kEast, 5), 1), rotation);
                    if (isCorridor(x, y + 1)) add(southPiece, rel(rel(pos, rotation, kSouth, 5), rotation, kWest, 1), rotation);
                    if (isCorridor(x - 1, y)) add(westPiece, rel(rel(pos, rotation, kWest, 1), rotation, kNorth, 1), rotation);
                }
            }
            const char* wall = floor == 0 ? "indoors_wall_1" : "indoors_wall_2";
            const char* doorName = floor == 0 ? "indoors_door_1" : "indoors_door_2";
            for (int y = 0; y < grid.height; ++y) {
                for (int x = 0; x < grid.width; ++x) {
                    bool thirdStart = floor == 2 && grid.get(x, y) == 3;
                    if (grid.get(x, y) != 2 && !thirdStart) continue;
                    const int data2 = rooms.get(x, y);
                    const int kind = data2 & TYPE_MASK, id = data2 & ID_MASK;
                    thirdStart = thirdStart && (data2 & CORRIDOR_FLAG) == CORRIDOR_FLAG;
                    std::vector<int> doors;
                    if ((data2 & DOOR_FLAG) == DOOR_FLAG) {
                        for (const int d : kHorizontalDirs) {
                            const auto s = step2(d);
                            if (grid.get(x + s[0], y + s[1]) == 1) doors.push_back(d);
                        }
                    }
                    int doorDir = -1;
                    if (!doors.empty()) doorDir = doors[static_cast<std::size_t>(r.nextInt(static_cast<int>(doors.size())))];
                    else if ((data2 & ORIGIN_FLAG) == ORIGIN_FLAG) doorDir = kUp;
                    const auto roomPos = gridPos(floorOrigin, rotation, x, y, -1);
                    const auto pick = [&](int d) { return doorDir == d ? doorName : wall; };
                    if (isHouse(grid, x - 1, y) && !m.isRoomId(x - 1, y, floor, id)) add(pick(kWest), roomPos, rotation);
                    if (grid.get(x + 1, y) == 1 && !thirdStart) add(pick(kEast), rel(roomPos, rotation, kEast, 8), rotation);
                    const int cw90 = addRotation(rotation, 1);
                    if (isHouse(grid, x, y + 1) && !m.isRoomId(x, y + 1, floor, id)) add(pick(kSouth), rel(rel(roomPos, rotation, kSouth, 7), rotation, kEast, 7), cw90);
                    if (grid.get(x, y - 1) == 1 && !thirdStart) add(pick(kNorth), rel(rel(roomPos, rotation, kNorth, 1), rotation, kEast, 7), cw90);
                    if (kind == ROOM_1X1) {
                        room1x1(roomPos, rotation, doorDir, floor);
                    } else if (kind == ROOM_1X2 && doorDir >= 0) {
                        const int roomDir = m.roomDirection1x2(x, y, floor, id);
                        if (roomDir >= 0) room1x2(roomPos, rotation, roomDir, doorDir, floor, (data2 & STAIRS_FLAG) == STAIRS_FLAG);
                    } else if (kind == ROOM_2X2 && doorDir >= 0 && doorDir != kUp) {
                        int roomDir = clockwise(doorDir);
                        const auto s = step2(roomDir);
                        if (!m.isRoomId(x + s[0], y + s[1], floor, id)) roomDir ^= 1;
                        room2x2(roomPos, rotation, roomDir, doorDir, floor);
                    } else if (kind == ROOM_2X2 && doorDir == kUp) {
                        add(roomName(floor, "2x2s", false), rel(roomPos, rotation, kEast, 1), rotation);
                    }
                }
            }
        }
    }
};

}  // namespace

bool mansionStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                      StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    if (def.kind != StructureSystem::Impl::Kind::Mansion) return false;
    const int x = chunkX * 16 + 7, z = chunkZ * 16 + 7;
    const int rotation = r.nextInt(4);
    const int sx = rotation == 0 || rotation == 3 ? 5 : -5, sz = rotation == 0 || rotation == 1 ? 5 : -5;
    const auto first = [&](int px, int pz) { return context.baseHeight(px, pz, false) - 1; };
    const int y = std::min({first(x, z), first(x, z + sz), first(x + sx, z), first(x + sx, z + sz)});
    if (y < 60) return false;
    stub = {x, y, z};
    MansionGrid grid(r);
    Placer placer{r, {}};
    placer.create({x, y, z}, rotation, grid);
    for (const PieceSpec& p : placer.pieces) {
        auto piece = makeTemplatePiece(s, "minecraft:wmp", "minecraft:woodland_mansion/" + p.name, p.position, p.rotation, p.mirror, {0, 0, 0});
        piece->handler = TemplatePiece::Handler::Mansion;
        piece->ignore = {"structure_block"};
        start.pieces.push_back(std::move(piece));
    }
    return true;
}

// WoodlandMansionStructure.afterPlace: cobblestone down from under the mansion to the ground.
void mansionAfterPlace(const PieceWorld& w, const StructureStart& start) {
    if (start.pieces.empty()) return;
    BoundingBox all = start.pieces[0]->box;
    for (const auto& p : start.pieces) all.encapsulate(p->box);
    const int yStart = all.minY;
    const Block cobble = w.s.block("cobblestone");
    for (int x = w.chunkBox.minX; x <= w.chunkBox.maxX; ++x) {
        for (int z = w.chunkBox.minZ; z <= w.chunkBox.maxZ; ++z) {
            if (w.s.isAir(w.get(x, yStart, z)) || !all.isInside(x, yStart, z)) continue;
            bool inPiece = false;
            for (const auto& p : start.pieces) inPiece = inPiece || p->box.isInside(x, yStart, z);
            if (!inPiece) continue;
            for (int y = yStart - 1; y > kMinY; --y) {
                const Block b = w.get(x, y, z);
                if (!w.s.isAir(b) && !w.s.isLiquid(b)) break;
                w.set(x, y, z, cobble);
            }
        }
    }
}

}  // namespace falcon::sdetail
