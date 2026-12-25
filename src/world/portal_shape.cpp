#include "falcon/world/portal_shape.hpp"

#include "falcon/world/collision_shapes.hpp"

#include <algorithm>

namespace falcon {
namespace {
constexpr int kMaxSide = 21;
constexpr int kSearchRadius = 16;
}  // namespace

PortalShapes::PortalShapes(const BlockRegistry& registry) : registry_(&registry) {
    portal_ = registry.findBlock("nether_portal").value_or(-1);
    obsidian_ = registry.findBlock("obsidian").value_or(-1);
    fire_ = registry.findBlock("fire").value_or(-1);
    soulFire_ = registry.findBlock("soul_fire").value_or(-1);
}

bool PortalShapes::isEmpty(Block b) const {
    if (b == Block::Air) return true;
    const StateInfo& s = registry_->state(b);
    return s.has(kStateAir) || s.block == portal_ || s.block == fire_ || s.block == soulFire_;
}

bool PortalShapes::replaceable(Block b) const {
    if (b == Block::Air) return true;
    const StateInfo& s = registry_->state(b);
    return (s.has(kStateAir) || s.has(kStateReplaceable)) && !s.has(kStateWater) && !s.has(kStateLava);
}

// A full block, or a shape that fills enough of its cell (soul sand, a slab, a path): BlockState.isSolid goes by the mean of its three sides.
bool PortalShapes::solid(Block b) const {
    if (b == Block::Air) return false;
    const StateInfo& s = registry_->state(b);
    if (s.has(kStateFullCollision) || s.has(kStateOpaqueCube)) return true;
    if (s.has(kStateAir) || s.has(kStateLiquid)) return false;
    const std::vector<Aabb> boxes = collisionShapes().boxes(b);
    if (boxes.empty()) return false;
    Aabb all = boxes.front();
    for (const Aabb& a : boxes) {
        all.minX = std::min(all.minX, a.minX), all.minY = std::min(all.minY, a.minY), all.minZ = std::min(all.minZ, a.minZ);
        all.maxX = std::max(all.maxX, a.maxX), all.maxY = std::max(all.maxY, a.maxY), all.maxZ = std::max(all.maxZ, a.maxZ);
    }
    const double up = all.maxY - all.minY;
    return up >= 1.0 || (all.maxX - all.minX + up + all.maxZ - all.minZ) / 3.0 >= 0.7291666666666666;
}

std::optional<PortalShapes::Frame> PortalShapes::frameAt(const BlockAt& at, int x, int y, int z, int axis) const {
    const int dx = axis == 0 ? 1 : 0, dz = 1 - dx;
    if (!isEmpty(at(x, y, z))) return std::nullopt;
    for (int i = 0; i < kMaxSide && isEmpty(at(x, y - 1, z)); ++i) --y;
    // The way from a cell on the floor to the frame's side: every cell of it empty with frame under it.
    const auto toSide = [&](int cx, int cz, int step) {
        for (int i = 0; i <= kMaxSide; ++i) {
            const int px = cx + i * step * dx, pz = cz + i * step * dz;
            const Block b = at(px, y, pz);
            if (!isEmpty(b)) return isFrame(b) ? i : 0;
            if (!isFrame(at(px, y - 1, pz))) return 0;
        }
        return 0;
    };
    const int before = toSide(x, z, -1) - 1;
    if (before < 0) return std::nullopt;
    Frame f{x - before * dx, y, z - before * dz, axis, 0, 0, 0};
    f.width = toSide(f.x, f.z, 1);
    if (f.width < 2 || f.width > kMaxSide) return std::nullopt;
    // Up while a row is empty between two frame blocks; the row it ends at has to be frame all across.
    for (; f.height < kMaxSide; ++f.height) {
        const int ry = y + f.height;
        if (!isFrame(at(f.x - dx, ry, f.z - dz)) || !isFrame(at(f.x + f.width * dx, ry, f.z + f.width * dz))) break;
        int empty = 0, lit = 0;
        for (; empty < f.width; ++empty) {
            const Block b = at(f.x + empty * dx, ry, f.z + empty * dz);
            if (!isEmpty(b)) break;
            if (isPortal(b)) ++lit;
        }
        if (empty < f.width) break;
        f.lit += lit;
    }
    if (f.height < 3) return std::nullopt;
    for (int i = 0; i < f.width; ++i) {
        if (!isFrame(at(f.x + i * dx, y + f.height, f.z + i * dz))) return std::nullopt;
    }
    return f;
}

std::optional<PortalShapes::Frame> PortalShapes::unlitFrameAt(const BlockAt& at, int x, int y, int z) const {
    for (int axis = 0; axis < 2; ++axis) {
        if (const auto f = frameAt(at, x, y, z, axis); f && f->lit == 0) return f;
    }
    return std::nullopt;
}

// ponytail: grown from the one block along its floor row, then up; the game looks for the largest rectangle, which only differs for a sheet with holes (made by commands).
PortalShapes::Frame PortalShapes::sheetAt(const BlockAt& at, int x, int y, int z) const {
    const Block here = at(x, y, z);
    Frame f{x, y, z, registry_->get(here, "axis") == "z" ? 1 : 0, 1, 1, 0};
    if (!isPortal(here)) return f;
    const int dx = f.axis == 0 ? 1 : 0, dz = 1 - dx;
    const auto same = [&](int px, int py, int pz) { return at(px, py, pz) == here; };
    for (int i = 0; i < kMaxSide && same(f.x, f.y - 1, f.z); ++i) --f.y;
    for (int i = 0; i < kMaxSide && same(f.x - dx, f.y, f.z - dz); ++i) f.x -= dx, f.z -= dz;
    while (f.width < kMaxSide && same(f.x + f.width * dx, f.y, f.z + f.width * dz)) ++f.width;
    for (; f.height < kMaxSide; ++f.height) {
        int i = 0;
        while (i < f.width && same(f.x + i * dx, f.y + f.height, f.z + i * dz)) ++i;
        if (i < f.width) break;
    }
    f.lit = f.width * f.height;
    return f;
}

// PortalForcer.canHostFrame: solid ground under four cells in a row and four of dry room over them, `side` steps to the side of the portal.
bool PortalShapes::canHost(const BlockAt& at, int x, int y, int z, int axis, int side) const {
    for (int along = -1; along < 3; ++along) {
        const int px = x + (axis == 0 ? along : -side), pz = z + (axis == 0 ? side : along);
        if (!solid(at(px, y - 1, pz))) return false;
        for (int up = 0; up < 4; ++up) {
            if (!replaceable(at(px, y + up, pz))) return false;
        }
    }
    return true;
}

// PortalForcer.createPortal's search: the nearest place with room in front and behind, else the nearest with room for the frame alone, else a
// place in the air (or in the rock) at the origin that gets a platform.
std::optional<PortalShapes::Site> PortalShapes::findSite(const BlockAt& at, const std::array<int, 3>& origin, int axis, const Room& room) const {
    double best = -1.0, tight = -1.0;
    std::array<int, 3> bestAt{}, tightAt{};
    const int dx = axis == 0 ? 1 : 0, dz = 1 - dx;
    const auto column = [&](int x, int z) {
        if (!room.allowed(x, z) || !room.allowed(x + dx, z + dz)) return;
        // From the first free place over the surface (nothing above that has ground) down to the bottom, one gap after another.
        int y = room.top;
        while (y > room.minY && replaceable(at(x, y - 1, z)) && !solid(at(x, y - 1, z))) --y;
        for (; y >= room.minY; --y) {
            if (!replaceable(at(x, y, z))) continue;
            const int gapTop = y;
            while (y > room.minY && replaceable(at(x, y - 1, z))) --y;
            if (y + 4 > room.top) continue;
            if (const int deep = gapTop - y; deep > 0 && deep < 3) continue;
            if (!canHost(at, x, y, z, axis, 0)) continue;
            const double ox = x - origin[0], oy = y - origin[1], oz = z - origin[2], d = ox * ox + oy * oy + oz * oz;
            if ((best < 0.0 || d < best) && canHost(at, x, y, z, axis, -1) && canHost(at, x, y, z, axis, 1)) best = d, bestAt = {x, y, z};
            if (best < 0.0 && (tight < 0.0 || d < tight)) tight = d, tightAt = {x, y, z};
        }
    };
    // Outward in a spiral (east, south, west, north): of two places as near, the first one met is taken.
    static constexpr int kStep[4][2] = {{1, 0}, {0, 1}, {-1, 0}, {0, -1}};
    int x = origin[0], z = origin[2];
    column(x, z);
    for (int leg = 0; leg <= 4 * kSearchRadius; ++leg) {
        for (int i = 0; i < std::min(leg / 2 + 1, 2 * kSearchRadius); ++i) {
            x += kStep[leg % 4][0], z += kStep[leg % 4][1];
            column(x, z);
        }
    }
    Site site;
    if (best < 0.0 && tight >= 0.0) best = tight, bestAt = tightAt;
    if (best < 0.0) {
        const int low = std::max(room.minY + 1, 70), high = room.top - 9;
        if (high < low) return std::nullopt;
        bestAt = {origin[0] - dx, std::clamp(origin[1], low, high), origin[2] - dz};
        site.platform = true;
    }
    site.frame = {bestAt[0], bestAt[1], bestAt[2], axis, 2, 3, 6};
    return site;
}

void PortalShapes::build(const Site& site, const std::function<void(int, int, int, Block)>& set) const {
    const Frame& f = site.frame;
    const int dx = f.axis == 0 ? 1 : 0, dz = 1 - dx;
    const Block obsidian = registry_->defaultState(obsidian_);
    if (site.platform) {
        for (int side = -1; side < 2; ++side) {
            for (int along = 0; along < 2; ++along) {
                for (int up = -1; up < 3; ++up) set(f.x + along * dx - side * dz, f.y + up, f.z + along * dz + side * dx, up < 0 ? obsidian : Block::Air);
            }
        }
    }
    for (int along = -1; along <= f.width; ++along) {
        for (int up = -1; up <= f.height; ++up) {
            if (along == -1 || along == f.width || up == -1 || up == f.height) set(f.x + along * dx, f.y + up, f.z + along * dz, obsidian);
        }
    }
    const Block lit = registry_->with(registry_->defaultState(portal_), "axis", f.axis == 0 ? "x" : "z");
    for (int along = 0; along < f.width; ++along) {
        for (int up = 0; up < f.height; ++up) set(f.x + along * dx, f.y + up, f.z + along * dz, lit);
    }
}

// PortalShape.getRelativePosition.
PortalShapes::Place PortalShapes::placeIn(const Frame& f, double x, double y, double z, double width, double height) {
    Place p;
    const double wide = f.width - width, high = f.height - height;
    if (wide > 0.0) p.along = std::clamp(((f.axis == 0 ? x - f.x : z - f.z) - width / 2.0) / wide, 0.0, 1.0);
    if (high > 0.0) p.up = std::clamp((y - f.y) / high, 0.0, 1.0);
    p.front = f.axis == 0 ? z - (f.z + 0.5) : x - (f.x + 0.5);
    return p;
}

std::array<double, 3> PortalShapes::positionOf(const Frame& f, const Place& p, double width, double height) {
    const double along = width / 2.0 + (f.width - width) * p.along, across = 0.5 + p.front;
    return {f.x + (f.axis == 0 ? along : across), f.y + (f.height - height) * p.up, f.z + (f.axis == 0 ? across : along)};
}

}  // namespace falcon
