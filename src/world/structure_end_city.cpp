// End cities (EndCityStructure, EndCityPieces; docs/horizon-parity-gaps.md §1.5). Horizon is a behaviour reference only (LGPL).

#include "structure_end_city.hpp"

#include "structure_templates.hpp"

#include <optional>

namespace falcon::sdetail {
namespace {

// A piece while the city is laid out: its template, where, how turned, and its genDepth (the collision tag of its batch).
struct Draft {
    const char* name;
    std::shared_ptr<const StructureTemplate> tmpl;
    std::array<int, 3> position{};
    int rotation = 0;
    bool overwrite = true;
    int depth = 0;
    BoundingBox box;
};

enum class Section { HouseTower, Tower, TowerBridge, FatTower };

constexpr int kMaxGenDepth = 8;
constexpr std::array<std::pair<int, std::array<int, 3>>, 4> kTowerBridges = {{{0, {1, -1, 0}}, {1, {6, -1, 1}}, {3, {0, -1, 5}}, {2, {5, -1, 6}}}};
constexpr std::array<std::pair<int, std::array<int, 3>>, 4> kFatTowerBridges = {{{0, {4, -1, 0}}, {1, {12, -1, 4}}, {3, {0, -1, 8}}, {2, {8, -1, 12}}}};

class Assembly {
public:
    Assembly(const StructureSystem::Impl& s, LegacyRandomSource& r) : s_(s), r_(r) {}

    [[nodiscard]] Draft draft(const char* name, const std::array<int, 3>& position, int rotation, bool overwrite) const {
        Draft d{name, s_.templateNamed(std::string("minecraft:end_city/") + name), position, rotation, overwrite, 0, {}};
        d.box = templateBox(*d.tmpl, position, rotation, {0, 0, 0}, 0);
        return d;
    }
    // EndCityPieces.addPiece (StructureTemplate.calculateConnectedPosition(offset, ZERO)), added to `pieces`.
    Draft push(std::vector<Draft>& pieces, const Draft& parent, const std::array<int, 3>& offset, const char* name, int rotation, bool overwrite) const {
        Draft child = draft(name, parent.position, rotation, overwrite);
        const auto a = transformPos(offset, 0, parent.rotation, {0, 0, 0});
        const auto b = transformPos({0, 0, 0}, 0, rotation, {0, 0, 0});
        const std::array<int, 3> d{a[0] - b[0], a[1] - b[1], a[2] - b[2]};
        for (int i = 0; i < 3; ++i) child.position[static_cast<std::size_t>(i)] += d[static_cast<std::size_t>(i)];
        child.box = child.box.moved(d[0], d[1], d[2]);
        pieces.push_back(child);
        return child;
    }
    // EndCityPieces.recursiveChildren: a batch of children, kept when it hits nothing but its parent's own batch.
    bool children(Section section, int depth, const Draft& parent, const std::array<int, 3>& offset, std::vector<Draft>& pieces) {
        if (depth > kMaxGenDepth) return false;
        std::vector<Draft> batch;
        if (!generate(section, depth, parent, offset, batch)) return false;
        const int tag = r_.nextInt();
        for (Draft& child : batch) {
            child.depth = tag;
            for (const Draft& other : pieces) {
                if (!other.box.intersects(child.box)) continue;
                if (other.depth != parent.depth) return false;
                break;  // (only the first piece it hits counts)
            }
        }
        pieces.insert(pieces.end(), batch.begin(), batch.end());
        return true;
    }

private:
    static int turned(int rotation, int by) { return (rotation + by) & 3; }

    bool generate(Section section, int depth, const Draft& parent, const std::array<int, 3>& offset, std::vector<Draft>& pieces) {
        const int rotation = parent.rotation;
        switch (section) {
            case Section::HouseTower: {
                if (depth > kMaxGenDepth) return false;
                Draft last = push(pieces, parent, offset, "base_floor", rotation, true);
                const int design = r_.nextInt(3);
                if (design == 0) {
                    (void)push(pieces, last, {-1, 4, -1}, "base_roof", rotation, true);
                } else if (design == 1) {
                    last = push(pieces, last, {-1, 0, -1}, "second_floor_2", rotation, false);
                    last = push(pieces, last, {-1, 8, -1}, "second_roof", rotation, false);
                    (void)children(Section::Tower, depth + 1, last, {0, 0, 0}, pieces);
                } else {
                    last = push(pieces, last, {-1, 0, -1}, "second_floor_2", rotation, false);
                    last = push(pieces, last, {-1, 4, -1}, "third_floor_2", rotation, false);
                    last = push(pieces, last, {-1, 8, -1}, "third_roof", rotation, true);
                    (void)children(Section::Tower, depth + 1, last, {0, 0, 0}, pieces);
                }
                return true;
            }
            case Section::Tower: {
                const int x = 3 + r_.nextInt(2);
                const int z = 3 + r_.nextInt(2);
                Draft last = push(pieces, parent, {x, -3, z}, "tower_base", rotation, true);
                last = push(pieces, last, {0, 7, 0}, "tower_piece", rotation, true);
                std::optional<Draft> bridge;
                if (r_.nextInt(3) == 0) bridge = last;
                const int height = 1 + r_.nextInt(3);
                for (int i = 0; i < height; ++i) {
                    last = push(pieces, last, {0, 4, 0}, "tower_piece", rotation, true);
                    if (i < height - 1 && r_.nextBoolean()) bridge = last;
                }
                if (bridge) {
                    for (const auto& [turn, at] : kTowerBridges) {
                        if (!r_.nextBoolean()) continue;
                        const Draft end = push(pieces, *bridge, at, "bridge_end", turned(rotation, turn), true);
                        (void)children(Section::TowerBridge, depth + 1, end, {0, 0, 0}, pieces);
                    }
                } else if (depth != 7) {
                    return children(Section::FatTower, depth + 1, last, {0, 0, 0}, pieces);
                }
                (void)push(pieces, last, {-1, 4, -1}, "tower_top", rotation, true);
                return true;
            }
            case Section::TowerBridge: {
                const int length = r_.nextInt(4) + 1;
                Draft last = push(pieces, parent, {0, 0, -4}, "bridge_piece", rotation, true);
                pieces.back().depth = -1;
                last.depth = -1;
                int nextY = 0;
                for (int i = 0; i < length; ++i) {
                    if (r_.nextBoolean()) {
                        last = push(pieces, last, {0, nextY, -4}, "bridge_piece", rotation, true);
                        nextY = 0;
                    } else {
                        if (r_.nextBoolean()) last = push(pieces, last, {0, nextY, -4}, "bridge_steep_stairs", rotation, true);
                        else last = push(pieces, last, {0, nextY, -8}, "bridge_gentle_stairs", rotation, true);
                        nextY = 4;
                    }
                }
                if (!ship_ && r_.nextInt(10 - depth) == 0) {
                    const int x = -8 + r_.nextInt(8);
                    const int z = -70 + r_.nextInt(10);
                    (void)push(pieces, last, {x, nextY, z}, "ship", rotation, true);
                    ship_ = true;
                } else if (!children(Section::HouseTower, depth + 1, last, {-3, nextY + 1, -11}, pieces)) {
                    return false;
                }
                (void)push(pieces, last, {4, nextY, 0}, "bridge_end", turned(rotation, 2), true);
                pieces.back().depth = -1;
                return true;
            }
            case Section::FatTower: {
                Draft last = push(pieces, parent, {-3, 4, -3}, "fat_tower_base", rotation, true);
                last = push(pieces, last, {0, 4, 0}, "fat_tower_middle", rotation, true);
                for (int i = 0; i < 2 && r_.nextInt(3) != 0; ++i) {
                    last = push(pieces, last, {0, 8, 0}, "fat_tower_middle", rotation, true);
                    for (const auto& [turn, at] : kFatTowerBridges) {
                        if (!r_.nextBoolean()) continue;
                        const Draft end = push(pieces, last, at, "bridge_end", turned(rotation, turn), true);
                        (void)children(Section::TowerBridge, depth + 1, end, {0, 0, 0}, pieces);
                    }
                }
                (void)push(pieces, last, {-2, 8, -2}, "fat_tower_top", rotation, true);
                return true;
            }
        }
        return false;
    }

    const StructureSystem::Impl& s_;
    LegacyRandomSource& r_;
    bool ship_ = false;  // TOWER_BRIDGE_GENERATOR.shipCreated
};

}  // namespace

bool endCityStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                      StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    if (def.kind != StructureSystem::Impl::Kind::EndCity) return false;
    // (EndCityStructure.findGenerationPoint: the lowest of four corners round the chunk's middle, as for woodland mansions)
    const int x = chunkX * 16 + 7, z = chunkZ * 16 + 7;
    const int rotation = r.nextInt(4);
    const int sx = rotation == 0 || rotation == 3 ? 5 : -5, sz = rotation == 0 || rotation == 1 ? 5 : -5;
    const auto first = [&](int px, int pz) { return context.baseHeight(px, pz, false) - 1; };
    const int y = std::min({first(x, z), first(x, z + sz), first(x + sx, z), first(x + sx, z + sz)});
    if (y < 60) return false;
    stub = {x, y, z};
    // EndCityPieces.startHouseTower
    Assembly a(s, r);
    std::vector<Draft> pieces;
    Draft last = a.draft("base_floor", {x, y, z}, rotation, true);
    pieces.push_back(last);
    last = a.push(pieces, last, {-1, 0, -1}, "second_floor_1", rotation, false);
    last = a.push(pieces, last, {-1, 4, -1}, "third_floor_1", rotation, false);
    last = a.push(pieces, last, {-1, 8, -1}, "third_roof", rotation, true);
    (void)a.children(Section::Tower, 1, last, {0, 0, 0}, pieces);
    for (const Draft& d : pieces) {
        auto piece = makeTemplatePiece(s, "minecraft:ecp", std::string("minecraft:end_city/") + d.name, d.position, d.rotation, 0, {0, 0, 0});
        piece->handler = TemplatePiece::Handler::EndCity;
        piece->ignore = {"structure_block"};
        if (!d.overwrite) piece->ignore.push_back("air");
        piece->depth = d.depth;
        start.pieces.push_back(std::move(piece));
    }
    return true;
}

}  // namespace falcon::sdetail
