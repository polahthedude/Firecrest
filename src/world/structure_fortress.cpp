// Nether fortresses (NetherFortressStructure, NetherFortressPieces; docs/horizon-parity-gaps.md §1.5).
// Horizon is a behaviour reference only (LGPL).

#include "structure_fortress.hpp"

namespace falcon::sdetail {
namespace {

enum class Kind {
    BridgeStraight, BridgeCrossing, RoomCrossing, StairsRoom, MonsterThrone, CastleEntrance, SmallCorridor, SmallCorridorCrossing,
    SmallCorridorRightTurn, SmallCorridorLeftTurn, CorridorStairs, CorridorTBalcony, StalkRoom, BridgeEndFiller, Start
};

struct Weight {
    Kind kind;
    int weight, max;
    bool inRow;
    int count = 0;
};

BoundingBox orientBox(const std::array<int, 3>& p, std::array<int, 3> o, std::array<int, 3> s, int d) {  // BoundingBox.orientBox
    const int x = p[0], y = p[1], z = p[2];
    switch (d) {
        case kNorth: return {x + o[0], y + o[1], z - s[2] + 1 + o[2], x + s[0] - 1 + o[0], y + s[1] - 1 + o[1], z + o[2]};
        case kWest: return {x - s[2] + 1 + o[2], y + o[1], z + o[0], x + o[2], y + s[1] - 1 + o[1], z + s[0] - 1 + o[0]};
        case kEast: return {x + o[2], y + o[1], z + o[0], x + s[2] - 1 + o[2], y + s[1] - 1 + o[1], z + s[0] - 1 + o[0]};
        default: return {x + o[0], y + o[1], z + o[2], x + s[0] - 1 + o[0], y + s[1] - 1 + o[1], z + s[2] - 1 + o[2]};
    }
}

class FortressPiece : public LegacyPiece {
public:
    Kind kind = Kind::Start;
    int seed = 0;       // BridgeEndFiller.selfSeed
    bool chest = false;  // the corridor turns: isNeedingChest
    [[nodiscard]] const char* id() const override {
        switch (kind) {
            case Kind::Start:
            case Kind::BridgeCrossing: return "minecraft:nebcr";  // (the start is saved as a bridge crossing)
            case Kind::BridgeEndFiller: return "minecraft:nebef";
            case Kind::BridgeStraight: return "minecraft:nebs";
            case Kind::CorridorStairs: return "minecraft:neccs";
            case Kind::CorridorTBalcony: return "minecraft:nectb";
            case Kind::CastleEntrance: return "minecraft:nece";
            case Kind::SmallCorridorCrossing: return "minecraft:nescsc";
            case Kind::SmallCorridorLeftTurn: return "minecraft:nesclt";
            case Kind::SmallCorridor: return "minecraft:nesc";
            case Kind::SmallCorridorRightTurn: return "minecraft:nescrt";
            case Kind::StalkRoom: return "minecraft:necsr";
            case Kind::MonsterThrone: return "minecraft:nemt";
            case Kind::RoomCrossing: return "minecraft:nerc";
            case Kind::StairsRoom: return "minecraft:nesr";
        }
        return "";
    }
    void postProcess(const PieceWorld& w) const override;

private:
    void fill(const PieceWorld& w, const std::array<int, 6>& b, Block s) const { frame.box3(w, b[0], b[1], b[2], b[3], b[4], b[5], s, s, false); }
    void columns(const PieceWorld& w, Block s, int x0, int x1, int z0, int z1) const {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) frame.fillColumnDown(w, s, x, -1, z);
        }
    }
};

class Builder {
public:
    explicit Builder(LegacyRandomSource& r) : r_(r) {}
    std::vector<std::unique_ptr<FortressPiece>> pieces;
    std::vector<Weight> bridge = {{Kind::BridgeStraight, 30, 0, true},  {Kind::BridgeCrossing, 10, 4, false}, {Kind::RoomCrossing, 10, 4, false},
                                  {Kind::StairsRoom, 10, 3, false},     {Kind::MonsterThrone, 5, 2, false},   {Kind::CastleEntrance, 5, 1, false}};
    std::vector<Weight> castle = {{Kind::SmallCorridor, 25, 0, true},          {Kind::SmallCorridorCrossing, 15, 5, false}, {Kind::SmallCorridorRightTurn, 5, 10, false},
                                  {Kind::SmallCorridorLeftTurn, 5, 10, false}, {Kind::CorridorStairs, 10, 3, true},         {Kind::CorridorTBalcony, 7, 2, false},
                                  {Kind::StalkRoom, 5, 2, false}};
    int previous = -1;
    std::vector<std::size_t> pending;

    static std::unique_ptr<FortressPiece> make(Kind kind, const BoundingBox& b, int d, int depth) {
        auto p = std::make_unique<FortressPiece>();
        p->kind = kind;
        p->box = b;
        p->frame = Frame::make(b, d);
        p->depth = depth;
        return p;
    }
    std::unique_ptr<FortressPiece> create(Kind kind, const std::array<int, 3>& foot, int d, int depth) {
        std::array<int, 3> offset{}, size{};
        switch (kind) {
            case Kind::BridgeStraight: offset = {-1, -3, 0}, size = {5, 10, 19}; break;
            case Kind::BridgeCrossing: offset = {-8, -3, 0}, size = {19, 10, 19}; break;
            case Kind::RoomCrossing: offset = {-2, 0, 0}, size = {7, 9, 7}; break;
            case Kind::StairsRoom: offset = {-2, 0, 0}, size = {7, 11, 7}; break;
            case Kind::MonsterThrone: offset = {-2, 0, 0}, size = {7, 8, 9}; break;
            case Kind::CastleEntrance:
            case Kind::StalkRoom: offset = {-5, -3, 0}, size = {13, 14, 13}; break;
            case Kind::SmallCorridor:
            case Kind::SmallCorridorCrossing:
            case Kind::SmallCorridorRightTurn:
            case Kind::SmallCorridorLeftTurn: offset = {-1, 0, 0}, size = {5, 7, 5}; break;
            case Kind::CorridorStairs: offset = {-1, -7, 0}, size = {5, 14, 10}; break;
            case Kind::CorridorTBalcony: offset = {-3, 0, 0}, size = {9, 7, 9}; break;
            case Kind::BridgeEndFiller: offset = {-1, -3, 0}, size = {5, 10, 8}; break;
            case Kind::Start: return nullptr;
        }
        const BoundingBox b = orientBox(foot, offset, size, d);
        if (b.minY <= 10) return nullptr;
        for (const auto& p : pieces) {
            if (p->box.intersects(b)) return nullptr;
        }
        auto p = make(kind, b, d, depth);
        if (kind == Kind::BridgeEndFiller) p->seed = r_.nextInt();
        if (kind == Kind::SmallCorridorRightTurn || kind == Kind::SmallCorridorLeftTurn) p->chest = r_.nextInt(3) == 0;
        return p;
    }
    // NetherBridgePiece.generatePiece
    std::unique_ptr<FortressPiece> generatePiece(bool inCastle, const std::array<int, 3>& foot, int d, int depth) {
        std::vector<Weight>& list = inCastle ? castle : bridge;
        bool any = false;
        int total = 0;
        for (const Weight& w : list) {
            any = any || (w.max > 0 && w.count < w.max);
            total += w.weight;
        }
        if (any && total > 0 && depth <= 30) {
            for (int attempt = 0; attempt < 5; ++attempt) {
                int selection = r_.nextInt(total);
                for (std::size_t i = 0; i < list.size(); ++i) {
                    const Weight w = list[i];
                    selection -= w.weight;
                    if (selection >= 0) continue;
                    if (!(w.max == 0 || w.count < w.max) || (previous == static_cast<int>(w.kind) && !w.inRow)) break;
                    if (auto p = create(w.kind, foot, d, depth)) {
                        ++list[i].count;
                        previous = static_cast<int>(w.kind);
                        if (w.max != 0 && w.count + 1 >= w.max) list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                        return p;
                    }
                }
            }
        }
        return create(Kind::BridgeEndFiller, foot, d, depth);
    }
    void add(const std::array<int, 3>& foot, int d, int depth, bool inCastle) {
        const BoundingBox& start = pieces[0]->box;
        if (std::abs(foot[0] - start.minX) > 112 || std::abs(foot[2] - start.minZ) > 112) {
            (void)create(Kind::BridgeEndFiller, foot, d, depth);  // (made, drawing its seed, but not added)
            return;
        }
        if (auto p = generatePiece(inCastle, foot, d, depth + 1)) {
            pieces.push_back(std::move(p));
            pending.push_back(pieces.size() - 1);
        }
    }
    void forward(std::size_t i, int xOff, int yOff, bool inCastle) {
        const BoundingBox b = pieces[i]->box;
        const int o = pieces[i]->frame.orientation, y = b.minY + yOff, depth = pieces[i]->depth;
        std::array<int, 3> foot{};
        switch (o) {
            case kNorth: foot = {b.minX + xOff, y, b.minZ - 1}; break;
            case kSouth: foot = {b.minX + xOff, y, b.maxZ + 1}; break;
            case kWest: foot = {b.minX - 1, y, b.minZ + xOff}; break;
            case kEast: foot = {b.maxX + 1, y, b.minZ + xOff}; break;
            default: return;
        }
        add(foot, o, depth, inCastle);
    }
    void side(std::size_t i, bool right, int yOff, int zOff, bool inCastle) {
        const BoundingBox b = pieces[i]->box;
        const int o = pieces[i]->frame.orientation, y = b.minY + yOff, depth = pieces[i]->depth;
        std::array<int, 3> foot{};
        int d = kNorth;
        if (o == kNorth || o == kSouth) {
            if (!right) foot = {b.minX - 1, y, b.minZ + zOff}, d = kWest;
            else foot = {b.maxX + 1, y, b.minZ + zOff}, d = kEast;
        } else if (o == kWest || o == kEast) {
            if (!right) foot = {b.minX + zOff, y, b.minZ - 1}, d = kNorth;
            else foot = {b.minX + zOff, y, b.maxZ + 1}, d = kSouth;
        } else {
            return;
        }
        add(foot, d, depth, inCastle);
    }
    void addChildren(std::size_t i) {
        const int o = pieces[i]->frame.orientation;
        switch (pieces[i]->kind) {
            case Kind::Start:
            case Kind::BridgeCrossing:
                forward(i, 8, 3, false);
                side(i, false, 3, 8, false);
                side(i, true, 3, 8, false);
                break;
            case Kind::BridgeStraight: forward(i, 1, 3, false); break;
            case Kind::CorridorStairs:
            case Kind::SmallCorridor: forward(i, 1, 0, true); break;
            case Kind::CorridorTBalcony: {
                const int zOff = o == kWest || o == kNorth ? 5 : 1;
                const bool left = r_.nextInt(8) > 0;
                side(i, false, 0, zOff, left);
                const bool right = r_.nextInt(8) > 0;
                side(i, true, 0, zOff, right);
                break;
            }
            case Kind::CastleEntrance: forward(i, 5, 3, true); break;
            case Kind::SmallCorridorCrossing:
                forward(i, 1, 0, true);
                side(i, false, 0, 1, true);
                side(i, true, 0, 1, true);
                break;
            case Kind::SmallCorridorLeftTurn: side(i, false, 0, 1, true); break;
            case Kind::SmallCorridorRightTurn: side(i, true, 0, 1, true); break;
            case Kind::StalkRoom:
                forward(i, 5, 3, true);
                forward(i, 5, 11, true);
                break;
            case Kind::RoomCrossing:
                forward(i, 2, 0, false);
                side(i, false, 0, 2, false);
                side(i, true, 0, 2, false);
                break;
            case Kind::StairsRoom: side(i, true, 6, 2, false); break;
            case Kind::MonsterThrone:
            case Kind::BridgeEndFiller: break;
        }
    }

private:
    LegacyRandomSource& r_;
};

void FortressPiece::postProcess(const PieceWorld& w) const {
    const StructureSystem::Impl& s = w.s;
    const Block b = s.block("nether_bricks"), air = s.block("air"), plainFence = s.block("nether_brick_fence");
    const auto fence = [&](std::initializer_list<const char*> sides) {
        Block f = plainFence;
        for (const char* side : sides) f = s.registry->with(f, side, "true");
        return f;
    };
    const Block ns = fence({"north", "south"}), we = fence({"west", "east"}), nse = fence({"north", "south", "east"}), nsw = fence({"north", "south", "west"});
    const auto stairs = [&](const char* facing) { return s.registry->with(s.block("nether_brick_stairs"), "facing", facing); };
    const auto put = [&](Block st, int x, int y, int z) { (void)frame.place(w, st, x, y, z); };
    const auto boxes = [&](std::initializer_list<std::array<int, 6>> list, Block st) {
        for (const auto& r : list) fill(w, r, st);
    };
    // The floor, roof and walls of the small corridors.
    const auto corridorFloor = [&] {
        fill(w, {0, 0, 0, 4, 1, 4}, b);
        fill(w, {0, 2, 0, 4, 5, 4}, air);
    };
    const auto corridorRoof = [&] {
        fill(w, {0, 6, 0, 4, 6, 4}, b);
        columns(w, b, 0, 4, 0, 4);
    };
    const auto corridorChest = [&](int x, int y, int z) {
        if (chest && w.chunkBox.isInside(frame.wx(x, z), frame.wy(y), frame.wz(x, z))) (void)createChest(w, frame.wx(x, z), frame.wy(y), frame.wz(x, z), "chests/nether_bridge");
    };
    // CastleEntrance and CastleStalkRoom.
    const auto castleHall = [&] {
        fill(w, {0, 3, 0, 12, 4, 12}, b);
        fill(w, {0, 5, 0, 12, 13, 12}, air);
        boxes({{0, 5, 0, 1, 12, 12}, {11, 5, 0, 12, 12, 12}, {2, 5, 11, 4, 12, 12}, {8, 5, 11, 10, 12, 12}, {5, 9, 11, 7, 12, 12}, {2, 5, 0, 4, 12, 1}, {8, 5, 0, 10, 12, 1},
               {5, 9, 0, 7, 12, 1}, {2, 11, 2, 10, 12, 10}},
              b);
    };
    const auto battlements = [&] {
        for (int i = 1; i <= 11; i += 2) {
            fill(w, {i, 10, 0, i, 11, 0}, we);
            fill(w, {i, 10, 12, i, 11, 12}, we);
            fill(w, {0, 10, i, 0, 11, i}, ns);
            fill(w, {12, 10, i, 12, 11, i}, ns);
            put(b, i, 13, 0);
            put(b, i, 13, 12);
            put(b, 0, 13, i);
            put(b, 12, 13, i);
            if (i != 11) {
                put(we, i + 1, 13, 0);
                put(we, i + 1, 13, 12);
                put(ns, 0, 13, i + 1);
                put(ns, 12, 13, i + 1);
            }
        }
        put(fence({"north", "east"}), 0, 13, 0);
        put(fence({"south", "east"}), 0, 13, 12);
        put(fence({"south", "west"}), 12, 13, 12);
        put(fence({"north", "west"}), 12, 13, 0);
    };
    const auto sideFences = [&] {
        for (int z = 3; z <= 9; z += 2) {
            fill(w, {1, 7, z, 1, 8, z}, nsw);
            fill(w, {11, 7, z, 11, 8, z}, nse);
        }
    };
    const auto castleFloor = [&] {
        boxes({{4, 2, 0, 8, 2, 12}, {0, 2, 4, 12, 2, 8}, {4, 0, 0, 8, 1, 3}, {4, 0, 9, 8, 1, 12}, {0, 0, 4, 3, 1, 8}, {9, 0, 4, 12, 1, 8}}, b);
        for (int x = 4; x <= 8; ++x) {
            for (int z = 0; z <= 2; ++z) {
                frame.fillColumnDown(w, b, x, -1, z);
                frame.fillColumnDown(w, b, x, -1, 12 - z);
            }
        }
        for (int x = 0; x <= 2; ++x) {
            for (int z = 4; z <= 8; ++z) {
                frame.fillColumnDown(w, b, x, -1, z);
                frame.fillColumnDown(w, b, 12 - x, -1, z);
            }
        }
    };

    switch (kind) {
        case Kind::Start:
        case Kind::BridgeCrossing:
            fill(w, {7, 3, 0, 11, 4, 18}, b);
            fill(w, {0, 3, 7, 18, 4, 11}, b);
            fill(w, {8, 5, 0, 10, 7, 18}, air);
            fill(w, {0, 5, 8, 18, 7, 10}, air);
            boxes({{7, 5, 0, 7, 5, 7}, {7, 5, 11, 7, 5, 18}, {11, 5, 0, 11, 5, 7}, {11, 5, 11, 11, 5, 18}, {0, 5, 7, 7, 5, 7}, {11, 5, 7, 18, 5, 7}, {0, 5, 11, 7, 5, 11},
                   {11, 5, 11, 18, 5, 11}, {7, 2, 0, 11, 2, 5}, {7, 2, 13, 11, 2, 18}, {7, 0, 0, 11, 1, 3}, {7, 0, 15, 11, 1, 18}},
                  b);
            for (int x = 7; x <= 11; ++x) {
                for (int z = 0; z <= 2; ++z) {
                    frame.fillColumnDown(w, b, x, -1, z);
                    frame.fillColumnDown(w, b, x, -1, 18 - z);
                }
            }
            boxes({{0, 2, 7, 5, 2, 11}, {13, 2, 7, 18, 2, 11}, {0, 0, 7, 3, 1, 11}, {15, 0, 7, 18, 1, 11}}, b);
            for (int x = 0; x <= 2; ++x) {
                for (int z = 7; z <= 11; ++z) {
                    frame.fillColumnDown(w, b, x, -1, z);
                    frame.fillColumnDown(w, b, 18 - x, -1, z);
                }
            }
            break;
        case Kind::BridgeEndFiller: {
            LegacyRandomSource r(seed);
            for (int x = 0; x <= 4; ++x) {
                for (int y = 3; y <= 4; ++y) fill(w, {x, y, 0, x, y, r.nextInt(8)}, b);
            }
            fill(w, {0, 5, 0, 0, 5, r.nextInt(8)}, b);
            fill(w, {4, 5, 0, 4, 5, r.nextInt(8)}, b);
            for (int x = 0; x <= 4; ++x) fill(w, {x, 2, 0, x, 2, r.nextInt(5)}, b);
            for (int x = 0; x <= 4; ++x) {
                for (int y = 0; y <= 1; ++y) fill(w, {x, y, 0, x, y, r.nextInt(3)}, b);
            }
            break;
        }
        case Kind::BridgeStraight:
            fill(w, {0, 3, 0, 4, 4, 18}, b);
            fill(w, {1, 5, 0, 3, 7, 18}, air);
            boxes({{0, 5, 0, 0, 5, 18}, {4, 5, 0, 4, 5, 18}, {0, 2, 0, 4, 2, 5}, {0, 2, 13, 4, 2, 18}, {0, 0, 0, 4, 1, 3}, {0, 0, 15, 4, 1, 18}}, b);
            for (int x = 0; x <= 4; ++x) {
                for (int z = 0; z <= 2; ++z) {
                    frame.fillColumnDown(w, b, x, -1, z);
                    frame.fillColumnDown(w, b, x, -1, 18 - z);
                }
            }
            boxes({{0, 1, 1, 0, 4, 1}, {0, 3, 4, 0, 4, 4}, {0, 3, 14, 0, 4, 14}, {0, 1, 17, 0, 4, 17}}, nse);
            boxes({{4, 1, 1, 4, 4, 1}, {4, 3, 4, 4, 4, 4}, {4, 3, 14, 4, 4, 14}, {4, 1, 17, 4, 4, 17}}, nsw);
            break;
        case Kind::CorridorStairs: {
            const Block south = stairs("south");
            for (int step = 0; step <= 9; ++step) {
                const int floor = std::max(1, 7 - step);
                const int roof = std::min(std::max(floor + 5, 14 - step), 13);
                const int z = step;
                fill(w, {0, 0, z, 4, floor, z}, b);
                fill(w, {1, floor + 1, z, 3, roof - 1, z}, air);
                if (step <= 6) {
                    for (int x = 1; x <= 3; ++x) put(south, x, floor + 1, z);
                }
                fill(w, {0, roof, z, 4, roof, z}, b);
                fill(w, {0, floor + 1, z, 0, roof - 1, z}, b);
                fill(w, {4, floor + 1, z, 4, roof - 1, z}, b);
                if ((step & 1) == 0) {
                    fill(w, {0, floor + 2, z, 0, floor + 3, z}, ns);
                    fill(w, {4, floor + 2, z, 4, floor + 3, z}, ns);
                }
                for (int x = 0; x <= 4; ++x) frame.fillColumnDown(w, b, x, -1, z);
            }
            break;
        }
        case Kind::CorridorTBalcony:
            fill(w, {0, 0, 0, 8, 1, 8}, b);
            fill(w, {0, 2, 0, 8, 5, 8}, air);
            fill(w, {0, 6, 0, 8, 6, 5}, b);
            fill(w, {0, 2, 0, 2, 5, 0}, b);
            fill(w, {6, 2, 0, 8, 5, 0}, b);
            fill(w, {1, 3, 0, 1, 4, 0}, we);
            fill(w, {7, 3, 0, 7, 4, 0}, we);
            fill(w, {0, 2, 4, 8, 2, 8}, b);
            fill(w, {1, 1, 4, 2, 2, 4}, air);
            fill(w, {6, 1, 4, 7, 2, 4}, air);
            fill(w, {1, 3, 8, 7, 3, 8}, we);
            put(fence({"east", "south"}), 0, 3, 8);
            put(fence({"west", "south"}), 8, 3, 8);
            fill(w, {0, 3, 6, 0, 3, 7}, ns);
            fill(w, {8, 3, 6, 8, 3, 7}, ns);
            fill(w, {0, 3, 4, 0, 5, 5}, b);
            fill(w, {8, 3, 4, 8, 5, 5}, b);
            fill(w, {1, 3, 5, 2, 5, 5}, b);
            fill(w, {6, 3, 5, 7, 5, 5}, b);
            fill(w, {1, 4, 5, 1, 5, 5}, we);
            fill(w, {7, 4, 5, 7, 5, 5}, we);
            columns(w, b, 0, 8, 0, 5);
            break;
        case Kind::CastleEntrance:
            castleHall();
            fill(w, {5, 8, 0, 7, 8, 0}, plainFence);
            battlements();
            sideFences();
            castleFloor();
            fill(w, {5, 5, 5, 7, 5, 7}, b);
            fill(w, {6, 1, 6, 6, 4, 6}, air);
            put(b, 6, 0, 6);
            put(s.block("lava"), 6, 5, 6);
            break;
        case Kind::StalkRoom: {
            castleHall();
            battlements();
            sideFences();
            const Block north = stairs("north");
            for (int i = 0; i <= 6; ++i) {
                const int z = i + 4;
                for (int x = 5; x <= 7; ++x) put(north, x, 5 + i, z);
                if (z >= 5 && z <= 8) fill(w, {5, 5, z, 7, i + 4, z}, b);
                else if (z >= 9 && z <= 10) fill(w, {5, 8, z, 7, i + 4, z}, b);
                if (i >= 1) fill(w, {5, 6 + i, z, 7, 9 + i, z}, air);
            }
            for (int x = 5; x <= 7; ++x) put(north, x, 12, 11);
            fill(w, {5, 6, 7, 5, 7, 7}, nse);
            fill(w, {7, 6, 7, 7, 7, 7}, nsw);
            fill(w, {5, 13, 12, 7, 13, 12}, air);
            boxes({{2, 5, 2, 3, 5, 3}, {2, 5, 9, 3, 5, 10}, {2, 5, 4, 2, 5, 8}, {9, 5, 2, 10, 5, 3}, {9, 5, 9, 10, 5, 10}, {10, 5, 4, 10, 5, 8}}, b);
            const Block east = stairs("east"), west = stairs("west");
            for (const int z : {2, 3, 9, 10}) put(west, 4, 5, z);
            for (const int z : {2, 3, 9, 10}) put(east, 8, 5, z);
            const Block soulSand = s.block("soul_sand"), wart = s.block("nether_wart");
            fill(w, {3, 4, 4, 4, 4, 8}, soulSand);
            fill(w, {8, 4, 4, 9, 4, 8}, soulSand);
            fill(w, {3, 5, 4, 4, 5, 8}, wart);
            fill(w, {8, 5, 4, 9, 5, 8}, wart);
            castleFloor();
            break;
        }
        case Kind::SmallCorridorCrossing:
            corridorFloor();
            boxes({{0, 2, 0, 0, 5, 0}, {4, 2, 0, 4, 5, 0}, {0, 2, 4, 0, 5, 4}, {4, 2, 4, 4, 5, 4}}, b);
            corridorRoof();
            break;
        case Kind::SmallCorridorLeftTurn:
            corridorFloor();
            fill(w, {4, 2, 0, 4, 5, 4}, b);
            fill(w, {4, 3, 1, 4, 4, 1}, ns);
            fill(w, {4, 3, 3, 4, 4, 3}, ns);
            fill(w, {0, 2, 0, 0, 5, 0}, b);
            fill(w, {0, 2, 4, 3, 5, 4}, b);
            fill(w, {1, 3, 4, 1, 4, 4}, we);
            fill(w, {3, 3, 4, 3, 4, 4}, we);
            corridorChest(3, 2, 3);
            corridorRoof();
            break;
        case Kind::SmallCorridor:
            corridorFloor();
            fill(w, {0, 2, 0, 0, 5, 4}, b);
            fill(w, {4, 2, 0, 4, 5, 4}, b);
            boxes({{0, 3, 1, 0, 4, 1}, {0, 3, 3, 0, 4, 3}, {4, 3, 1, 4, 4, 1}, {4, 3, 3, 4, 4, 3}}, ns);
            corridorRoof();
            break;
        case Kind::SmallCorridorRightTurn:
            corridorFloor();
            fill(w, {0, 2, 0, 0, 5, 4}, b);
            fill(w, {0, 3, 1, 0, 4, 1}, ns);
            fill(w, {0, 3, 3, 0, 4, 3}, ns);
            fill(w, {4, 2, 0, 4, 5, 0}, b);
            fill(w, {1, 2, 4, 4, 5, 4}, b);
            fill(w, {1, 3, 4, 1, 4, 4}, we);
            fill(w, {3, 3, 4, 3, 4, 4}, we);
            corridorChest(1, 2, 3);
            corridorRoof();
            break;
        case Kind::MonsterThrone: {
            fill(w, {0, 2, 0, 6, 7, 7}, air);
            boxes({{1, 0, 0, 5, 1, 7}, {1, 2, 1, 5, 2, 7}, {1, 3, 2, 5, 3, 7}, {1, 4, 3, 5, 4, 7}, {1, 2, 0, 1, 4, 2}, {5, 2, 0, 5, 4, 2}, {1, 5, 2, 1, 5, 3}, {5, 5, 2, 5, 5, 3},
                   {0, 5, 3, 0, 5, 8}, {6, 5, 3, 6, 5, 8}, {1, 5, 8, 5, 5, 8}},
                  b);
            const Block west = fence({"west"}), east = fence({"east"});
            put(west, 1, 6, 3);
            put(east, 5, 6, 3);
            put(fence({"east", "north"}), 0, 6, 3);
            put(fence({"west", "north"}), 6, 6, 3);
            fill(w, {0, 6, 4, 0, 6, 7}, ns);
            fill(w, {6, 6, 4, 6, 6, 7}, ns);
            put(fence({"east", "south"}), 0, 6, 8);
            put(fence({"west", "south"}), 6, 6, 8);
            fill(w, {1, 6, 8, 5, 6, 8}, we);
            put(east, 1, 7, 8);
            fill(w, {2, 7, 8, 4, 7, 8}, we);
            put(west, 5, 7, 8);
            put(east, 2, 8, 8);
            put(we, 3, 8, 8);
            put(west, 4, 8, 8);
            const int sx = frame.wx(3, 5), sy = frame.wy(5), sz = frame.wz(3, 5);
            if (w.chunkBox.isInside(sx, sy, sz)) w.set(sx, sy, sz, s.block("spawner")), w.region.addLoot(sx, sy, sz, "spawner:blaze");
            columns(w, b, 0, 6, 0, 6);
            break;
        }
        case Kind::RoomCrossing:
            fill(w, {0, 0, 0, 6, 1, 6}, b);
            fill(w, {0, 2, 0, 6, 7, 6}, air);
            boxes({{0, 2, 0, 1, 6, 0}, {0, 2, 6, 1, 6, 6}, {5, 2, 0, 6, 6, 0}, {5, 2, 6, 6, 6, 6}, {0, 2, 0, 0, 6, 1}, {0, 2, 5, 0, 6, 6}, {6, 2, 0, 6, 6, 1}, {6, 2, 5, 6, 6, 6}}, b);
            fill(w, {2, 6, 0, 4, 6, 0}, b);
            fill(w, {2, 5, 0, 4, 5, 0}, we);
            fill(w, {2, 6, 6, 4, 6, 6}, b);
            fill(w, {2, 5, 6, 4, 5, 6}, we);
            fill(w, {0, 6, 2, 0, 6, 4}, b);
            fill(w, {0, 5, 2, 0, 5, 4}, ns);
            fill(w, {6, 6, 2, 6, 6, 4}, b);
            fill(w, {6, 5, 2, 6, 5, 4}, ns);
            columns(w, b, 0, 6, 0, 6);
            break;
        case Kind::StairsRoom:
            fill(w, {0, 0, 0, 6, 1, 6}, b);
            fill(w, {0, 2, 0, 6, 10, 6}, air);
            boxes({{0, 2, 0, 1, 8, 0}, {5, 2, 0, 6, 8, 0}, {0, 2, 1, 0, 8, 6}, {6, 2, 1, 6, 8, 6}, {1, 2, 6, 5, 8, 6}}, b);
            fill(w, {0, 3, 2, 0, 5, 4}, ns);
            fill(w, {6, 3, 2, 6, 5, 2}, ns);
            fill(w, {6, 3, 4, 6, 5, 4}, ns);
            put(b, 5, 2, 5);
            boxes({{4, 2, 5, 4, 3, 5}, {3, 2, 5, 3, 4, 5}, {2, 2, 5, 2, 5, 5}, {1, 2, 5, 1, 6, 5}, {1, 7, 1, 5, 7, 4}}, b);
            fill(w, {6, 8, 2, 6, 8, 4}, air);
            fill(w, {2, 6, 0, 4, 8, 0}, b);
            fill(w, {2, 5, 0, 4, 5, 0}, we);
            columns(w, b, 0, 6, 0, 6);
            break;
    }
}

}  // namespace

bool fortressStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                       StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    (void)s;
    (void)context;
    if (def.kind != StructureSystem::Impl::Kind::Fortress) return false;
    const int d = kHorizontalDirs[r.nextInt(4)];
    const int x = chunkX * 16 + 2, z = chunkZ * 16 + 2;
    const BoundingBox startBox{x, 64, z, x + 18, 73, z + 18};  // (19 x 10 x 19: the same either way round)
    Builder g(r);
    g.pieces.push_back(Builder::make(Kind::Start, startBox, d, 0));
    g.addChildren(0);
    while (!g.pending.empty()) {
        const std::size_t index = static_cast<std::size_t>(r.nextInt(static_cast<int>(g.pending.size())));
        const std::size_t next = g.pending[index];
        g.pending.erase(g.pending.begin() + static_cast<std::ptrdiff_t>(index));
        g.addChildren(next);
    }
    BoundingBox all = g.pieces[0]->box;
    for (const auto& p : g.pieces) all.encapsulate(p->box);
    const int span = 70 - 48 + 1 - all.span()[1];  // StructurePiecesBuilder.moveInsideHeights(random, 48, 70)
    const int y = span > 1 ? 48 + r.nextInt(span) : 48;
    const int dy = y - all.minY;
    for (auto& p : g.pieces) {
        p->box = p->box.moved(0, dy, 0);
        p->frame.box = p->box;
        start.pieces.push_back(std::move(p));
    }
    stub = {chunkX * 16, 64, chunkZ * 16};
    return true;
}

}  // namespace falcon::sdetail
