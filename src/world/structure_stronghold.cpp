// Strongholds (StrongholdStructure, StrongholdPieces) and the concentric rings they are placed on
// (ConcentricRingsStructurePlacement, ChunkGeneratorStructureState.generateRingPositions; docs/horizon-parity-gaps.md §1.5).
// Horizon is a behaviour reference only (LGPL).

#include "structure_stronghold.hpp"

#include <cmath>

namespace falcon::sdetail {

// ---------------------------------------------------------------------------------------------------------------
// The rings

void drawRings(std::int64_t seed, int distance, int spread, int count, std::deque<StructureSystem::Impl::Set::Ring>& out) {
    LegacyRandomSource random(seed);
    double angle = random.nextDouble() * 3.141592653589793 * 2.0;
    int inCircle = 0, circle = 0;
    for (int i = 0; i < count; ++i) {
        const double jitter = random.nextDouble() - 0.5;
        const double dist = static_cast<double>(4 * distance + distance * circle * 6) + jitter * (static_cast<double>(distance) * 2.5);
        auto& ring = out.emplace_back();
        ring.x = static_cast<int>(static_cast<std::int64_t>(std::floor(std::cos(angle) * dist + 0.5)));
        ring.z = static_cast<int>(static_cast<std::int64_t>(std::floor(std::sin(angle) * dist + 0.5)));
        ring.searchSeed = random.nextLong();  // (fork)
        angle += 3.141592653589793 * 2.0 / static_cast<double>(spread);
        if (++inCircle == spread) {
            ++circle;
            inCircle = 0;
            spread += 2 * spread / (circle + 1);
            spread = std::min(spread, count - i);
            angle += random.nextDouble() * 3.141592653589793 * 2.0;
        }
    }
}

std::pair<int, int> settleRing(const StructureSystem::Impl::Set::Ring& ring, const std::vector<bool>& preferred, const std::function<BiomeId(int, int, int)>& noiseBiome) {
    // BiomeSource.findBiomeHorizontal round the ring chunk's middle: a random preferred biome of the square, else the ring chunk.
    constexpr int kSearchQuarts = 28;  // (112 blocks)
    LegacyRandomSource search(ring.searchSeed);
    const int cx = (ring.x * 16 + 8) >> 2, cz = (ring.z * 16 + 8) >> 2;
    int found = 0;
    std::pair<int, int> at{ring.x, ring.z};
    for (int dz = -kSearchQuarts; dz <= kSearchQuarts; ++dz) {
        for (int dx = -kSearchQuarts; dx <= kSearchQuarts; ++dx) {
            const BiomeId b = noiseBiome(cx + dx, 0, cz + dz);
            if (b >= preferred.size() || !preferred[b]) continue;
            if (found == 0 || search.nextInt(found + 1) == 0) at = {(cx + dx) >> 2, (cz + dz) >> 2};
            ++found;
        }
    }
    return at;
}

namespace {

// ---------------------------------------------------------------------------------------------------------------
// The layout

enum class Door { Opening, Wood, Grates, Iron };
enum class Kind { Straight, PrisonHall, LeftTurn, RightTurn, RoomCrossing, StraightStairsDown, StairsDown, FiveCrossing, ChestCorridor, Library, PortalRoom, Filler, Start };

BoundingBox orientBox(const std::array<int, 3>& p, std::array<int, 3> o, std::array<int, 3> s, int d) {  // BoundingBox.orientBox
    const int x = p[0], y = p[1], z = p[2];
    switch (d) {
        case kNorth: return {x + o[0], y + o[1], z - s[2] + 1 + o[2], x + s[0] - 1 + o[0], y + s[1] - 1 + o[1], z + o[2]};
        case kWest: return {x - s[2] + 1 + o[2], y + o[1], z + o[0], x + o[2], y + s[1] - 1 + o[1], z + s[0] - 1 + o[0]};
        case kEast: return {x + o[2], y + o[1], z + o[0], x + s[2] - 1 + o[2], y + s[1] - 1 + o[1], z + s[0] - 1 + o[0]};
        default: return {x + o[0], y + o[1], z + o[2], x + s[0] - 1 + o[0], y + s[1] - 1 + o[1], z + s[2] - 1 + o[2]};
    }
}
BoundingBox orientedBox(int x, int y, int z, int direction, int width, int height, int depth) {
    if (direction == kNorth || direction == kSouth) return {x, y, z, x + width - 1, y + height - 1, z + depth - 1};
    return {x, y, z, x + depth - 1, y + height - 1, z + width - 1};
}

class StrongholdPiece : public LegacyPiece {
public:
    Kind kind = Kind::Straight;
    Door door = Door::Opening;
    std::array<bool, 4> flags{};  // Straight: left, right; FiveCrossing: leftLow, leftHigh, rightLow, rightHigh; Library: tall; Start: source
    int value = 0;                // RoomCrossing: its type; Filler: its steps
    [[nodiscard]] const char* id() const override {
        switch (kind) {
            case Kind::Straight: return "minecraft:shs";
            case Kind::PrisonHall: return "minecraft:shph";
            case Kind::LeftTurn: return "minecraft:shlt";
            case Kind::RightTurn: return "minecraft:shrt";
            case Kind::RoomCrossing: return "minecraft:shrc";
            case Kind::StraightStairsDown: return "minecraft:shssd";
            case Kind::StairsDown: return "minecraft:shsd";
            case Kind::FiveCrossing: return "minecraft:sh5c";
            case Kind::ChestCorridor: return "minecraft:shcc";
            case Kind::Library: return "minecraft:shli";
            case Kind::PortalRoom: return "minecraft:shpr";
            case Kind::Filler: return "minecraft:shfc";
            case Kind::Start: return "minecraft:shstart";
        }
        return "";
    }
    void postProcess(const PieceWorld& w) const override;

private:
    void smoothBox(const PieceWorld& w, int x0, int y0, int z0, int x1, int y1, int z1, bool skipAir) const;
    void fill(const PieceWorld& w, int x0, int y0, int z0, int x1, int y1, int z1, Block s) const { frame.box3(w, x0, y0, z0, x1, y1, z1, s, s, false); }
    void air(const PieceWorld& w, int x0, int y0, int z0, int x1, int y1, int z1) const { fill(w, x0, y0, z0, x1, y1, z1, w.s.block("cave_air")); }
    void put(const PieceWorld& w, Block s, int x, int y, int z) const { frame.place(w, s, x, y, z); }
    void smallDoor(const PieceWorld& w, Door d, int x, int y, int z) const;
    void chest(const PieceWorld& w, int x, int y, int z, const char* table) const { (void)createChest(w, frame.wx(x, z), frame.wy(y), frame.wz(x, z), table); }
};

struct Weight {
    Kind kind;
    int weight, max, count;
};

class Builder {
public:
    explicit Builder(LegacyRandomSource& r) : r_(r) {}
    std::vector<std::unique_ptr<StrongholdPiece>> pieces;
    std::vector<Weight> weights;
    int imposed = -1;  // a Kind, or -1
    int previous = -1;
    std::vector<std::size_t> pending;
    bool portal = false;

    [[nodiscard]] bool collides(const BoundingBox& b) const {
        for (const auto& p : pieces) {
            if (p->box.intersects(b)) return true;
        }
        return false;
    }
    static std::unique_ptr<StrongholdPiece> make(Kind kind, const BoundingBox& b, int d, int depth) {
        auto p = std::make_unique<StrongholdPiece>();
        p->kind = kind;
        p->box = b;
        p->frame = Frame::make(b, d);
        p->depth = depth;
        p->flags[0] = kind == Kind::Start;
        return p;
    }
    std::unique_ptr<StrongholdPiece> create(Kind kind, const std::array<int, 3>& foot, int d, int depth) {
        const auto ok = [&](const BoundingBox& b) { return b.minY > 10 && !collides(b); };
        std::array<int, 3> offset{}, size{};
        switch (kind) {
            case Kind::Straight:
            case Kind::ChestCorridor: offset = {-1, -1, 0}, size = {5, 5, 7}; break;
            case Kind::PrisonHall: offset = {-1, -1, 0}, size = {9, 5, 11}; break;
            case Kind::LeftTurn:
            case Kind::RightTurn: offset = {-1, -1, 0}, size = {5, 5, 5}; break;
            case Kind::RoomCrossing: offset = {-4, -1, 0}, size = {11, 7, 11}; break;
            case Kind::StraightStairsDown: offset = {-1, -7, 0}, size = {5, 11, 8}; break;
            case Kind::StairsDown: offset = {-1, -7, 0}, size = {5, 11, 5}; break;
            case Kind::FiveCrossing: offset = {-4, -3, 0}, size = {10, 9, 11}; break;
            case Kind::Library: offset = {-4, -1, 0}, size = {14, 11, 15}; break;
            case Kind::PortalRoom: offset = {-4, -1, 0}, size = {11, 8, 16}; break;
            default: return nullptr;
        }
        BoundingBox b = orientBox(foot, offset, size, d);
        if (!ok(b)) {
            if (kind != Kind::Library) return nullptr;
            b = orientBox(foot, offset, {14, 6, 15}, d);
            if (!ok(b)) return nullptr;
        }
        auto p = make(kind, b, d, depth);
        if (kind != Kind::PortalRoom) {
            const int roll = r_.nextInt(5);
            p->door = roll == 2 ? Door::Wood : roll == 3 ? Door::Grates : roll == 4 ? Door::Iron : Door::Opening;
        }
        switch (kind) {
            case Kind::Straight:
                p->flags[0] = r_.nextInt(2) == 0;
                p->flags[1] = r_.nextInt(2) == 0;
                break;
            case Kind::RoomCrossing: p->value = r_.nextInt(5); break;
            case Kind::FiveCrossing:
                p->flags[0] = r_.nextBoolean();
                p->flags[1] = r_.nextBoolean();
                p->flags[2] = r_.nextBoolean();
                p->flags[3] = r_.nextInt(3) > 0;
                break;
            case Kind::Library: p->flags[0] = b.span()[1] > 6; break;
            default: break;
        }
        return p;
    }
    // StrongholdPieces.generatePieceFromSmallDoor
    std::unique_ptr<StrongholdPiece> fromSmallDoor(const std::array<int, 3>& foot, int d, int depth) {
        bool any = false;
        int total = 0;
        for (const Weight& w : weights) {
            any = any || (w.max > 0 && w.count < w.max);
            total += w.weight;
        }
        if (!any) return nullptr;
        if (imposed >= 0) {
            const Kind k = static_cast<Kind>(imposed);
            imposed = -1;
            if (auto p = create(k, foot, d, depth)) return p;
        }
        for (int attempt = 0; attempt < 5; ++attempt) {
            int selection = r_.nextInt(total);
            for (std::size_t i = 0; i < weights.size(); ++i) {
                const Weight w = weights[i];
                selection -= w.weight;
                if (selection >= 0) continue;
                const bool allowed = (w.max == 0 || w.count < w.max) && (w.kind != Kind::Library || depth > 4) && (w.kind != Kind::PortalRoom || depth > 5);
                if (!allowed || previous == static_cast<int>(w.kind)) break;
                if (auto p = create(w.kind, foot, d, depth)) {
                    ++weights[i].count;
                    previous = static_cast<int>(w.kind);
                    if (w.max != 0 && w.count + 1 >= w.max) weights.erase(weights.begin() + static_cast<std::ptrdiff_t>(i));
                    return p;
                }
            }
        }
        const BoundingBox b = orientBox(foot, {-1, -1, 0}, {5, 5, 4}, d);
        const BoundingBox* collision = nullptr;
        for (const auto& p : pieces) {
            if (p->box.intersects(b)) {
                collision = &p->box;
                break;
            }
        }
        if (collision == nullptr || collision->minY != b.minY) return nullptr;
        for (const int length : {2, 1}) {
            if (collision->intersects(orientBox(foot, {-1, -1, 0}, {5, 5, length}, d))) continue;
            const BoundingBox fb = orientBox(foot, {-1, -1, 0}, {5, 5, length + 1}, d);
            if (fb.minY <= 1) return nullptr;
            auto p = make(Kind::Filler, fb, d, depth);
            p->value = (d == kNorth || d == kSouth) ? fb.span()[2] : fb.span()[0];
            return p;
        }
        return nullptr;
    }
    void add(const std::array<int, 3>& foot, int d, int depth) {
        if (depth > 50) return;
        const BoundingBox& start = pieces[0]->box;
        if (std::abs(foot[0] - start.minX) > 112 || std::abs(foot[2] - start.minZ) > 112) return;
        if (auto p = fromSmallDoor(foot, d, depth + 1)) {
            pieces.push_back(std::move(p));
            pending.push_back(pieces.size() - 1);
        }
    }
    void forward(std::size_t i, int xOff, int yOff) {
        const StrongholdPiece& p = *pieces[i];
        const BoundingBox b = p.box;
        const int o = p.frame.orientation, y = b.minY + yOff, depth = p.depth;
        std::array<int, 3> foot{};
        switch (o) {
            case kNorth: foot = {b.minX + xOff, y, b.minZ - 1}; break;
            case kSouth: foot = {b.minX + xOff, y, b.maxZ + 1}; break;
            case kWest: foot = {b.minX - 1, y, b.minZ + xOff}; break;
            case kEast: foot = {b.maxX + 1, y, b.minZ + xOff}; break;
            default: return;
        }
        add(foot, o, depth);
    }
    void side(std::size_t i, bool right, int yOff, int zOff) {
        const StrongholdPiece& p = *pieces[i];
        const BoundingBox b = p.box;
        const int o = p.frame.orientation, y = b.minY + yOff, depth = p.depth;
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
        add(foot, d, depth);
    }
    void addChildren(std::size_t i) {
        const Kind kind = pieces[i]->kind;
        const auto flags = pieces[i]->flags;
        const int o = pieces[i]->frame.orientation;
        const bool northOrEast = o == kNorth || o == kEast;
        switch (kind) {
            case Kind::Start:
                imposed = static_cast<int>(Kind::FiveCrossing);
                forward(i, 1, 1);
                break;
            case Kind::StairsDown:
            case Kind::ChestCorridor:
            case Kind::PrisonHall:
            case Kind::StraightStairsDown: forward(i, 1, 1); break;
            case Kind::Straight:
                forward(i, 1, 1);
                if (flags[0]) side(i, false, 1, 2);
                if (flags[1]) side(i, true, 1, 2);
                break;
            case Kind::FiveCrossing: {
                const bool wn = o == kWest || o == kNorth;
                const int a = wn ? 5 : 3, b = wn ? 3 : 5;
                forward(i, 5, 1);
                if (flags[0]) side(i, false, a, 1);
                if (flags[1]) side(i, false, b, 7);
                if (flags[2]) side(i, true, a, 1);
                if (flags[3]) side(i, true, b, 7);
                break;
            }
            case Kind::LeftTurn: side(i, !northOrEast, 1, 1); break;
            case Kind::RightTurn: side(i, northOrEast, 1, 1); break;
            case Kind::RoomCrossing:
                forward(i, 4, 1);
                side(i, false, 1, 4);
                side(i, true, 1, 4);
                break;
            case Kind::PortalRoom: portal = true; break;
            default: break;
        }
    }

private:
    LegacyRandomSource& r_;
};

// ---------------------------------------------------------------------------------------------------------------
// The blocks

void StrongholdPiece::smoothBox(const PieceWorld& w, int x0, int y0, int z0, int x1, int y1, int z1, bool skipAir) const {
    const StructureSystem::Impl& s = w.s;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                if (skipAir && s.isAir(frame.get(w, x, y, z))) continue;
                const bool edge = y == y0 || y == y1 || x == x0 || x == x1 || z == z0 || z == z1;
                Block b = s.block("cave_air");
                if (edge) {  // SmoothStoneSelector
                    const float v = w.random.nextFloat();
                    b = s.block(v < 0.2f ? "cracked_stone_bricks" : v < 0.5f ? "mossy_stone_bricks" : v < 0.55f ? "infested_stone_bricks" : "stone_bricks");
                }
                frame.place(w, b, x, y, z);
            }
        }
    }
}

void StrongholdPiece::smallDoor(const PieceWorld& w, Door d, int x, int y, int z) const {
    const StructureSystem::Impl& s = w.s;
    const Block bricks = s.block("stone_bricks");
    switch (d) {
        case Door::Opening: air(w, x, y, z, x + 2, y + 2, z); break;
        case Door::Wood:
        case Door::Iron: {
            for (const auto& [dx, dy] : {std::pair{0, 0}, std::pair{0, 1}, std::pair{0, 2}, std::pair{1, 2}, std::pair{2, 2}, std::pair{2, 1}, std::pair{2, 0}}) put(w, bricks, x + dx, y + dy, z);
            const char* block = d == Door::Wood ? "oak_door" : "iron_door";
            put(w, s.block(block), x + 1, y, z);
            put(w, s.registry->with(s.block(block), "half", "upper"), x + 1, y + 1, z);
            if (d == Door::Iron) {
                put(w, s.registry->with(s.block("stone_button"), "facing", "north"), x + 2, y + 1, z + 1);
                put(w, s.registry->with(s.block("stone_button"), "facing", "south"), x + 2, y + 1, z - 1);
            }
            break;
        }
        case Door::Grates: {
            const Block air = s.block("cave_air");
            const Block west = s.registry->with(s.block("iron_bars"), "west", "true"), east = s.registry->with(s.block("iron_bars"), "east", "true");
            const Block both = s.registry->with(west, "east", "true");
            put(w, air, x + 1, y, z);
            put(w, air, x + 1, y + 1, z);
            put(w, west, x, y, z);
            put(w, west, x, y + 1, z);
            put(w, both, x, y + 2, z);
            put(w, both, x + 1, y + 2, z);
            put(w, both, x + 2, y + 2, z);
            put(w, east, x + 2, y + 1, z);
            put(w, east, x + 2, y, z);
            break;
        }
    }
}

void StrongholdPiece::postProcess(const PieceWorld& w) const {
    const StructureSystem::Impl& s = w.s;
    const auto torch = [&](const char* facing) { return s.registry->with(s.block("wall_torch"), "facing", facing); };
    const Block bricks = s.block("stone_bricks"), slab = s.block("smooth_stone_slab");
    const auto fence = [&](std::initializer_list<const char*> sides) {
        Block b = s.block("oak_fence");
        for (const char* side : sides) b = s.registry->with(b, side, "true");
        return b;
    };
    switch (kind) {
        case Kind::Straight: {
            smoothBox(w, 0, 0, 0, 4, 4, 6, true);
            smallDoor(w, door, 1, 1, 0);
            smallDoor(w, Door::Opening, 1, 1, 6);
            frame.maybeBlock(w, 0.1f, 1, 2, 1, torch("east"));
            frame.maybeBlock(w, 0.1f, 3, 2, 1, torch("west"));
            frame.maybeBlock(w, 0.1f, 1, 2, 5, torch("east"));
            frame.maybeBlock(w, 0.1f, 3, 2, 5, torch("west"));
            if (flags[0]) air(w, 0, 1, 2, 0, 3, 4);
            if (flags[1]) air(w, 4, 1, 2, 4, 3, 4);
            break;
        }
        case Kind::PrisonHall: {
            smoothBox(w, 0, 0, 0, 8, 4, 10, true);
            smallDoor(w, door, 1, 1, 0);
            air(w, 1, 1, 10, 3, 3, 10);
            for (const int z : {1, 3, 7, 9}) smoothBox(w, 4, 1, z, 4, 3, z, false);
            const Block ns = s.registry->with(s.registry->with(s.block("iron_bars"), "north", "true"), "south", "true");
            const Block nse = s.registry->with(ns, "east", "true");
            const Block we = s.registry->with(s.registry->with(s.block("iron_bars"), "west", "true"), "east", "true");
            for (int y = 1; y <= 3; ++y) {
                put(w, ns, 4, y, 4);
                put(w, nse, 4, y, 5);
                put(w, ns, 4, y, 6);
                put(w, we, 5, y, 5);
                put(w, we, 6, y, 5);
                put(w, we, 7, y, 5);
            }
            put(w, ns, 4, 3, 2);
            put(w, ns, 4, 3, 8);
            const Block bottom = s.registry->with(s.block("iron_door"), "facing", "west"), top = s.registry->with(bottom, "half", "upper");
            for (const int z : {2, 8}) {
                put(w, bottom, 4, 1, z);
                put(w, top, 4, 2, z);
            }
            break;
        }
        case Kind::LeftTurn:
        case Kind::RightTurn: {
            smoothBox(w, 0, 0, 0, 4, 4, 4, true);
            smallDoor(w, door, 1, 1, 0);
            const bool northOrEast = frame.orientation == kNorth || frame.orientation == kEast;
            if (northOrEast == (kind == Kind::LeftTurn)) air(w, 0, 1, 1, 0, 3, 3);
            else air(w, 4, 1, 1, 4, 3, 3);
            break;
        }
        case Kind::RoomCrossing: {
            smoothBox(w, 0, 0, 0, 10, 6, 10, true);
            smallDoor(w, door, 4, 1, 0);
            air(w, 4, 1, 10, 6, 3, 10);
            air(w, 0, 1, 4, 0, 3, 6);
            air(w, 10, 1, 4, 10, 3, 6);
            if (value == 0) {
                for (int y = 1; y <= 3; ++y) put(w, bricks, 5, y, 5);
                put(w, torch("west"), 4, 3, 5);
                put(w, torch("east"), 6, 3, 5);
                put(w, torch("south"), 5, 3, 4);
                put(w, torch("north"), 5, 3, 6);
                for (const auto& p : {std::array<int, 2>{4, 4}, {4, 5}, {4, 6}, {6, 4}, {6, 5}, {6, 6}, {5, 4}, {5, 6}}) put(w, slab, p[0], 1, p[1]);
            } else if (value == 1) {
                for (int i = 0; i < 5; ++i) {
                    put(w, bricks, 3, 1, 3 + i);
                    put(w, bricks, 7, 1, 3 + i);
                    put(w, bricks, 3 + i, 1, 3);
                    put(w, bricks, 3 + i, 1, 7);
                }
                for (int y = 1; y <= 3; ++y) put(w, bricks, 5, y, 5);
                put(w, s.block("water"), 5, 4, 5);
            } else if (value == 2) {
                const Block cobble = s.block("cobblestone");
                for (int z = 1; z <= 9; ++z) {
                    put(w, cobble, 1, 3, z);
                    put(w, cobble, 9, 3, z);
                }
                for (int x = 1; x <= 9; ++x) {
                    put(w, cobble, x, 3, 1);
                    put(w, cobble, x, 3, 9);
                }
                for (const auto& p : {std::array<int, 3>{5, 1, 4}, {5, 1, 6}, {5, 3, 4}, {5, 3, 6}, {4, 1, 5}, {6, 1, 5}, {4, 3, 5}, {6, 3, 5}}) put(w, cobble, p[0], p[1], p[2]);
                for (int y = 1; y <= 3; ++y) {
                    put(w, cobble, 4, y, 4);
                    put(w, cobble, 6, y, 4);
                    put(w, cobble, 4, y, 6);
                    put(w, cobble, 6, y, 6);
                }
                put(w, s.block("wall_torch"), 5, 3, 5);
                const Block planks = s.block("oak_planks");
                for (int z = 2; z <= 8; ++z) {
                    put(w, planks, 2, 3, z);
                    put(w, planks, 3, 3, z);
                    if (z <= 3 || z >= 7) {
                        put(w, planks, 4, 3, z);
                        put(w, planks, 5, 3, z);
                        put(w, planks, 6, 3, z);
                    }
                    put(w, planks, 7, 3, z);
                    put(w, planks, 8, 3, z);
                }
                const Block ladder = s.registry->with(s.block("ladder"), "facing", "west");
                for (int y = 1; y <= 3; ++y) put(w, ladder, 9, y, 3);
                chest(w, 3, 4, 8, "chests/stronghold_crossing");
            }
            break;
        }
        case Kind::StraightStairsDown: {
            smoothBox(w, 0, 0, 0, 4, 10, 7, true);
            smallDoor(w, door, 1, 7, 0);
            smallDoor(w, Door::Opening, 1, 1, 7);
            const Block stairs = s.registry->with(s.block("cobblestone_stairs"), "facing", "south");
            for (int i = 0; i < 6; ++i) {
                for (int x = 1; x <= 3; ++x) put(w, stairs, x, 6 - i, 1 + i);
                if (i < 5) {
                    for (int x = 1; x <= 3; ++x) put(w, bricks, x, 5 - i, 1 + i);
                }
            }
            break;
        }
        case Kind::StairsDown:
        case Kind::Start: {
            smoothBox(w, 0, 0, 0, 4, 10, 4, true);
            smallDoor(w, door, 1, 7, 0);
            smallDoor(w, Door::Opening, 1, 1, 4);
            static constexpr std::array<std::array<int, 4>, 17> kSteps = {{{0, 2, 6, 1}, {0, 1, 5, 1}, {1, 1, 6, 1}, {0, 1, 5, 2}, {0, 1, 4, 3}, {1, 1, 5, 3}, {0, 2, 4, 3}, {0, 3, 3, 3}, {1, 3, 4, 3},
                                                                             {0, 3, 3, 2}, {0, 3, 2, 1}, {1, 3, 3, 1}, {0, 2, 2, 1}, {0, 1, 1, 1}, {1, 1, 2, 1}, {0, 1, 1, 2}, {1, 1, 1, 3}}};
            for (const auto& st : kSteps) put(w, st[0] == 0 ? bricks : slab, st[1], st[2], st[3]);
            break;
        }
        case Kind::FiveCrossing: {
            smoothBox(w, 0, 0, 0, 9, 8, 10, true);
            smallDoor(w, door, 4, 3, 0);
            if (flags[0]) air(w, 0, 3, 1, 0, 5, 3);
            if (flags[2]) air(w, 9, 3, 1, 9, 5, 3);
            if (flags[1]) air(w, 0, 5, 7, 0, 7, 9);
            if (flags[3]) air(w, 9, 5, 7, 9, 7, 9);
            air(w, 5, 1, 10, 7, 3, 10);
            smoothBox(w, 1, 2, 1, 8, 2, 6, false);
            smoothBox(w, 4, 1, 5, 4, 4, 9, false);
            smoothBox(w, 8, 1, 5, 8, 4, 9, false);
            smoothBox(w, 1, 4, 7, 3, 4, 9, false);
            smoothBox(w, 1, 3, 5, 3, 3, 6, false);
            fill(w, 1, 3, 4, 3, 3, 4, slab);
            fill(w, 1, 4, 6, 3, 4, 6, slab);
            smoothBox(w, 5, 1, 7, 7, 1, 8, false);
            fill(w, 5, 1, 9, 7, 1, 9, slab);
            fill(w, 5, 2, 7, 7, 2, 7, slab);
            fill(w, 4, 5, 7, 4, 5, 9, slab);
            fill(w, 8, 5, 7, 8, 5, 9, slab);
            fill(w, 5, 5, 7, 7, 5, 9, s.registry->with(slab, "type", "double"));
            put(w, torch("south"), 6, 5, 6);
            break;
        }
        case Kind::ChestCorridor: {
            smoothBox(w, 0, 0, 0, 4, 4, 6, true);
            smallDoor(w, door, 1, 1, 0);
            smallDoor(w, Door::Opening, 1, 1, 6);
            fill(w, 3, 1, 2, 3, 1, 4, bricks);
            const Block brickSlab = s.block("stone_brick_slab");
            for (const auto& p : {std::array<int, 3>{3, 1, 1}, {3, 1, 5}, {3, 2, 2}, {3, 2, 4}, {2, 1, 2}, {2, 1, 3}, {2, 1, 4}}) put(w, brickSlab, p[0], p[1], p[2]);
            if (w.chunkBox.isInside(frame.wx(3, 3), frame.wy(2), frame.wz(3, 3))) chest(w, 3, 2, 3, "chests/stronghold_corridor");
            break;
        }
        case Kind::Library: {
            const bool tall = flags[0];
            const int height = tall ? 11 : 6;
            smoothBox(w, 0, 0, 0, 13, height - 1, 14, true);
            smallDoor(w, door, 4, 1, 0);
            const Block web = s.block("cobweb");
            frame.maybeBox(w, 0.07f, 2, 1, 1, 11, 4, 13, web, web, false, false);
            const Block planks = s.block("oak_planks"), shelf = s.block("bookshelf");
            for (int d = 1; d <= 13; ++d) {
                const Block b = (d - 1) % 4 == 0 ? planks : shelf;
                fill(w, 1, 1, d, 1, 4, d, b);
                fill(w, 12, 1, d, 12, 4, d, b);
                if (b == planks) {
                    put(w, torch("east"), 2, 3, d);
                    put(w, torch("west"), 11, 3, d);
                }
                if (tall) {
                    fill(w, 1, 6, d, 1, 9, d, b);
                    fill(w, 12, 6, d, 12, 9, d, b);
                }
            }
            for (int d = 3; d < 12; d += 2) {
                fill(w, 3, 1, d, 4, 3, d, shelf);
                fill(w, 6, 1, d, 7, 3, d, shelf);
                fill(w, 9, 1, d, 10, 3, d, shelf);
            }
            if (tall) {
                fill(w, 1, 5, 1, 3, 5, 13, planks);
                fill(w, 10, 5, 1, 12, 5, 13, planks);
                fill(w, 4, 5, 1, 9, 5, 2, planks);
                fill(w, 4, 5, 12, 9, 5, 13, planks);
                put(w, planks, 9, 5, 11);
                put(w, planks, 8, 5, 11);
                put(w, planks, 9, 5, 10);
                const Block we = fence({"west", "east"}), ns = fence({"north", "south"});
                fill(w, 3, 6, 3, 3, 6, 11, ns);
                fill(w, 10, 6, 3, 10, 6, 9, ns);
                fill(w, 4, 6, 2, 9, 6, 2, we);
                fill(w, 4, 6, 12, 7, 6, 12, we);
                put(w, fence({"north", "east"}), 3, 6, 2);
                put(w, fence({"south", "east"}), 3, 6, 12);
                put(w, fence({"north", "west"}), 10, 6, 2);
                for (int i = 0; i <= 2; ++i) {
                    put(w, fence({"south", "west"}), 8 + i, 6, 12 - i);
                    if (i != 2) put(w, fence({"north", "east"}), 8 + i, 6, 11 - i);
                }
                const Block ladder = s.registry->with(s.block("ladder"), "facing", "south");
                for (int y = 1; y <= 7; ++y) put(w, ladder, 10, y, 13);
                const Block e = fence({"east"}), wst = fence({"west"});
                put(w, e, 6, 9, 7);
                put(w, wst, 7, 9, 7);
                put(w, e, 6, 8, 7);
                put(w, wst, 7, 8, 7);
                const Block all = fence({"north", "south", "west", "east"});
                put(w, all, 6, 7, 7);
                put(w, all, 7, 7, 7);
                put(w, e, 5, 7, 7);
                put(w, wst, 8, 7, 7);
                put(w, fence({"east", "north"}), 6, 7, 6);
                put(w, fence({"east", "south"}), 6, 7, 8);
                put(w, fence({"west", "north"}), 7, 7, 6);
                put(w, fence({"west", "south"}), 7, 7, 8);
                const Block t = s.block("torch");
                for (const auto& p : {std::array<int, 2>{5, 7}, {8, 7}, {6, 6}, {6, 8}, {7, 6}, {7, 8}}) put(w, t, p[0], 8, p[1]);
            }
            chest(w, 3, 3, 5, "chests/stronghold_library");
            if (tall) {
                put(w, s.block("cave_air"), 12, 9, 1);
                chest(w, 12, 8, 1, "chests/stronghold_library");
            }
            break;
        }
        case Kind::PortalRoom: {
            smoothBox(w, 0, 0, 0, 10, 7, 15, false);
            smallDoor(w, Door::Grates, 4, 1, 0);
            for (const auto& b : {std::array<int, 6>{1, 6, 1, 1, 6, 14}, {9, 6, 1, 9, 6, 14}, {2, 6, 1, 8, 6, 2}, {2, 6, 14, 8, 6, 14}, {1, 1, 1, 2, 1, 4}, {8, 1, 1, 9, 1, 4}}) {
                smoothBox(w, b[0], b[1], b[2], b[3], b[4], b[5], false);
            }
            const Block lava = s.block("lava");
            fill(w, 1, 1, 1, 1, 1, 3, lava);
            fill(w, 9, 1, 1, 9, 1, 3, lava);
            smoothBox(w, 3, 1, 8, 7, 1, 12, false);
            fill(w, 4, 1, 9, 6, 1, 11, lava);
            const Block ns = s.registry->with(s.registry->with(s.block("iron_bars"), "north", "true"), "south", "true");
            const Block we = s.registry->with(s.registry->with(s.block("iron_bars"), "west", "true"), "east", "true");
            for (int z = 3; z < 14; z += 2) {
                fill(w, 0, 3, z, 0, 4, z, ns);
                fill(w, 10, 3, z, 10, 4, z, ns);
            }
            for (int x = 2; x < 9; x += 2) fill(w, x, 3, 15, x, 4, 15, we);
            const Block stairs = s.registry->with(s.block("stone_brick_stairs"), "facing", "north");
            smoothBox(w, 4, 1, 5, 6, 1, 7, false);
            smoothBox(w, 4, 2, 6, 6, 2, 7, false);
            smoothBox(w, 4, 3, 7, 6, 3, 7, false);
            for (int x = 4; x <= 6; ++x) {
                put(w, stairs, x, 1, 4);
                put(w, stairs, x, 2, 5);
                put(w, stairs, x, 3, 6);
            }
            std::array<bool, 12> eyes{};
            bool all = true;
            for (bool& e : eyes) {
                e = w.random.nextFloat() > 0.9f;
                all = all && e;
            }
            static const std::array<std::tuple<const char*, int, int>, 12> kFrames = {{{"north", 4, 8}, {"north", 5, 8}, {"north", 6, 8}, {"south", 4, 12}, {"south", 5, 12}, {"south", 6, 12},
                                                                                     {"east", 3, 9}, {"east", 3, 10}, {"east", 3, 11}, {"west", 7, 9}, {"west", 7, 10}, {"west", 7, 11}}};
            for (std::size_t i = 0; i < 12; ++i) {
                const auto& [facing, x, z] = kFrames[i];
                put(w, s.registry->with(s.registry->with(s.block("end_portal_frame"), "facing", facing), "eye", eyes[i] ? "true" : "false"), x, 3, z);
            }
            if (all) {
                for (int z = 9; z <= 11; ++z) {
                    for (int x = 4; x <= 6; ++x) put(w, s.block("end_portal"), x, 3, z);
                }
            }
            const int sx = frame.wx(5, 6), sy = frame.wy(3), sz = frame.wz(5, 6);
            if (w.chunkBox.isInside(sx, sy, sz)) w.set(sx, sy, sz, s.block("spawner")), w.region.addLoot(sx, sy, sz, "spawner:silverfish");
            break;
        }
        case Kind::Filler: {
            const Block air = s.block("cave_air");
            for (int i = 0; i < value; ++i) {
                for (int x = 0; x <= 4; ++x) put(w, bricks, x, 0, i);
                for (int y = 1; y <= 3; ++y) {
                    put(w, bricks, 0, y, i);
                    for (int x = 1; x <= 3; ++x) put(w, air, x, y, i);
                    put(w, bricks, 4, y, i);
                }
                for (int x = 0; x <= 4; ++x) put(w, bricks, x, 4, i);
            }
            break;
        }
    }
}

}  // namespace

bool strongholdStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                         StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    (void)context;
    if (def.kind != StructureSystem::Impl::Kind::Stronghold) return false;
    static const std::array<Weight, 11> kWeights = {{{Kind::Straight, 40, 0, 0}, {Kind::PrisonHall, 5, 5, 0}, {Kind::LeftTurn, 20, 0, 0}, {Kind::RightTurn, 20, 0, 0},
                                                     {Kind::RoomCrossing, 10, 6, 0}, {Kind::StraightStairsDown, 5, 5, 0}, {Kind::StairsDown, 5, 5, 0}, {Kind::FiveCrossing, 5, 4, 0},
                                                     {Kind::ChestCorridor, 5, 4, 0}, {Kind::Library, 10, 2, 0}, {Kind::PortalRoom, 20, 1, 0}}};
    for (std::int64_t tries = 0;; ++tries) {  // StrongholdStructure.generatePieces: again with the next seed until a portal room is in
        setLargeFeatureSeed(r, static_cast<std::int64_t>(static_cast<std::uint64_t>(s.seed) + static_cast<std::uint64_t>(tries)), chunkX, chunkZ);
        const int d = kHorizontalDirs[r.nextInt(4)];
        Builder g(r);
        g.weights.assign(kWeights.begin(), kWeights.end());
        g.pieces.push_back(Builder::make(Kind::Start, orientedBox(chunkX * 16 + 2, 64, chunkZ * 16 + 2, d, 5, 11, 5), d, 0));
        g.addChildren(0);
        while (!g.pending.empty()) {
            const std::size_t index = static_cast<std::size_t>(r.nextInt(static_cast<int>(g.pending.size())));
            const std::size_t next = g.pending[index];
            g.pending.erase(g.pending.begin() + static_cast<std::ptrdiff_t>(index));
            g.addChildren(next);
        }
        BoundingBox all = g.pieces[0]->box;
        for (const auto& p : g.pieces) all.encapsulate(p->box);
        const int max = 63 - 10;
        int y1 = all.span()[1] + kMinY + 1;
        if (y1 < max) y1 += r.nextInt(max - y1);
        const int dy = y1 - all.maxY;
        for (auto& p : g.pieces) {
            p->box = p->box.moved(0, dy, 0);
            p->frame.box = p->box;
        }
        if (!g.portal) continue;
        for (auto& p : g.pieces) start.pieces.push_back(std::move(p));
        stub = {chunkX * 16, 0, chunkZ * 16};
        return true;
    }
}

}  // namespace falcon::sdetail
