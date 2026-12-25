#include "falcon/world/structures.hpp"

#include "structures_internal.hpp"
#include "structure_jigsaw.hpp"
#include "structure_temples.hpp"
#include "structure_monument.hpp"
#include "structure_mansion.hpp"
#include "structure_stronghold.hpp"
#include "structure_fortress.hpp"
#include "structure_end_city.hpp"

#include "falcon/world/block_tags.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/features.hpp"
#include "falcon/worldgen/json_tree.hpp"

#include <algorithm>
#include <chrono>
#include <mutex>
#include <cmath>
#include <map>
#include <cstring>
#include <functional>
#include <limits>
#include <set>

namespace falcon {

using worldgen::JsonValue;

BoundingBox BoundingBox::fromCorners(int ax, int ay, int az, int bx, int by, int bz) {
    return {std::min(ax, bx), std::min(ay, by), std::min(az, bz), std::max(ax, bx), std::max(ay, by), std::max(az, bz)};
}

void BoundingBox::encapsulate(const BoundingBox& o) {
    minX = std::min(minX, o.minX);
    minY = std::min(minY, o.minY);
    minZ = std::min(minZ, o.minZ);
    maxX = std::max(maxX, o.maxX);
    maxY = std::max(maxY, o.maxY);
    maxZ = std::max(maxZ, o.maxZ);
}


namespace {
// ---------------------------------------------------------------------------------------------------------------
// Mineshafts (MineshaftStructure, MineshaftPieces)

class MineshaftPiece : public LegacyPiece {
public:
    enum class Kind { Room, Corridor, Crossing, Stairs } kind = Kind::Room;
    std::vector<BoundingBox> entrances;  // room
    bool rails = false, spider = false;  // corridor
    int sections = 0;
    int direction = kNorth;              // crossing
    bool twoFloored = false;
    const MineshaftWood* wood = nullptr;

    [[nodiscard]] const char* id() const override {
        switch (kind) {
            case Kind::Room: return "minecraft:msroom";
            case Kind::Corridor: return "minecraft:mscorridor";
            case Kind::Crossing: return "minecraft:mscrossing";
            case Kind::Stairs: return "minecraft:msstairs";
        }
        return "";
    }
    void postProcess(const PieceWorld& w) const override;

private:
    [[nodiscard]] bool invalid(const PieceWorld& w) const;
    void setPlanks(const PieceWorld& w, int x, int y, int z) const {
        if (!frame.isInterior(w, x, y, z)) return;
        const int px = frame.wx(x, z), py = frame.wy(y), pz = frame.wz(x, z);
        if (!w.faceSturdy(px, py, pz, kUp)) w.set(px, py, pz, wood->planks);
    }
    void support(const PieceWorld& w, int z) const;
    void pillarOrChain(const PieceWorld& w, int x, int y, int z) const;
    void minecartChest(const PieceWorld& w, int x, int y, int z) const;
};

// The layout (MineshaftPieces.createRandomShaftPiece, generateAndAddPiece and each piece's addChildren).
class MineshaftBuilder {
public:
    MineshaftBuilder(LegacyRandomSource& r, const MineshaftWood& wood) : r_(r), wood_(wood) {}
    std::vector<std::unique_ptr<MineshaftPiece>> pieces;

    std::unique_ptr<MineshaftPiece> make(MineshaftPiece::Kind kind, const BoundingBox& b, int orientation, int depth) const {
        auto p = std::make_unique<MineshaftPiece>();
        p->kind = kind;
        p->box = b;
        p->frame = Frame::make(b, orientation);
        p->frame.keep = wood_.keep;
        p->depth = depth;
        p->wood = &wood_;
        return p;
    }
    [[nodiscard]] bool collides(const BoundingBox& b) const {
        for (const auto& p : pieces) {
            if (p->box.intersects(b)) return true;
        }
        return false;
    }
    static BoundingBox at(int ax, int ay, int az, int bx, int by, int bz, int x, int y, int z) { return BoundingBox{ax, ay, az, bx, by, bz}.moved(x, y, z); }

    std::unique_ptr<MineshaftPiece> create(int x, int y, int z, int d, int depth) {
        const int selection = r_.nextInt(100);
        if (selection >= 80) {  // a crossing
            const int y1 = r_.nextInt(4) == 0 ? 6 : 2;
            BoundingBox b;
            switch (d) {
                case kSouth: b = at(-1, 0, 0, 3, y1, 4, x, y, z); break;
                case kWest: b = at(-4, 0, -1, 0, y1, 3, x, y, z); break;
                case kEast: b = at(0, 0, -1, 4, y1, 3, x, y, z); break;
                default: b = at(-1, 0, -4, 3, y1, 0, x, y, z); break;
            }
            if (collides(b)) return nullptr;
            auto p = make(MineshaftPiece::Kind::Crossing, b, -1, depth);
            p->direction = d;
            p->twoFloored = b.span()[1] > 3;
            return p;
        }
        if (selection >= 70) {  // stairs
            BoundingBox b;
            switch (d) {
                case kSouth: b = at(0, -5, 0, 2, 2, 8, x, y, z); break;
                case kWest: b = at(-8, -5, 0, 0, 2, 2, x, y, z); break;
                case kEast: b = at(0, -5, 0, 8, 2, 2, x, y, z); break;
                default: b = at(0, -5, -8, 2, 2, 0, x, y, z); break;
            }
            return collides(b) ? nullptr : make(MineshaftPiece::Kind::Stairs, b, d, depth);
        }
        for (int length = r_.nextInt(3) + 2; length > 0; --length) {  // a corridor, as long as fits
            const int l = length * 5 - 1;
            BoundingBox b;
            switch (d) {
                case kSouth: b = at(0, 0, 0, 2, 2, l, x, y, z); break;
                case kWest: b = at(-l, 0, 0, 0, 2, 2, x, y, z); break;
                case kEast: b = at(0, 0, 0, l, 2, 2, x, y, z); break;
                default: b = at(0, 0, -l, 2, 2, 0, x, y, z); break;
            }
            if (collides(b)) continue;
            auto p = make(MineshaftPiece::Kind::Corridor, b, d, depth);
            p->rails = r_.nextInt(3) == 0;
            p->spider = !p->rails && r_.nextInt(23) == 0;
            p->sections = (d == kNorth || d == kSouth ? b.span()[2] : b.span()[0]) / 5;
            return p;
        }
        return nullptr;
    }
    const BoundingBox* add(int x, int y, int z, int d, int depth) {
        if (depth > 8) return nullptr;
        const BoundingBox& start = pieces[0]->box;
        if (std::abs(x - start.minX) > 80 || std::abs(z - start.minZ) > 80) return nullptr;
        auto piece = create(x, y, z, d, depth + 1);
        if (!piece) return nullptr;
        pieces.push_back(std::move(piece));
        const std::size_t index = pieces.size() - 1;
        addChildren(index);
        return &pieces[index]->box;
    }
    void addChildren(std::size_t index) {
        const MineshaftPiece& p = *pieces[index];
        const BoundingBox b = p.box;
        const int depth = p.depth, o = p.frame.orientation < 0 ? kNorth : p.frame.orientation;
        switch (p.kind) {
            case MineshaftPiece::Kind::Room: {
                const int height = std::max(b.span()[1] - 4, 1);
                for (int side = 0; side < 4; ++side) {
                    const int span = side < 2 ? b.span()[0] : b.span()[2];
                    for (int pos = 0; pos < span;) {
                        pos += r_.nextInt(span);
                        if (pos + 3 > span) break;
                        const int y = b.minY + r_.nextInt(height) + 1;
                        const BoundingBox* c = nullptr;
                        switch (side) {
                            case 0: c = add(b.minX + pos, y, b.minZ - 1, kNorth, depth); break;
                            case 1: c = add(b.minX + pos, y, b.maxZ + 1, kSouth, depth); break;
                            case 2: c = add(b.minX - 1, y, b.minZ + pos, kWest, depth); break;
                            default: c = add(b.maxX + 1, y, b.minZ + pos, kEast, depth); break;
                        }
                        if (c != nullptr) {
                            BoundingBox e;
                            switch (side) {
                                case 0: e = {c->minX, c->minY, b.minZ, c->maxX, c->maxY, b.minZ + 1}; break;
                                case 1: e = {c->minX, c->minY, b.maxZ - 1, c->maxX, c->maxY, b.maxZ}; break;
                                case 2: e = {b.minX, c->minY, c->minZ, b.minX + 1, c->maxY, c->maxZ}; break;
                                default: e = {b.maxX - 1, c->minY, c->minZ, b.maxX, c->maxY, c->maxZ}; break;
                            }
                            pieces[index]->entrances.push_back(e);
                        }
                        pos += 4;
                    }
                }
                break;
            }
            case MineshaftPiece::Kind::Corridor: {
                const int end = r_.nextInt(4);
                int fx = b.minX, fz = b.minZ - 1, lx = b.minX - 1, lz = b.minZ, rx = b.maxX + 1, rz = b.minZ, ld = kWest, rd = kEast;  // north
                if (o == kSouth) fx = b.minX, fz = b.maxZ + 1, lx = b.minX - 1, lz = b.maxZ - 3, rx = b.maxX + 1, rz = b.maxZ - 3;
                else if (o == kWest) fx = b.minX - 1, fz = b.minZ, ld = kNorth, lx = b.minX, lz = b.minZ - 1, rd = kSouth, rx = b.minX, rz = b.maxZ + 1;
                else if (o == kEast) fx = b.maxX + 1, fz = b.minZ, ld = kNorth, lx = b.maxX - 3, lz = b.minZ - 1, rd = kSouth, rx = b.maxX - 3, rz = b.maxZ + 1;
                int d = o, x = fx, z = fz;
                if (end == 2) d = ld, x = lx, z = lz;
                else if (end == 3) d = rd, x = rx, z = rz;
                add(x, b.minY - 1 + r_.nextInt(3), z, d, depth);
                if (depth < 8) {
                    if (o != kNorth && o != kSouth) {
                        for (int cx = b.minX + 3; cx + 3 <= b.maxX; cx += 5) {
                            const int roll = r_.nextInt(5);
                            if (roll == 0) add(cx, b.minY, b.minZ - 1, kNorth, depth + 1);
                            else if (roll == 1) add(cx, b.minY, b.maxZ + 1, kSouth, depth + 1);
                        }
                    } else {
                        for (int cz = b.minZ + 3; cz + 3 <= b.maxZ; cz += 5) {
                            const int roll = r_.nextInt(5);
                            if (roll == 0) add(b.minX - 1, b.minY, cz, kWest, depth + 1);
                            else if (roll == 1) add(b.maxX + 1, b.minY, cz, kEast, depth + 1);
                        }
                    }
                }
                break;
            }
            case MineshaftPiece::Kind::Crossing: {
                const std::array<int, 4> n{b.minX + 1, b.minY, b.minZ - 1, kNorth}, s{b.minX + 1, b.minY, b.maxZ + 1, kSouth}, w{b.minX - 1, b.minY, b.minZ + 1, kWest},
                    e{b.maxX + 1, b.minY, b.minZ + 1, kEast};
                std::array<std::array<int, 4>, 3> order{n, w, e};
                if (p.direction == kSouth) order = {s, w, e};
                else if (p.direction == kWest) order = {n, s, w};
                else if (p.direction == kEast) order = {n, s, e};
                const bool two = p.twoFloored;
                for (const auto& a : order) add(a[0], a[1], a[2], a[3], depth);
                if (two) {
                    for (const auto& a : {n, w, e, s}) {
                        if (r_.nextBoolean()) add(a[0], b.minY + 4, a[2], a[3], depth);
                    }
                }
                break;
            }
            case MineshaftPiece::Kind::Stairs: {
                if (o == kSouth) add(b.minX, b.minY, b.maxZ + 1, kSouth, depth);
                else if (o == kWest) add(b.minX - 1, b.minY, b.minZ, kWest, depth);
                else if (o == kEast) add(b.maxX + 1, b.minY, b.minZ, kEast, depth);
                else add(b.minX, b.minY, b.minZ - 1, kNorth, depth);
                break;
            }
        }
    }

private:
    LegacyRandomSource& r_;
    const MineshaftWood& wood_;
};

bool MineshaftPiece::invalid(const PieceWorld& w) const {
    const BoundingBox& k = w.chunkBox;
    const int lo[3] = {std::max(box.minX - 1, k.minX), std::max(box.minY - 1, k.minY), std::max(box.minZ - 1, k.minZ)};
    const int hi[3] = {std::min(box.maxX + 1, k.maxX), std::min(box.maxY + 1, k.maxY), std::min(box.maxZ + 1, k.maxZ)};
    const BiomeId biome = w.biomeAt((lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2);
    if (biome < w.s.mineshaftBlockingSet.size() && w.s.mineshaftBlockingSet[biome]) return true;
    const auto liquid = [&](int x, int y, int z) { return w.s.isLiquid(w.get(x, y, z)); };
    for (int x = lo[0]; x <= hi[0]; ++x) {
        for (int z = lo[2]; z <= hi[2]; ++z) {
            if (liquid(x, lo[1], z) || liquid(x, hi[1], z)) return true;
        }
    }
    for (int x = lo[0]; x <= hi[0]; ++x) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            if (liquid(x, y, lo[2]) || liquid(x, y, hi[2])) return true;
        }
    }
    for (int z = lo[2]; z <= hi[2]; ++z) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            if (liquid(lo[0], y, z) || liquid(hi[0], y, z)) return true;
        }
    }
    return false;
}

void MineshaftPiece::support(const PieceWorld& w, int z) const {
    for (int x = 0; x <= 2; ++x) {
        if (w.s.isAir(frame.get(w, x, 3, z))) return;
    }
    const Block air = w.s.block("cave_air");
    frame.box3(w, 0, 0, z, 0, 1, z, w.s.registry->with(wood->fence, "west", "true"), air, false);
    frame.box3(w, 2, 0, z, 2, 1, z, w.s.registry->with(wood->fence, "east", "true"), air, false);
    if (w.random.nextInt(4) == 0) {
        frame.box3(w, 0, 2, z, 0, 2, z, wood->planks, air, false);
        frame.box3(w, 2, 2, z, 2, 2, z, wood->planks, air, false);
    } else {
        frame.box3(w, 0, 2, z, 2, 2, z, wood->planks, air, false);
        frame.maybeBlock(w, 0.05f, 1, 2, z - 1, w.s.block("wall_torch[facing=south]"));
        frame.maybeBlock(w, 0.05f, 1, 2, z + 1, w.s.block("wall_torch[facing=north]"));
    }
}

void MineshaftPiece::minecartChest(const PieceWorld& w, int x, int y, int z) const {
    const int px = frame.wx(x, z), py = frame.wy(y), pz = frame.wz(x, z);
    if (!w.chunkBox.isInside(px, py, pz)) return;
    if (!w.s.isAir(w.get(px, py, pz)) || w.s.isAir(w.get(px, py - 1, pz))) return;
    const bool northSouth = w.random.nextBoolean();
    frame.place(w, w.s.block(northSouth ? "rail[shape=north_south]" : "rail[shape=east_west]"), x, y, z);
    (void)w.random.nextLong();  // (the chest minecart's loot seed)
    auto cart = std::make_shared<NbtTag>(NbtTag::compound());  // (the session puts it there and fills it: GameSession::spawnStructureEntity)
    cart->put("id", NbtTag::ofString("minecraft:chest_minecart"));
    cart->put("LootTable", NbtTag::ofString("chests/abandoned_mineshaft"));
    w.region.addEntity(px, py, pz, std::move(cart));
}

void MineshaftPiece::pillarOrChain(const PieceWorld& w, int x, int y, int z) const {
    const int px = frame.wx(x, z), wy = frame.wy(y), pz = frame.wz(x, z);
    if (!w.chunkBox.isInside(px, wy, pz)) return;
    static const char* const kReplaceable[] = {"air", "cave_air", "void_air", "water", "lava", "glow_lichen", "seagrass", "tall_seagrass"};
    static const char* const kFalling[] = {"sand", "red_sand", "gravel", "anvil", "chipped_anvil", "damaged_anvil", "dragon_egg"};
    const auto named = [&](Block b, const char* const* list, std::size_t n) {
        const std::string& name = w.s.nameOf(b);
        for (std::size_t i = 0; i < n; ++i) {
            if (name == list[i]) return true;
        }
        return false;
    };
    bool below = true, above = true;
    for (int distance = 1; below || above; ++distance) {
        if (below) {
            const Block b = w.get(px, wy - distance, pz);
            const bool empty = named(b, kReplaceable, 8) && w.s.nameOf(b) != "lava";
            if (!empty && w.faceSturdy(px, wy - distance, pz, kUp)) {
                for (int py = wy - distance + 1; py < wy; ++py) w.set(px, py, pz, wood->log);
                return;
            }
            below = distance <= 20 && empty && wy - distance > kMinY + 1;
        }
        if (above) {
            const Block b = w.get(px, wy + distance, pz);
            const bool empty = named(b, kReplaceable, 8);
            const bool fallingBlock = named(b, kFalling, 7) || w.s.nameOf(b).find("_concrete_powder") != std::string::npos;
            // Block.canSupportCenter: the corridor's own fence standing on the planks holds a chain too, so where there is a support no pillar goes down.
            // ponytail: a full bottom face, fences, walls and chains; not every other block with a post in the middle.
            const std::string& hanger = w.s.nameOf(b);
            const bool post = hanger.ends_with("_fence") || hanger.ends_with("_wall") || hanger == "iron_chain";
            if (!empty && (post || w.faceSturdy(px, wy + distance, pz, kDown)) && !fallingBlock) {
                w.set(px, wy + 1, pz, wood->fence);
                const Block chain = w.s.block("iron_chain");
                for (int py = wy + 2; py < wy + distance; ++py) w.set(px, py, pz, chain);
                return;
            }
            above = distance <= 50 && empty && wy + distance < kMaxY - 1;
        }
    }
}

void MineshaftPiece::postProcess(const PieceWorld& w) const {
    if (invalid(w)) return;
    const Block air = w.s.block("cave_air");
    const BoundingBox& b = box;
    switch (kind) {
        case Kind::Room: {
            frame.box3(w, b.minX, b.minY + 1, b.minZ, b.maxX, std::min(b.minY + 3, b.maxY), b.maxZ, air, air, false);
            for (const BoundingBox& e : entrances) frame.box3(w, e.minX, e.maxY - 2, e.minZ, e.maxX, e.maxY, e.maxZ, air, air, false);
            frame.upperHalfSphere(w, b.minX, b.minY + 4, b.minZ, b.maxX, b.maxY, b.maxZ, air, false);
            break;
        }
        case Kind::Crossing: {
            if (twoFloored) {
                frame.box3(w, b.minX + 1, b.minY, b.minZ, b.maxX - 1, b.minY + 2, b.maxZ, air, air, false);
                frame.box3(w, b.minX, b.minY, b.minZ + 1, b.maxX, b.minY + 2, b.maxZ - 1, air, air, false);
                frame.box3(w, b.minX + 1, b.maxY - 2, b.minZ, b.maxX - 1, b.maxY, b.maxZ, air, air, false);
                frame.box3(w, b.minX, b.maxY - 2, b.minZ + 1, b.maxX, b.maxY, b.maxZ - 1, air, air, false);
                frame.box3(w, b.minX + 1, b.minY + 3, b.minZ + 1, b.maxX - 1, b.minY + 3, b.maxZ - 1, air, air, false);
            } else {
                frame.box3(w, b.minX + 1, b.minY, b.minZ, b.maxX - 1, b.maxY, b.maxZ, air, air, false);
                frame.box3(w, b.minX, b.minY, b.minZ + 1, b.maxX, b.maxY, b.maxZ - 1, air, air, false);
            }
            for (const auto& [x, z] : {std::pair{b.minX + 1, b.minZ + 1}, std::pair{b.minX + 1, b.maxZ - 1}, std::pair{b.maxX - 1, b.minZ + 1}, std::pair{b.maxX - 1, b.maxZ - 1}}) {
                if (!w.s.isAir(frame.get(w, x, b.maxY + 1, z))) frame.box3(w, x, b.minY, z, x, b.maxY, z, wood->planks, air, false);
            }
            for (int x = b.minX; x <= b.maxX; ++x) {
                for (int z = b.minZ; z <= b.maxZ; ++z) setPlanks(w, x, b.minY - 1, z);
            }
            break;
        }
        case Kind::Stairs: {
            frame.box3(w, 0, 5, 0, 2, 7, 1, air, air, false);
            frame.box3(w, 0, 0, 7, 2, 2, 8, air, air, false);
            for (int i = 0; i < 5; ++i) frame.box3(w, 0, 5 - i - (i < 4 ? 1 : 0), 2 + i, 2, 7 - i, 2 + i, air, air, false);
            break;
        }
        case Kind::Corridor: {
            const int length = sections * 5 - 1;
            const Block web = w.s.block("cobweb");
            frame.box3(w, 0, 0, 0, 2, 1, length, air, air, false);
            frame.maybeBox(w, 0.8f, 0, 2, 0, 2, 2, length, air, air, false, false);
            if (spider) frame.maybeBox(w, 0.6f, 0, 0, 0, 2, 1, length, web, air, false, true);
            bool placedSpider = false;  // ponytail: per chunk; the game keeps it on the piece across chunks (load order)
            for (int section = 0; section < sections; ++section) {
                const int z = 2 + section * 5;
                support(w, z);
                static constexpr std::array<std::tuple<float, int, int>, 8> kWebs = {{{0.1f, 0, -1}, {0.1f, 2, -1}, {0.1f, 0, 1}, {0.1f, 2, 1}, {0.05f, 0, -2}, {0.05f, 2, -2}, {0.05f, 0, 2}, {0.05f, 2, 2}}};
                for (const auto& [chance, x, dz] : kWebs) {
                    if (!frame.isInterior(w, x, 2, z + dz) || !(w.random.nextFloat() < chance)) continue;
                    // two sturdy neighbours (inside the chunk) facing the web
                    const int px = frame.wx(x, z + dz), py = frame.wy(2), pz = frame.wz(x, z + dz);
                    int count = 0;
                    for (int d = 0; d < 6 && count < 2; ++d) {
                        const int nx = px + kStep[d][0], ny = py + kStep[d][1], nz = pz + kStep[d][2];
                        if (w.chunkBox.isInside(nx, ny, nz) && w.faceSturdy(nx, ny, nz, d ^ 1)) ++count;
                    }
                    if (count >= 2) frame.place(w, web, x, 2, z + dz);
                }
                if (w.random.nextInt(100) == 0) minecartChest(w, 2, 0, z - 1);
                if (w.random.nextInt(100) == 0) minecartChest(w, 0, 0, z + 1);
                if (spider && !placedSpider) {
                    const int nz = z - 1 + w.random.nextInt(3);
                    const int px = frame.wx(1, nz), py = frame.wy(0), pz = frame.wz(1, nz);
                    if (w.chunkBox.isInside(px, py, pz) && frame.isInterior(w, 1, 0, nz)) {
                        placedSpider = true;
                        w.set(px, py, pz, w.s.block("spawner"));
                        w.region.addLoot(px, py, pz, "spawner:cave_spider");
                    }
                }
            }
            for (int x = 0; x <= 2; ++x) {
                for (int z = 0; z <= length; ++z) setPlanks(w, x, -1, z);
            }
            const auto doubleSupport = [&](int z) {
                for (const int x : {0, 2}) {
                    if (w.s.registry->state(frame.get(w, x, -1, z)).block == w.s.registry->state(wood->planks).block) pillarOrChain(w, x, -1, z);
                }
            };
            doubleSupport(2);
            if (sections > 1) doubleSupport(length - 2);
            if (rails) {
                const Block rail = w.s.block("rail[shape=north_south]");
                for (int z = 0; z <= length; ++z) {
                    const Block floor = frame.get(w, 1, -1, z);
                    if (!w.s.isAir(floor) && w.s.solidRender(floor)) frame.maybeBlock(w, frame.isInterior(w, 1, 0, z) ? 0.7f : 0.9f, 1, 0, z, rail);
                }
            }
            break;
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Buried treasure (BuriedTreasurePieces)

class BuriedTreasurePiece : public LegacyPiece {
public:
    [[nodiscard]] const char* id() const override { return "minecraft:btp"; }
    void postProcess(const PieceWorld& w) const override {
        const int x = box.minX, z = box.minZ;
        for (int y = w.region.storedHeight(Heightmap::OceanFloorWG, x, z); y > kMinY; --y) {
            const Block current = w.get(x, y, z), below = w.get(x, y - 1, z);
            const std::string& n = w.s.nameOf(below);
            if (n != "sandstone" && n != "stone" && n != "andesite" && n != "granite" && n != "diorite") continue;
            const Block soft = !w.s.isAir(current) && !w.s.isLiquid(current) ? current : w.s.block("sand");
            for (int d = 0; d < 6; ++d) {
                const int rx = x + kStep[d][0], ry = y + kStep[d][1], rz = z + kStep[d][2];
                const Block s = w.get(rx, ry, rz);
                if (!w.s.isAir(s) && !w.s.isLiquid(s)) continue;
                const Block under = w.get(rx, ry - 1, rz);
                w.set(rx, ry, rz, (w.s.isAir(under) || w.s.isLiquid(under)) && d != kUp ? below : soft);
            }
            createChest(w, x, y, z, "chests/buried_treasure");
            return;
        }
    }
};

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Starts

bool StructureSystem::Impl::inRings(const Set& set, int x, int z, StructureContext& context) const {
    for (Set::Ring& ring : ringsOf(set)) {  // (only the one it can be has its biomes searched)
        if (std::abs(ring.x - x) <= 7 && std::abs(ring.z - z) <= 7 && ringChunk(set, ring, context) == std::pair{x, z}) return true;
    }
    return false;
}

std::deque<StructureSystem::Impl::Set::Ring>& StructureSystem::Impl::ringsOf(const Set& set) const {
    std::call_once(set.rings->once, [&] { drawRings(seed, set.distance, set.spread, set.count, set.rings->drawn); });
    return set.rings->drawn;
}

std::pair<int, int> StructureSystem::Impl::ringChunk(const Set& set, Set::Ring& ring, StructureContext& context) const {
    std::call_once(ring.once, [&] { ring.chunk = settleRing(ring, set.preferred, [&](int qx, int qy, int qz) { return context.noiseBiome(qx, qy, qz); }); });
    return ring.chunk;
}

std::unique_ptr<StructureStart> StructureSystem::Impl::generate(int structure, int chunkX, int chunkZ, StructureContext& context) const {
    const Structure& def = structures[static_cast<std::size_t>(structure)];
    LegacyRandomSource r(0);
    setLargeFeatureSeed(r, seed, chunkX, chunkZ);
    auto start = std::make_unique<StructureStart>();
    start->structure = structure;
    start->chunkX = chunkX;
    start->chunkZ = chunkZ;
    std::array<int, 3> stub{};
    switch (def.kind) {
        case Kind::Unsupported: return nullptr;
        case Kind::JungleTemple:
        case Kind::DesertPyramid:
        case Kind::SwampHut:
            if (!templeStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::EndCity:
            if (!endCityStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::Fortress:
            if (!fortressStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::NetherFossil:
            if (!templateStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::Stronghold:
            if (!strongholdStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::Mansion:
            if (!mansionStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::Monument:
            if (!monumentStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::Jigsaw:
            if (!jigsawStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::OceanRuin:
        case Kind::RuinedPortal:
        case Kind::Shipwreck:
        case Kind::Igloo:
            if (!templateStructure(*this, def, chunkX, chunkZ, r, context, *start, stub)) return nullptr;
            break;
        case Kind::Mineshaft: {
            (void)r.nextDouble();
            const int west = chunkX * 16 + 2, north = chunkZ * 16 + 2;
            const int maxX = west + 7 + r.nextInt(6);
            const int maxY = 54 + r.nextInt(6);
            const int maxZ = north + 7 + r.nextInt(6);
            const MineshaftWood& wood = def.mesa ? *mesaWood : *normalWood;
            MineshaftBuilder builder(r, wood);
            builder.pieces.push_back(builder.make(MineshaftPiece::Kind::Room, {west, 50, north, maxX, maxY, maxZ}, -1, 0));
            builder.addChildren(0);
            BoundingBox all = builder.pieces[0]->box;
            for (std::size_t i = 1; i < builder.pieces.size(); ++i) all.encapsulate(builder.pieces[i]->box);
            int dy = 0;
            constexpr int kSea = 63;
            if (def.mesa) {
                const auto c = all.center();
                const int height = context.baseHeight(c[0], c[2], false);
                const int target = height <= kSea ? kSea : r.nextInt(height - kSea + 1) + kSea;
                dy = target - c[1];
            } else {
                const int max = kSea - 10;
                int y1 = all.span()[1] + kMinY + 1;
                if (y1 < max) y1 += r.nextInt(max - y1);
                dy = y1 - all.maxY;
            }
            for (auto& p : builder.pieces) {
                p->box = p->box.moved(0, dy, 0);
                p->frame.box = p->box;
                for (BoundingBox& e : p->entrances) e = e.moved(0, dy, 0);
                start->pieces.push_back(std::move(p));
            }
            stub = {chunkX * 16 + 8, 50 + dy, chunkZ * 16};
            break;
        }
        case Kind::BuriedTreasure: {
            const int x = chunkX * 16 + 8, z = chunkZ * 16 + 8;
            stub = {x, context.baseHeight(x, z, true) - 1, z};
            auto piece = std::make_unique<BuriedTreasurePiece>();
            piece->box = {chunkX * 16 + 9, 90, chunkZ * 16 + 9, chunkX * 16 + 9, 90, chunkZ * 16 + 9};
            piece->frame = Frame::make(piece->box, -1);
            start->pieces.push_back(std::move(piece));
            break;
        }
    }
    const BiomeId biome = context.noiseBiome(stub[0] >> 2, stub[1] >> 2, stub[2] >> 2);
    if (start->pieces.empty() || (!context.anyBiome && (biome >= def.biomes.size() || !def.biomes[biome]))) return nullptr;
    start->box = start->pieces[0]->box;
    for (const auto& p : start->pieces) start->box.encapsulate(p->box);
    if (def.terrain != 0) start->box = {start->box.minX - 12, start->box.minY - 12, start->box.minZ - 12, start->box.maxX + 12, start->box.maxY + 12, start->box.maxZ + 12};  // (Structure.adjustBoundingBox)
    return start;
}

// ---------------------------------------------------------------------------------------------------------------
// Loading

namespace {

// A biome holder set: "ns:biome", "#ns:tag", or a list of either; tags read from data/minecraft/tags/worldgen/biome.
class BiomeTags {
public:
    BiomeTags(const std::filesystem::path& dir, const worldgen::BiomeRegistry& biomes) : dir_(dir), biomes_(biomes) {}
    std::vector<bool> set(const JsonValue* v) {
        std::vector<bool> out(biomes_.size(), false);
        add(v, out, 0);
        return out;
    }
    std::vector<bool> set(const std::string& name) {
        std::vector<bool> out(biomes_.size(), false);
        addName(name, out, 0);
        return out;
    }

private:
    void addName(const std::string& text, std::vector<bool>& out, int depth) {
        if (!text.empty() && text[0] == '#') {
            if (depth > 16) return;
            JsonValue tag;
            std::string err;
            if (!worldgen::parseJsonFile(dir_ / (stripNs(text.substr(1)) + ".json"), tag, err)) return;
            add(tag.find("values"), out, depth + 1);
            return;
        }
        if (const BiomeId id = biomes_.find(text); id < out.size()) out[id] = true;
    }
    void add(const JsonValue* v, std::vector<bool>& out, int depth) {
        if (v == nullptr) return;
        if (v->isString()) addName(v->text, out, depth);
        else if (v->isArray()) {
            for (const JsonValue& e : v->items) {
                if (e.isString()) addName(e.text, out, depth);
                else if (const JsonValue* id = e.find("id")) addName(id->text, out, depth);
            }
        }
    }
    std::filesystem::path dir_;
    const worldgen::BiomeRegistry& biomes_;
};

}  // namespace

StructureSystem::~StructureSystem() = default;
void StructureSystem::setSupport(const BlockSupport& support) { impl_->support = &support; }

std::unique_ptr<StructureSystem> StructureSystem::load(const std::filesystem::path& dataDir, const worldgen::BiomeRegistry& biomes, const BlockRegistry& registry,
                                                       const BlockTags& tags, const CollisionShapes& shapes, std::int64_t seed, std::string& error,
                                                       const std::vector<worldgen::BiomeId>* possibleBiomes) {
    auto system = std::unique_ptr<StructureSystem>(new StructureSystem());
    system->impl_ = std::make_unique<Impl>();
    Impl& impl = *system->impl_;
    impl.registry = &registry;
    impl.biomes = &biomes;
    impl.seed = seed;
    impl.faceFull = buildFaceFullTable(registry, shapes);
    impl.tags = &tags;
    impl.dataDir = dataDir;
    impl.tagDir = dataDir / "data" / "minecraft" / "tags" / "worldgen" / "structure";
    const std::filesystem::path worldgen = dataDir / "data" / "minecraft" / "worldgen";
    BiomeTags biomeTags(dataDir / "data" / "minecraft" / "tags" / "worldgen" / "biome", biomes);

    // The launcher's state tables: how each state turns and mirrors.
    static std::weak_ptr<const Impl::StateTables> sharedTables;
    if (auto kept = sharedTables.lock(); kept && kept->registry == &registry) {
        impl.tables = std::move(kept);
    } else {
        auto made = std::make_shared<Impl::StateTables>();
        made->registry = &registry;
        Impl::StateTables& tab = *made;
        JsonValue blocks;
        std::string err;
        if (worldgen::parseJsonFile(dataDir / "worldgen" / "blocks" / "structure-blocks.json", blocks, err)) {
            if (const JsonValue* rot = blocks.find("rotate"); rot && rot->isArray()) {
                tab.rotate.reserve(rot->items.size());  // (its size known: no doubling, a quarter of a MB here and below)
                for (const JsonValue& e : rot->items) {
                    std::array<std::uint16_t, 3> t{};
                    for (std::size_t i = 0; i < 3 && i < e.items.size(); ++i) {
                        std::int32_t n = 0;
                        (void)e.items[i].toInt(n);
                        t[i] = static_cast<std::uint16_t>(n);
                    }
                    tab.rotate.push_back(t);
                }
            }
            if (const JsonValue* mir = blocks.find("mirror"); mir && mir->isArray()) {
                tab.mirror.reserve(mir->items.size());
                for (const JsonValue& e : mir->items) {
                    std::array<std::uint16_t, 2> t{};
                    for (std::size_t i = 0; i < 2 && i < e.items.size(); ++i) {
                        std::int32_t n = 0;
                        (void)e.items[i].toInt(n);
                        t[i] = static_cast<std::uint16_t>(n);
                    }
                    tab.mirror.push_back(t);
                }
            }
        }
        tab.fullBlock.assign(registry.stateCount(), false);
        tab.lootContainer.assign(registry.stateCount(), false);
        if (const JsonValue* full = blocks.find("full_block"); full && full->isArray()) {
            for (std::size_t i = 0; i < full->items.size() && i < tab.fullBlock.size(); ++i) tab.fullBlock[i] = full->items[i].boolean;
        }
        if (const JsonValue* loot = blocks.find("loot_containers"); loot && loot->isArray()) {
            for (const JsonValue& e : loot->items) {
                std::int32_t id = -1;
                if (e.toInt(id) && id >= 0 && static_cast<std::size_t>(id) < tab.lootContainer.size()) tab.lootContainer[static_cast<std::size_t>(id)] = true;
            }
        }
        if (tab.rotate.size() != registry.stateCount()) tab.rotate.clear();  // (another game version: no turning)
        if (tab.mirror.size() != registry.stateCount()) tab.mirror.clear();
        sharedTables = made;
        // (FALCON_LOW_MEM: held for good, ~0.3 MB: when the Overworld's structures are let go in the Nether, reading the 1.4 MB file again
        // there wanted a 3.4 MB block the heap no longer had)
        if (std::getenv("FALCON_LOW_MEM") != nullptr) {
            static std::shared_ptr<const Impl::StateTables> held;
            held = made;
        }
        impl.tables = std::move(made);
    }

    static const char* const kSteps[] = {"raw_generation", "lakes", "local_modifications", "underground_structures", "surface_structures", "strongholds",
                                         "underground_ores", "underground_decoration", "fluid_springs", "vegetal_decoration", "top_layer_modification"};
    std::map<std::string, std::filesystem::path> structureFiles, setFiles;
    std::error_code ec;
    for (const auto& e : std::filesystem::directory_iterator(worldgen / "structure", ec)) {
        if (e.path().extension() == ".json") structureFiles["minecraft:" + e.path().stem().string()] = e.path();
    }
    for (const auto& e : std::filesystem::directory_iterator(worldgen / "structure_set", ec)) {
        if (e.path().extension() == ".json") setFiles["minecraft:" + e.path().stem().string()] = e.path();
    }
    if (structureFiles.empty()) {
        error = "no structures in " + (worldgen / "structure").string();
        return nullptr;
    }
    impl.mineshaftBlockingSet = biomeTags.set(std::string("#minecraft:mineshaft_blocking"));
    impl.monumentSurrounding = biomeTags.set(std::string("#minecraft:required_ocean_monument_surrounding"));
    impl.byStep.assign(std::size(kSteps), {});
    for (const auto& [name, file] : structureFiles) {
        JsonValue v;
        std::string err;
        Impl::Structure s;
        s.name = name;
        if (worldgen::parseJsonFile(file, v, err)) {
            s.type = v.find("type") ? stripNs(v.find("type")->text) : std::string();
            s.biomes = biomeTags.set(v.find("biomes"));
            if (const JsonValue* ta = v.find("terrain_adaptation")) {
                s.terrain = ta->text == "bury" ? 1 : ta->text == "beard_thin" ? 2 : ta->text == "beard_box" ? 3 : ta->text == "encapsulate" ? 4 : 0;
            }
            const std::string step = v.find("step") ? v.find("step")->text : std::string();
            for (std::size_t i = 0; i < std::size(kSteps); ++i) {
                if (step == kSteps[i]) s.step = static_cast<int>(i);
            }
            if (s.type == "mineshaft") {
                s.kind = Impl::Kind::Mineshaft;
                s.mesa = v.find("mineshaft_type") != nullptr && v.find("mineshaft_type")->text == "mesa";
            } else if (s.type == "buried_treasure") {
                s.kind = Impl::Kind::BuriedTreasure;
            } else if (s.type == "shipwreck") {
                s.kind = Impl::Kind::Shipwreck;
                s.beached = v.find("is_beached") != nullptr && v.find("is_beached")->boolean;
            } else if (s.type == "igloo") {
                s.kind = Impl::Kind::Igloo;
            } else if (s.type == "end_city") {
                s.kind = Impl::Kind::EndCity;
            } else if (s.type == "fortress") {
                s.kind = Impl::Kind::Fortress;
            } else if (s.type == "nether_fossil") {
                s.kind = Impl::Kind::NetherFossil;
                const JsonValue* h = v.find("height");
                const auto anchor = [&](const JsonValue* a) -> std::pair<int, int> {
                    std::int32_t n = 0;
                    if (a == nullptr) return {0, 0};
                    if (const JsonValue* x = a->find("absolute")) return {0, x->toInt(n) ? n : 0};
                    if (const JsonValue* x = a->find("above_bottom")) return {1, x->toInt(n) ? n : 0};
                    if (const JsonValue* x = a->find("below_top")) return {2, x->toInt(n) ? n : 0};
                    return {0, 0};
                };
                if (h != nullptr) s.height = {anchor(h->find("min_inclusive")), anchor(h->find("max_inclusive"))};  // (uniform)
            } else if (s.type == "stronghold") {
                s.kind = Impl::Kind::Stronghold;
            } else if (s.type == "woodland_mansion") {
                s.kind = Impl::Kind::Mansion;
            } else if (s.type == "ocean_monument") {
                s.kind = Impl::Kind::Monument;
            } else if (s.type == "jungle_temple") {
                s.kind = Impl::Kind::JungleTemple;
            } else if (s.type == "desert_pyramid") {
                s.kind = Impl::Kind::DesertPyramid;
            } else if (s.type == "swamp_hut") {
                s.kind = Impl::Kind::SwampHut;
            } else if (s.type == "jigsaw") {
                auto j = std::make_shared<JigsawDef>();
                const auto num = [&](const JsonValue* x, int fallback) {
                    std::int32_t n = fallback;
                    if (x != nullptr) (void)x->toInt(n);
                    return n;
                };
                j->startPool = v.find("start_pool") ? v.find("start_pool")->text : std::string();
                j->startJigsaw = v.find("start_jigsaw_name") ? v.find("start_jigsaw_name")->text : std::string();
                j->maxDepth = num(v.find("size"), 0);
                if (const JsonValue* d = v.find("max_distance_from_center")) {
                    if (d->isNumber()) j->maxHorizontal = j->maxVertical = num(d, 80);
                    else j->maxHorizontal = num(d->find("horizontal"), 0), j->maxVertical = num(d->find("vertical"), 4064);
                }
                if (const JsonValue* h = v.find("start_height")) {
                    if (h->find("type") != nullptr && stripNs(h->find("type")->text) == "uniform") {
                        const auto anchor = [&](const JsonValue* a) {
                            if (a == nullptr) return 0;
                            if (const JsonValue* x = a->find("absolute")) return num(x, 0);
                            if (const JsonValue* x = a->find("above_bottom")) return kMinY + num(x, 0);
                            if (const JsonValue* x = a->find("below_top")) return kMaxY - 1 - num(x, 0);
                            return 0;
                        };
                        j->startHeight = {1, anchor(h->find("min_inclusive")), anchor(h->find("max_inclusive"))};
                    } else if (const JsonValue* x = h->find("absolute")) {
                        j->startHeight.lo = num(x, 0);
                    } else if (const JsonValue* y = h->find("above_bottom")) {
                        j->startHeight.lo = kMinY + num(y, 0);
                    }
                }
                j->useExpansionHack = v.find("use_expansion_hack") != nullptr && v.find("use_expansion_hack")->boolean;
                if (const JsonValue* p = v.find("project_start_to_heightmap")) j->projectTo = p->text == "OCEAN_FLOOR_WG" ? 1 : 0;
                if (const JsonValue* p = v.find("dimension_padding")) {
                    if (p->isNumber()) j->paddingBottom = j->paddingTop = num(p, 0);
                    else j->paddingBottom = num(p->find("bottom"), 0), j->paddingTop = num(p->find("top"), 0);
                }
                j->waterlogging = !(v.find("liquid_settings") != nullptr && v.find("liquid_settings")->text == "ignore_waterlogging");
                if (const JsonValue* a = v.find("pool_aliases")) j->aliases = *a;
                if (j->maxDepth >= 0 && j->maxDepth <= 20 && j->maxHorizontal >= 1 && j->maxHorizontal <= 128) {
                    s.kind = Impl::Kind::Jigsaw;
                    s.jigsaw = j;
                }
            } else if (s.type == "ocean_ruin") {
                s.kind = Impl::Kind::OceanRuin;
                s.warm = v.find("biome_temp") != nullptr && v.find("biome_temp")->text == "warm";
                if (const JsonValue* x = v.find("large_probability")) (void)x->toFloat(s.largeProbability);
                if (const JsonValue* x = v.find("cluster_probability")) (void)x->toFloat(s.clusterProbability);
            } else if (s.type == "ruined_portal") {
                s.kind = Impl::Kind::RuinedPortal;
                if (const JsonValue* setups = v.find("setups"); setups && setups->isArray()) {
                    for (const JsonValue& e : setups->items) {
                        PortalSetup p;
                        static const char* const kPlacements[] = {"on_land_surface", "partly_buried", "on_ocean_floor", "in_mountain", "underground", "in_nether"};
                        const std::string placement = e.find("placement") ? e.find("placement")->text : std::string();
                        for (int i = 0; i < 6; ++i) {
                            if (placement == kPlacements[i]) p.placement = i;
                        }
                        if (const JsonValue* x = e.find("air_pocket_probability")) (void)x->toFloat(p.airPocket);
                        if (const JsonValue* x = e.find("mossiness")) (void)x->toFloat(p.mossiness);
                        if (const JsonValue* x = e.find("weight")) (void)x->toFloat(p.weight);
                        const auto flag = [&](const char* key) { return e.find(key) != nullptr && e.find(key)->boolean; };
                        p.overgrown = flag("overgrown");
                        p.vines = flag("vines");
                        p.canBeCold = flag("can_be_cold");
                        p.blackstone = flag("replace_with_blackstone");
                        s.portalSetups.push_back(p);
                    }
                }
            }
        }
        impl.byStep[static_cast<std::size_t>(s.step)].push_back(static_cast<int>(impl.structures.size()));
        impl.structures.push_back(std::move(s));
    }
    const auto structureIndex = [&](const std::string& name) {
        for (std::size_t i = 0; i < impl.structures.size(); ++i) {
            if (impl.structures[i].name == name) return static_cast<int>(i);
        }
        return -1;
    };
    std::vector<std::string> exclusionNames;
    for (const auto& [name, file] : setFiles) {
        JsonValue v;
        std::string err;
        Impl::Set set;
        set.name = name;
        std::string exclusion;
        if (worldgen::parseJsonFile(file, v, err)) {
            if (const JsonValue* list = v.find("structures"); list && list->isArray()) {
                for (const JsonValue& e : list->items) {
                    std::int32_t weight = 1;
                    if (const JsonValue* wv = e.find("weight")) (void)wv->toInt(weight);
                    const int index = e.find("structure") ? structureIndex(e.find("structure")->text) : -1;
                    if (index >= 0) set.structures.emplace_back(index, weight);
                }
            }
            if (const JsonValue* p = v.find("placement")) {
                const std::string type = p->find("type") ? stripNs(p->find("type")->text) : std::string();
                const auto num = [&](const char* key, int fallback) {
                    std::int32_t n = fallback;
                    if (const JsonValue* x = p->find(key)) (void)x->toInt(n);
                    return n;
                };
                set.salt = num("salt", 0);
                if (const JsonValue* f = p->find("frequency")) (void)f->toFloat(set.frequency);
                const std::string method = p->find("frequency_reduction_method") ? p->find("frequency_reduction_method")->text : std::string();
                set.reduction = method == "legacy_type_1" ? 1 : method == "legacy_type_2" ? 2 : method == "legacy_type_3" ? 3 : 0;
                if (type == "random_spread") {
                    set.placement = Impl::Set::Placement::RandomSpread;
                    set.spacing = num("spacing", 1);
                    set.separation = num("separation", 0);
                    set.triangular = p->find("spread_type") != nullptr && p->find("spread_type")->text == "triangular";
                } else if (type == "concentric_rings") {
                    set.placement = Impl::Set::Placement::ConcentricRings;
                    set.distance = num("distance", 0);
                    set.spread = num("spread", 0);
                    set.count = num("count", 0);
                    set.preferred = biomeTags.set(p->find("preferred_biomes"));
                }
                if (const JsonValue* offset = p->find("locate_offset"); offset && offset->isArray() && offset->items.size() == 3) {
                    for (int i = 0; i < 3; ++i) (void)offset->items[static_cast<std::size_t>(i)].toInt(set.locateOffset[static_cast<std::size_t>(i)]);
                }
                if (const JsonValue* zone = p->find("exclusion_zone")) {
                    exclusion = zone->find("other_set") ? zone->find("other_set")->text : std::string();
                    std::int32_t range = 0;
                    if (const JsonValue* c = zone->find("chunk_count")) (void)c->toInt(range);
                    set.exclusionRange = range;
                }
            }
        }
        if (possibleBiomes != nullptr) {
            set.possible = false;
            for (const auto& [index, weight] : set.structures) {
                const auto& allowed = impl.structures[static_cast<std::size_t>(index)].biomes;
                for (const worldgen::BiomeId b : *possibleBiomes) set.possible = set.possible || (b < allowed.size() && allowed[b]);
            }
        }
        exclusionNames.push_back(exclusion);
        impl.sets.push_back(std::move(set));
    }
    for (std::size_t i = 0; i < impl.sets.size(); ++i) {
        for (std::size_t j = 0; j < impl.sets.size(); ++j) {
            if (!exclusionNames[i].empty() && impl.sets[j].name == (exclusionNames[i].find(':') == std::string::npos ? "minecraft:" + exclusionNames[i] : exclusionNames[i])) {
                impl.sets[i].exclusionSet = static_cast<int>(j);
            }
        }
    }

    // The woods (MineshaftStructure.Type).
    const auto wood = [&](const char* log, const char* planks, const char* fence) {
        auto w = std::make_unique<MineshaftWood>();
        w->log = impl.block(log);
        w->planks = impl.block(planks);
        w->fence = impl.block(fence);
        for (const char* n : {planks, log, fence, "iron_chain"}) w->keep.push_back(impl.blockIndex(n));
        return w;
    };
    impl.normalWood = wood("oak_log", "oak_planks", "oak_fence");
    impl.mesaWood = wood("dark_oak_log", "dark_oak_planks", "dark_oak_fence");
    return system;
}

std::vector<std::shared_ptr<const StructureStart>> StructureSystem::createStarts(int chunkX, int chunkZ, StructureContext& context) const {
    const Impl& impl = *impl_;
    std::vector<std::shared_ptr<const StructureStart>> out;
    for (const Impl::Set& set : impl.sets) {
        if (!set.possible || set.structures.empty() || !impl.isStructureChunk(set, chunkX, chunkZ, context)) continue;
        auto start = impl.startOfSet(set, chunkX, chunkZ, context);
        if (start) out.push_back(std::move(start));
    }
    return out;
}

std::unique_ptr<StructureStart> StructureSystem::Impl::startOfSet(const Set& set, int chunkX, int chunkZ, StructureContext& context) const {
    if (set.structures.size() == 1) return generate(set.structures[0].first, chunkX, chunkZ, context);
    std::vector<std::pair<int, int>> options = set.structures;  // (ChunkGenerator.tryGenerateStructure's weighted choice)
    LegacyRandomSource r(0);
    setLargeFeatureSeed(r, seed, chunkX, chunkZ);
    while (!options.empty()) {
        int total = 0;
        for (const auto& o : options) total += o.second;
        int choice = r.nextInt(total);
        std::size_t index = 0;
        for (; index < options.size(); ++index) {
            choice -= options[index].second;
            if (choice < 0) break;
        }
        if (auto start = generate(options[index].first, chunkX, chunkZ, context)) return start;
        options.erase(options.begin() + static_cast<std::ptrdiff_t>(index));
    }
    return nullptr;
}

std::vector<int> StructureSystem::structuresNamed(const std::string& idOrTag) const {
    const Impl& impl = *impl_;
    const auto full = [](std::string n) { return n.find(':') == std::string::npos ? "minecraft:" + n : n; };
    std::vector<int> out;
    if (idOrTag.empty() || idOrTag[0] != '#') {
        for (std::size_t i = 0; i < impl.structures.size(); ++i) {
            if (impl.structures[i].name == full(idOrTag)) out.push_back(static_cast<int>(i));
        }
        return out;
    }
    std::set<std::string> seen;  // (a tag may name structures and other tags)
    const std::function<void(const std::string&)> collect = [&](const std::string& tag) {
        if (!seen.insert(tag).second) return;
        JsonValue v;
        std::string error;
        if (!worldgen::parseJsonFile(impl.tagDir / (stripNs(tag) + ".json"), v, error)) return;
        const JsonValue* values = v.find("values");
        if (values == nullptr || !values->isArray()) return;
        for (const JsonValue& e : values->items) {
            const std::string name = e.isString() ? e.text : (e.find("id") ? e.find("id")->text : std::string());
            if (name.empty()) continue;
            if (name[0] == '#') collect(name.substr(1));
            else
                for (std::size_t i = 0; i < impl.structures.size(); ++i) {
                    if (impl.structures[i].name == full(name) && std::find(out.begin(), out.end(), static_cast<int>(i)) == out.end()) out.push_back(static_cast<int>(i));
                }
        }
    };
    collect(idOrTag.substr(1));
    return out;
}

std::optional<StructureSystem::Located> StructureSystem::locate(const std::vector<int>& wanted, int x, int y, int z, StructureContext& context, int radius,
                                                                const std::function<bool(const Located&)>& skip) const {
    const Impl& impl = *impl_;
    const auto isWanted = [&](int s) { return std::find(wanted.begin(), wanted.end(), s) != wanted.end(); };
    const auto distSqr = [&](int px, int py, int pz) {
        const double dx = px - x, dy = py - y, dz = pz - z;
        return dx * dx + dy * dy + dz * dz;
    };
    std::optional<Located> best;
    double bestDist = std::numeric_limits<double>::max();
    // (StructureCheck: only the frequency is asked of a placement before the start is made)
    const auto startAt = [&](const Impl::Set& set, int cx, int cz) -> std::optional<Located> {
        if (set.frequency < 1.0f && !impl.reduced(set, cx, cz)) return std::nullopt;
        const auto start = impl.startOfSet(set, cx, cz, context);
        if (!start || !isWanted(start->structure)) return std::nullopt;
        const Located found{cx * 16 + set.locateOffset[0], set.locateOffset[1], cz * 16 + set.locateOffset[2], start->structure};
        return skip && skip(found) ? std::nullopt : std::optional<Located>(found);
    };
    std::vector<const Impl::Set*> spread;
    for (const Impl::Set& set : impl.sets) {
        if (!set.possible) continue;
        bool any = false;
        for (const auto& [s, weight] : set.structures) any = any || isWanted(s);
        if (!any) continue;
        if (set.placement == Impl::Set::Placement::RandomSpread) {
            spread.push_back(&set);
        } else if (set.placement == Impl::Set::Placement::ConcentricRings) {  // the ring chunk nearest by its middle
            std::optional<Located> ringBest;
            double ringDist = std::numeric_limits<double>::max();
            // (all 128 strongholds' biome searches took the Wii 19.5 s: the nearest draws first, until none left can be nearer than what was found)
            std::vector<std::pair<double, Impl::Set::Ring*>> order;
            for (Impl::Set::Ring& ring : impl.ringsOf(set)) {
                const double dx = std::max(0, std::abs(ring.x * 16 + 8 - x) - 112), dz = std::max(0, std::abs(ring.z * 16 + 8 - z) - 112);
                order.emplace_back(dx * dx + (32.0 - y) * (32.0 - y) + dz * dz, &ring);
            }
            std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            for (const auto& [least, ring] : order) {
                if (ringBest && least >= ringDist) break;
                const auto [cx, cz] = impl.ringChunk(set, *ring, context);
                const double d = distSqr(cx * 16 + 8, 32, cz * 16 + 8);
                if (ringBest && d >= ringDist) continue;
                if (const auto found = startAt(set, cx, cz)) {
                    ringBest = found;
                    ringDist = d;
                }
            }
            if (ringBest && distSqr(ringBest->x, ringBest->y, ringBest->z) < bestDist) {
                best = ringBest;
                bestDist = distSqr(ringBest->x, ringBest->y, ringBest->z);
            }
        }
    }
    const int cx0 = floorDiv(x, 16), cz0 = floorDiv(z, 16);
    for (int k = 0; k <= radius && !spread.empty(); ++k) {
        bool foundOnRing = false;
        for (const Impl::Set* set : spread) {
            std::optional<Located> first;  // (getNearestGeneratedStructure: the first start on the ring, not the nearest)
            for (int j = -k; j <= k && !first; ++j) {
                const bool edgeJ = j == -k || j == k;
                for (int i = -k; i <= k && !first; ++i) {
                    if (!edgeJ && i != -k && i != k) continue;
                    const auto [cx, cz] = impl.potentialChunk(*set, cx0 + set->spacing * j, cz0 + set->spacing * i);
                    first = startAt(*set, cx, cz);
                }
            }
            if (!first) continue;
            foundOnRing = true;
            const double d = distSqr(first->x, first->y, first->z);
            if (d < bestDist) {
                best = first;
                bestDist = d;
            }
        }
        if (foundOnRing) return best;
    }
    return best;
}

std::shared_ptr<const StructureStart> StructureSystem::generateStart(int structure, int chunkX, int chunkZ, StructureContext& context) const {
    if (structure < 0 || static_cast<std::size_t>(structure) >= impl_->structures.size()) return nullptr;
    return impl_->generate(structure, chunkX, chunkZ, context);
}

std::vector<std::size_t> startOrder(const std::vector<std::array<int, 2>>& chunks) {
    // (a LongOpenHashSet of 32 places: a chunk goes to the place its key's hash names, or the next free one, and the set is read from the end)
    // ponytail: more than 24 starts of one structure over a chunk would make the game's set grow, and are left in this order.
    std::array<int, 32> table;
    table.fill(-1);
    std::vector<std::size_t> sorted(chunks.size()), out;
    for (std::size_t i = 0; i < sorted.size(); ++i) sorted[i] = i;
    std::sort(sorted.begin(), sorted.end(), [&](std::size_t a, std::size_t b) { return chunks[a] < chunks[b]; });  // (as the game finds them)
    if (chunks.size() > 24) return sorted;
    for (const std::size_t i : sorted) {
        const std::uint64_t key = static_cast<std::uint32_t>(chunks[i][0]) | static_cast<std::uint64_t>(static_cast<std::uint32_t>(chunks[i][1])) << 32;
        if (key == 0) {
            out.push_back(i);  // (the empty key is kept apart, and comes first)
            continue;
        }
        std::uint64_t h = key * 0x9E3779B97F4A7C15ULL;
        h ^= h >> 32;
        h ^= h >> 16;
        std::size_t at = h & 31;
        while (table[at] >= 0) at = (at + 1) & 31;
        table[at] = static_cast<int>(i);
    }
    for (std::size_t at = 32; at-- > 0;) {
        if (table[at] >= 0) out.push_back(static_cast<std::size_t>(table[at]));
    }
    return out;
}

void StructureSystem::placeStep(int step, DecorationRegion& region, WorldgenRandom& random, std::int64_t decorationSeed,
                                const std::vector<std::shared_ptr<const StructureStart>>& starts,
                                const std::function<worldgen::BiomeId(int, int, int)>& biomeAt,
                                const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)>& placeFeature) const {
    const Impl& impl = *impl_;
    if (step < 0 || static_cast<std::size_t>(step) >= impl.byStep.size()) return;
    const int cx = region.chunkX() * 16, cz = region.chunkZ() * 16;
    const BoundingBox chunkBox{cx, kMinY + 1, cz, cx + 15, kMaxY - 1, cz + 15};  // (ChunkGenerator.getWritableArea)
    const auto& inStep = impl.byStep[static_cast<std::size_t>(step)];
    for (std::size_t index = 0; index < inStep.size(); ++index) {
        random.setFeatureSeed(decorationSeed, static_cast<int>(index), step);
        std::vector<const StructureStart*> mine;
        std::vector<std::array<int, 2>> at;
        for (const auto& start : starts) {
            if (start->structure != inStep[index]) continue;
            mine.push_back(start.get());
            at.push_back({start->chunkX, start->chunkZ});
        }
        for (const std::size_t next : startOrder(at)) {
            const StructureStart* const start = mine[next];
            if (!start->box.intersects(chunkBox)) continue;
            const BoundingBox& first = start->pieces[0]->box;
            const PieceWorld w{impl, region, random, chunkBox, biomeAt, {first.minX + (first.maxX - first.minX + 1) / 2, first.minY, first.minZ + (first.maxZ - first.minZ + 1) / 2},
                               placeFeature ? &placeFeature : nullptr};
            for (const auto& piece : start->pieces) {
                if (piece->box.intersects(chunkBox)) static_cast<const LegacyPiece&>(*piece).postProcess(w);
            }
            if (impl.structures[static_cast<std::size_t>(start->structure)].kind == Impl::Kind::Mansion) mansionAfterPlace(w, *start);  // (Structure.afterPlace)
        }
    }
}

std::shared_ptr<const StructureStart> StructureSystem::jigsawAt(const std::string& pool, const std::string& target, int depth, const std::array<int, 3>& at, StructureContext& context, bool keepJigsaws) const {
    Impl::Structure def;
    auto jigsaw = std::make_shared<JigsawDef>();
    jigsaw->startPool = pool, jigsaw->startJigsaw = target, jigsaw->maxDepth = depth, jigsaw->maxHorizontal = 128, jigsaw->keepJigsaws = keepJigsaws;
    def.kind = Impl::Kind::Jigsaw;
    def.jigsaw = std::move(jigsaw);
    context.anyBiome = true;
    LegacyRandomSource r(static_cast<std::int64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));  // (the level's own random)
    auto start = std::make_shared<StructureStart>();
    std::array<int, 3> stub{};
    if (!sdetail::jigsawStructure(*impl_, def, at[0] >> 4, at[2] >> 4, r, context, *start, stub, &at) || start->pieces.empty()) return nullptr;
    start->box = start->pieces[0]->box;
    for (const auto& piece : start->pieces) start->box.encapsulate(piece->box);
    return start;
}

void StructureSystem::useWorldTemplates(const std::filesystem::path& generated) const {
    std::lock_guard<std::mutex> lock(impl_->templateMutex);
    impl_->worldTemplates = generated;
}

void StructureSystem::forgetTemplate(const std::string& name) const {
    std::lock_guard<std::mutex> lock(impl_->templateMutex);
    const auto it = impl_->templates.find(name);
    if (it == impl_->templates.end()) return;
    impl_->templateBytes -= std::min(impl_->templateBytes, it->second.bytes);
    impl_->templateUse.erase(it->second.use);
    impl_->templates.erase(it);
}

std::optional<std::array<int, 3>> StructureSystem::templateSize(const std::string& name) const {
    const auto t = impl_->templateNamed(name);
    return t->palettes.empty() ? std::nullopt : std::optional(t->size);
}

void StructureSystem::templateData(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, const std::function<void(const std::array<int, 3>&, const NbtTag&)>& block,
                                   const std::function<void(const std::array<double, 3>&, const NbtTag&)>& entity) const {
    const auto t = impl_->templateNamed(name);
    if (t->palettes.empty()) return;
    const std::vector<TemplateBlock>& blocks = t->palettes.front();
    for (std::size_t i = blocks.size() - t->nbts.front().size(); i < blocks.size(); ++i) {
        const auto data = t->nbtOf(0, i);
        const auto p = sdetail::transformPos(blocks[i].at(), mirror, rotation, {});
        if (data) block({at[0] + p[0], at[1] + p[1], at[2] + p[2]}, *data);
    }
    for (const TemplateEntity& e : t->entities) {
        const auto p = sdetail::transformPos(e.pos, mirror, rotation, {});
        if (e.nbt) entity({at[0] + p[0] + 0.5, static_cast<double>(at[1] + p[1]), at[2] + p[2] + 0.5}, *e.nbt);
    }
}

std::shared_ptr<const StructureStart> StructureSystem::templateAt(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, float integrity) const {
    if (impl_->templateNamed(name)->palettes.empty()) return nullptr;
    auto piece = std::make_unique<sdetail::TemplatePiece>();
    piece->tmpl = impl_->templateNamed(name);
    piece->templateName = name;
    piece->position = at;
    piece->rotation = rotation;
    piece->mirror = mirror;
    piece->box = sdetail::templateBox(*piece->tmpl, at, rotation, {}, mirror);
    if (integrity < 1.0f) {  // ponytail: which blocks are left out goes by their place, not by the command's seed
        auto rot = std::make_shared<Processor>();
        rot->kind = Processor::Kind::BlockRot;
        rot->integrity = integrity;
        piece->extraProcessors.push_back(std::move(rot));
    }
    auto start = std::make_shared<StructureStart>();
    start->box = piece->box;
    start->pieces.push_back(std::move(piece));
    return start;
}

void StructureSystem::placeStart(const StructureStart& start, DecorationRegion& region, WorldgenRandom& random, const std::function<worldgen::BiomeId(int, int, int)>& biomeAt,
                                 const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)>& placeFeature) const {
    const int cx = region.chunkX() * 16, cz = region.chunkZ() * 16;
    const BoundingBox chunkBox{cx, kMinY + 1, cz, cx + 15, kMaxY - 1, cz + 15};
    const BoundingBox& first = start.pieces[0]->box;
    const PieceWorld w{*impl_, region, random, chunkBox, biomeAt, {first.minX + (first.maxX - first.minX + 1) / 2, first.minY, first.minZ + (first.maxZ - first.minZ + 1) / 2}, placeFeature ? &placeFeature : nullptr};
    for (const auto& piece : start.pieces) {
        if (piece->box.intersects(chunkBox)) static_cast<const LegacyPiece&>(*piece).postProcess(w);
    }
}

namespace {
// Beardifier's kernel and contributions.
float bury(float x, float y, float z) {
    const float squared = (x * x + y * y) + z * z;
    return squared >= 36.0f ? 0.0f : 1.0f - std::sqrt(squared) / 6.0f;
}
const std::array<float, 13824>& beardKernel() {
    static const std::array<float, 13824> kernel = [] {
        std::array<float, 13824> k{};
        for (std::size_t i = 0; i < k.size(); ++i) {
            const double z = static_cast<double>(i / 576) - 12.0, x = static_cast<double>((i / 24) % 24) - 12.0, y = static_cast<double>(i % 24) - 12.0 + 0.5;
            k[i] = static_cast<float>(std::pow(2.718281828459045, -((x * x + y * y) + z * z) / 16.0));
        }
        return k;
    }();
    return kernel;
}
double fastInvSqrt(double v) {  // Mth.fastInvSqrt
    const double half = 0.5 * v;
    std::int64_t bits = 0;
    std::memcpy(&bits, &v, sizeof bits);
    bits = 6910469410427058090LL - (bits >> 1);
    double e = 0;
    std::memcpy(&e, &bits, sizeof e);
    return e * (1.5 - half * e * e);
}
float beard(int x, int y, int z, int groundDelta) {
    const int ix = x + 12, iy = y + 12, iz = z + 12;
    if (ix < 0 || ix >= 24 || iy < 0 || iy >= 24 || iz < 0 || iz >= 24) return 0.0f;
    const float vertical = static_cast<float>(groundDelta) + 0.5f;
    const float squared = (static_cast<float>(x) * static_cast<float>(x) + vertical * vertical) + static_cast<float>(z) * static_cast<float>(z);
    const float factor = (-vertical * static_cast<float>(fastInvSqrt(static_cast<double>(squared / 2.0f)))) / 2.0f;
    return factor * beardKernel()[static_cast<std::size_t>((iz * 24 + ix) * 24 + iy)];
}
}  // namespace

std::pair<int, int> StructureSystem::beardify(float* density, int chunkX, int chunkZ, int minY, int height, const std::vector<std::shared_ptr<const StructureStart>>& starts) const {
    struct Rigid {
        BoundingBox box;
        int adjustment, groundDelta;
    };
    std::vector<Rigid> rigids;
    std::vector<std::array<int, 3>> junctions;
    const int bx = chunkX * 16, bz = chunkZ * 16;
    bool any = false;
    BoundingBox affected;
    const auto include = [&](const BoundingBox& b) {
        if (!any) affected = b, any = true;
        else affected.encapsulate(b);
    };
    for (const auto& start : starts) {
        const int adjustment = impl_->structures[static_cast<std::size_t>(start->structure)].terrain;
        if (adjustment == 0) continue;
        for (const auto& piece : start->pieces) {
            const BoundingBox& b = piece->box;
            if (!(b.maxX >= bx - 12 && b.minX <= bx + 15 + 12 && b.maxZ >= bz - 12 && b.minZ <= bz + 15 + 12)) continue;
            const auto* pool = dynamic_cast<const sdetail::PoolPiece*>(piece.get());
            if (pool == nullptr) {
                rigids.push_back({b, adjustment, 0});
                include(b);
                continue;
            }
            if (pool->element->rigid) {
                rigids.push_back({b, adjustment, pool->groundLevelDelta});
                include(b);
            }
            for (const sdetail::Junction& j : pool->junctions) {
                if (j.x > bx - 12 && j.z > bz - 12 && j.x < bx + 15 + 12 && j.z < bz + 15 + 12) {
                    junctions.push_back({j.x, j.groundY, j.z});
                    include({j.x, j.groundY, j.z, j.x, j.groundY, j.z});
                }
            }
        }
    }
    if (!any) return {0, -1};
    std::pair<int, int> reached{std::numeric_limits<int>::max(), std::numeric_limits<int>::min()};
    for (const Rigid& r : rigids) {
        const int ground = r.box.minY + r.groundDelta;
        reached = {std::min(reached.first, std::min(ground, r.box.minY) - 12), std::max(reached.second, std::max(ground, r.box.maxY) + 12)};
    }
    for (const auto& j : junctions) reached = {std::min(reached.first, j[1] - 12), std::max(reached.second, j[1] + 12)};
    if (density == nullptr) return reached;
    struct Near {
        const Rigid* rigid;
        int dx, dz, lowest, highest;
    };
    std::vector<Near> near;
    std::vector<std::array<int, 3>> nearJunctions;
    affected = {affected.minX - 24, affected.minY - 24, affected.minZ - 24, affected.maxX + 24, affected.maxY + 24, affected.maxZ + 24};
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const int wx = bx + x, wz = bz + z;
            if (wx < affected.minX || wx > affected.maxX || wz < affected.minZ || wz > affected.maxZ) continue;
            float* column = density + static_cast<std::size_t>(height) * static_cast<std::size_t>(x + 16 * z);
            // What reaches this column at all (12 blocks at the most, both ways and up and down): a village has dozens of pieces, and asking each at
            // every height was 7 % of the worker's time there. The order stays, the sums are the same to the bit.
            near.clear();
            nearJunctions.clear();
            int lowest = std::numeric_limits<int>::max(), highest = std::numeric_limits<int>::min();
            for (const Rigid& r : rigids) {
                const BoundingBox& b = r.box;
                const int dx = std::max(0, std::max(b.minX - wx, wx - b.maxX));
                const int dz = std::max(0, std::max(b.minZ - wz, wz - b.maxZ));
                if (dx >= 12 || dz >= 12) continue;
                const int ground = b.minY + r.groundDelta;
                near.push_back({&r, dx, dz, std::min(ground, b.minY) - 12, std::max(ground, b.maxY) + 12});
                lowest = std::min(lowest, near.back().lowest), highest = std::max(highest, near.back().highest);
            }
            for (const auto& j : junctions) {
                if (std::abs(wx - j[0]) > 12 || std::abs(wz - j[2]) > 12) continue;
                nearJunctions.push_back(j);
                lowest = std::min(lowest, j[1] - 12), highest = std::max(highest, j[1] + 12);
            }
            for (int yi = 0; yi < height; ++yi) {
                const int y = minY + yi;
                if (y < lowest || y > highest || y < affected.minY || y > affected.maxY) continue;
                float value = 0.0f;
                for (const Near& n : near) {
                    if (y < n.lowest || y > n.highest) continue;
                    const Rigid& r = *n.rigid;
                    const BoundingBox& b = r.box;
                    const int dx = n.dx, dz = n.dz;
                    const int ground = b.minY + r.groundDelta;
                    const int dy = y - ground;
                    int distanceY = 0;
                    switch (r.adjustment) {
                        case 1:
                        case 2: distanceY = dy; break;
                        case 3: distanceY = std::max(0, std::max(ground - y, y - b.maxY)); break;
                        case 4: distanceY = std::max(0, std::max(b.minY - y, y - b.maxY)); break;
                        default: break;
                    }
                    switch (r.adjustment) {
                        case 1: value += bury(static_cast<float>(dx), static_cast<float>(distanceY) / 2.0f, static_cast<float>(dz)); break;
                        case 2:
                        case 3: value += beard(dx, distanceY, dz, dy) * 0.8f; break;
                        case 4: value += bury(static_cast<float>(dx) / 2.0f, static_cast<float>(distanceY) / 2.0f, static_cast<float>(dz) / 2.0f) * 0.8f; break;
                        default: break;
                    }
                }
                for (const auto& j : nearJunctions) {
                    const int dy = y - j[1];
                    if (dy < -12 || dy > 12) continue;
                    value += beard(wx - j[0], dy, wz - j[2], dy) * 0.4f;
                }
                column[yi] += value;
            }
        }
    }
    return reached;
}

const std::string& StructureSystem::structureName(int structure) const { return impl_->structures[static_cast<std::size_t>(structure)].name; }
std::size_t StructureSystem::structureCount() const { return impl_->structures.size(); }
int StructureSystem::maxReach() const {  // (mineshafts reach 80 blocks from their room, jigsaws their max distance and a piece more)
    int reach = 6;
    for (const auto& s : impl_->structures) {
        if (s.jigsaw) reach = std::max(reach, (s.jigsaw->maxHorizontal + 48) / 16 + 1);
    }
    return reach;
}
std::vector<std::pair<int, int>> StructureSystem::ringChunks(const std::string& set, StructureContext& context) const {
    for (const auto& s : impl_->sets) {
        if (s.name != set || s.placement != Impl::Set::Placement::ConcentricRings) continue;
        std::vector<std::pair<int, int>> out;
        for (Impl::Set::Ring& ring : impl_->ringsOf(s)) out.push_back(impl_->ringChunk(s, ring, context));
        return out;
    }
    return {};
}
std::vector<std::string> StructureSystem::unsupported() const {
    std::vector<std::string> out;
    for (const auto& s : impl_->structures) {
        if (s.kind == Impl::Kind::Unsupported) out.push_back(s.name + " (" + s.type + ")");
    }
    return out;
}

}  // namespace falcon
