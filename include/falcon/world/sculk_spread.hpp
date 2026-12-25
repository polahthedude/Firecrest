#pragma once
// SculkSpreader: the charges that turn stone into sculk, for the deep dark's patches (features.cpp) and a catalyst's bloom in play
// (game_session_sculk.cpp). `World` has get, set, fullFace(b, dir), replaceable (#sculk_replaceable), spreadsInto (what this spreader turns to
// sculk), inhibits (#sculk_growth_inhibitors), fire and spread(pos) (it spread there: a sound). Directions: down, up, north, south, west, east.
#include "falcon/world/block_registry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace falcon {

// Which faces each state of the sculk vein has (bit d: kSculkDirs), so a run of charges need not look the properties up by name.
struct SculkVeins {
    SculkVeins() = default;
    SculkVeins(const BlockRegistry& registry, int veinBlock) {
        first = 0;
        const int states = static_cast<int>(registry.stateCount());
        while (first < states && static_cast<int>(registry.state(static_cast<Block>(first)).block) != veinBlock) ++first;
        for (int s = first; s < states && static_cast<int>(registry.state(static_cast<Block>(s)).block) == veinBlock; ++s) {
            unsigned mask = 0;
            for (unsigned d = 0; d < 6; ++d) mask |= registry.get(static_cast<Block>(s), kFaceNames[d]) == "true" ? 1u << d : 0u;
            faces.push_back(static_cast<std::uint8_t>(mask));
        }
    }
    static constexpr const char* kFaceNames[6] = {"down", "up", "north", "south", "west", "east"};
    int first = 0;
    std::vector<std::uint8_t> faces;
};

struct SculkRules {
    int growthCost = 10, noGrowthRadius = 4, decayRate = 10, additionalDecayRate = 5;  // (SculkSpreader.createLevelSpreader)
    bool worldGen = false;
    int sculkBlock = -1, veinBlock = -1, catalystBlock = -1, movingPistonBlock = -1, waterBlock = -1;
    Block sculk = Block::Air, vein = Block::Air, sensor = Block::Air, shrieker = Block::Air, waterSource = Block::Air;
    const SculkVeins* veins = nullptr;  // (null: looked up by name)
};

struct SculkCursor {
    std::array<int, 3> pos{};
    int charge = 0, updateDelay = 0, decayDelay = 1;
    bool hasFacings = false;
    std::vector<int> facings;
};

inline constexpr int kSculkDirs[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

// ChargeCursor.update for one charge; `origin`: the catalyst (or where the patch began).
template <class World, class Random>
void updateSculkCursor(SculkCursor& c, World& world, Random& r, const BlockRegistry& registry, const SculkRules& rules, const std::array<int, 3>& origin, bool spreadVeins) {
    if (c.charge <= 0) return;
    if (c.updateDelay > 0) {
        --c.updateDelay;
        return;
    }
    constexpr Block kNone = static_cast<Block>(0xFFFF);
    const auto indexOf = [&](Block b) { return static_cast<int>(registry.state(b).block); };
    constexpr auto& kFaceNames = SculkVeins::kFaceNames;
    using Pos = std::array<int, 3>;
    using Cursor = SculkCursor;
    enum class Kind { Default, Sculk, Vein };
    const auto at = [&](const Pos& p) { return world.get(p[0], p[1], p[2]); };
    const auto put = [&](const Pos& p, Block b) { world.set(p[0], p[1], p[2], b); };
    const auto step = [](Pos p, int d) { return Pos{p[0] + kSculkDirs[d][0], p[1] + kSculkDirs[d][1], p[2] + kSculkDirs[d][2]}; };
    const auto kindOf = [&](Block b) {
        const int block = indexOf(b);
        return block == rules.sculkBlock ? Kind::Sculk : block == rules.veinBlock ? Kind::Vein : Kind::Default;
    };
    const auto isVein = [&](Block b) { return indexOf(b) == rules.veinBlock; };
    const auto hasFace = [&](Block b, int d) {
        if (rules.veins != nullptr && isVein(b)) return (rules.veins->faces[static_cast<std::size_t>(static_cast<int>(b) - rules.veins->first)] >> d & 1) != 0;
        return registry.get(b, kFaceNames[d]) == "true";
    };
    const auto water = [&](Block b) { return registry.state(b).has(kStateWater); };
    const auto isWaterSource = [&](Block b) { return water(b) && (indexOf(b) != rules.waterBlock || registry.state(b).fluidLevel == 0); };
    const auto anyFluid = [&](Block b) { return water(b) || registry.state(b).has(kStateLava); };
    const auto waterBlockSource = [&](Block b) { return indexOf(b) == rules.waterBlock && registry.state(b).fluidLevel == 0; };
    const auto shuffle = [&r](auto& v) {
        for (int i = static_cast<int>(v.size()); i > 1; --i) std::swap(v[static_cast<std::size_t>(i - 1)], v[static_cast<std::size_t>(r.nextInt(i))]);
    };
    const auto validForPlacement = [&](Block old, const Pos& p, int face) {
        if (isVein(old) && hasFace(old, face)) return false;
        return world.fullFace(at(step(p, face)), face ^ 1);
    };
    const auto stateForPlacement = [&](Block old, const Pos& p, int face) {
        if (!validForPlacement(old, p, face)) return kNone;
        Block base = rules.vein;
        if (isVein(old)) base = old;
        else if (isWaterSource(old)) base = registry.with(rules.vein, "waterlogged", "true");
        return registry.with(base, kFaceNames[face], "true");
    };
    const auto canSpreadInto = [&](const Pos& source, const Pos& target, int face) {
        const Block existing = at(target);
        const int against = static_cast<int>(indexOf(at(step(target, face))));
        if (against == rules.sculkBlock || against == rules.catalystBlock || against == rules.movingPistonBlock) return false;
        if (std::abs(source[0] - target[0]) + std::abs(source[1] - target[1]) + std::abs(source[2] - target[2]) == 2 && world.fullFace(at(step(source, face ^ 1)), face)) {
            return false;
        }
        if (anyFluid(existing) && !isWaterSource(existing)) return false;
        if (world.fire(existing)) return false;
        const bool replaceable = registry.state(existing).has(kStateReplaceable) || registry.isAir(existing) || isVein(existing) || waterBlockSource(existing);
        return replaceable && validForPlacement(existing, target, face);
    };
    // MultifaceSpreader.spreadAll: `kinds` 1 = the same position only, 3 = also the same plane and round the corner.
    const auto spreadAll = [&](Block s, const Pos& p, int kinds) {
        const bool otherSource = !isVein(s);
        int count = 0;
        for (int face = 0; face < 6; ++face) {
            if (!(otherSource || hasFace(s, face))) continue;
            for (int d = 0; d < 6; ++d) {
                if (d / 2 == face / 2) continue;
                if (!(otherSource || (hasFace(s, face) && !hasFace(s, d)))) continue;
                const std::array<std::pair<Pos, int>, 3> candidates = {std::pair{p, d}, std::pair{step(p, d), face}, std::pair{step(step(p, d), face), d ^ 1}};
                for (int k = 0; k < kinds; ++k) {
                    const auto& [target, faceTo] = candidates[static_cast<std::size_t>(k)];
                    if (!canSpreadInto(p, target, faceTo)) continue;
                    const Block next = stateForPlacement(at(target), target, faceTo);
                    if (next != kNone) {
                        put(target, next);
                        ++count;
                    }
                    break;
                }
            }
        }
        return count;
    };
    const auto onDischarged = [&](Kind kind, Block s, const Pos& p) {
        if (kind != Kind::Vein || !isVein(s)) return;
        for (int d = 0; d < 6; ++d) {
            if (hasFace(s, d) && static_cast<int>(indexOf(at(step(p, d)))) == rules.sculkBlock) s = registry.with(s, kFaceNames[d], "false");
        }
        bool any = false;
        for (int d = 0; d < 6; ++d) any = any || hasFace(s, d);
        if (!any) s = anyFluid(at(p)) ? rules.waterSource : Block::Air;
        put(p, s);
    };
    const auto placeSculk = [&](const Pos& p) {
        const Block s = at(p);
        std::array<int, 6> dirs = {0, 1, 2, 3, 4, 5};
        shuffle(dirs);
        for (const int support : dirs) {
            if (!hasFace(s, support)) continue;
            const Pos supportPos = step(p, support);
            if (!world.spreadsInto(at(supportPos))) continue;
            put(supportPos, rules.sculk);
            world.spread(supportPos);
            spreadAll(rules.sculk, supportPos, 3);
            for (int d = 0; d < 6; ++d) {
                if (d == (support ^ 1)) continue;
                const Pos veinPos = step(supportPos, d);
                const Block possible = at(veinPos);
                if (isVein(possible)) onDischarged(Kind::Vein, possible, veinPos);
            }
            return true;
        }
        return false;
    };
    const auto canPlaceGrowth = [&](const Pos& p) {
        const Block above = at(step(p, 1));
        if (!registry.isAir(above) && !waterBlockSource(above)) return false;
        int matched = 0;
        for (int dz = -4; dz <= 4; ++dz) {
            for (int dy = 0; dy <= 2; ++dy) {
                for (int dx = -4; dx <= 4; ++dx) {
                    if (world.inhibits(world.get(p[0] + dx, p[1] + dy, p[2] + dz)) && ++matched >= 3) return false;
                }
            }
        }
        return true;
    };
    const auto unobstructed = [&](const Pos& from, int d) { const Pos t = step(from, d); return !world.fullFace(at(t), d ^ 1); };
    const auto unobstructedMove = [&](const Pos& from, const Pos& to) {
        const int dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
        if (std::abs(dx) + std::abs(dy) + std::abs(dz) == 1) return true;
        const int dirX = dx < 0 ? 4 : 5, dirY = dy < 0 ? 0 : 1, dirZ = dz < 0 ? 2 : 3;
        const int a = dx == 0 ? dirY : dirX, b = dx == 0 ? dirZ : dy == 0 ? dirZ : dirY;
        return unobstructed(from, a) || unobstructed(from, b);
    };
    const auto validMovement = [&](const Pos& p) -> std::optional<Pos> {
        std::array<Pos, 18> offsets;  // (NON_CORNER_NEIGHBOURS in BlockPos.betweenClosed order)
        std::size_t count = 0;
        for (int z = -1; z <= 1; ++z) {
            for (int y = -1; y <= 1; ++y) {
                for (int x = -1; x <= 1; ++x) {
                    if ((x == 0 || y == 0 || z == 0) && !(x == 0 && y == 0 && z == 0)) offsets[count++] = {x, y, z};
                }
            }
        }
        shuffle(offsets);
        Pos best = p;
        for (const Pos& o : offsets) {
            const Pos n{p[0] + o[0], p[1] + o[1], p[2] + o[2]};
            const int ddx = origin[0] - n[0], ddz = origin[2] - n[2];
            if (rules.worldGen && ddx * ddx + ddz * ddz > 144) continue;
            const Block transferee = at(n);
            if (kindOf(transferee) == Kind::Default || !unobstructedMove(p, n)) continue;
            best = n;
            if (isVein(transferee)) {
                bool substrate = false;
                for (int d = 0; d < 6 && !substrate; ++d) substrate = hasFace(transferee, d) && world.replaceable(at(step(n, d)));
                if (substrate) break;
            }
        }
        return best != p ? std::optional<Pos>(best) : std::nullopt;
    };
    const auto useCharge = [&](Kind kind, const Cursor& c, bool spreadVeins) {
        const int charge = c.charge;
        if (kind == Kind::Default) return c.decayDelay > 0 ? charge : 0;
        if (kind == Kind::Vein) {
            if (spreadVeins && placeSculk(c.pos)) return charge - 1;
            return r.nextInt(rules.decayRate) == 0 ? static_cast<int>(std::floor(static_cast<float>(charge) * 0.5f)) : charge;
        }
        if (charge == 0 || r.nextInt(rules.decayRate) != 0) return charge;
        double distSqr = 0;
        for (int i = 0; i < 3; ++i) distSqr += static_cast<double>(c.pos[i] - origin[i]) * static_cast<double>(c.pos[i] - origin[i]);
        const bool close = distSqr < static_cast<double>(rules.noGrowthRadius * rules.noGrowthRadius);
        if (!close && canPlaceGrowth(c.pos)) {
            if (r.nextInt(rules.growthCost) < charge) {
                const Pos above = step(c.pos, 1);
                Block growth = r.nextInt(11) == 0 ? rules.shrieker : rules.sensor;
                if (!registry.get(growth, "waterlogged").empty() && anyFluid(at(above))) growth = registry.with(growth, "waterlogged", "true");
                put(above, growth);
            }
            return std::max(0, charge - rules.growthCost);
        }
        if (r.nextInt(rules.additionalDecayRate) != 0) return charge;
        int penalty = 1;
        if (!close) {
            const float outer = static_cast<float>(std::sqrt(distSqr)) - static_cast<float>(rules.noGrowthRadius);
            const float factor = std::min(1.0f, outer * outer / static_cast<float>((24 - rules.noGrowthRadius) * (24 - rules.noGrowthRadius)));
            penalty = std::max(1, static_cast<int>(static_cast<float>(charge) * factor * 0.5f));
        }
        return charge - penalty;
    };
    const auto spreadVein = [&](Kind kind, const Pos& p, Block s, const Cursor& c) {
        if (kind == Kind::Default) {
            if (!c.hasFacings) return spreadAll(at(p), p, 1) > 0;
            if (!c.facings.empty()) {
                if (!registry.isAir(s) && !isWaterSource(s)) return false;
                Block v = rules.vein;
                bool any = false;
                for (const int face : c.facings) {
                    if (world.fullFace(at(step(p, face)), face ^ 1)) {
                        v = registry.with(v, kFaceNames[face], "true");
                        any = true;
                    }
                }
                if (!any) return false;
                if (anyFluid(s)) v = registry.with(v, "waterlogged", "true");
                put(p, v);
                return true;
            }
        }
        return spreadAll(s, p, 3) > 0;
    };
    Block s = at(c.pos);
    Kind kind = kindOf(s);
    if (spreadVeins && spreadVein(kind, c.pos, s, c)) {
        world.spread(c.pos);
        if (kind != Kind::Sculk) {
            s = at(c.pos);
            kind = kindOf(s);
        }
    }
    c.charge = useCharge(kind, c, spreadVeins);
    if (c.charge <= 0) {
        onDischarged(kind, s, c.pos);
        return;
    }
    const std::optional<Pos> target = validMovement(c.pos);
    if (target || rules.worldGen) onDischarged(kind, s, c.pos);
    if (!target && rules.worldGen) {
        c.charge = 0;
        return;
    }
    if (target) {
        c.pos = *target;
        s = at(c.pos);
    }
    if (kindOf(s) != Kind::Default) {
        c.hasFacings = true;
        c.facings.clear();
        for (int d = 0; d < 6; ++d) {
            if (hasFace(s, d)) c.facings.push_back(d);
        }
    }
    c.decayDelay = kind == Kind::Default ? std::max(c.decayDelay - 1, 0) : 1;
    c.updateDelay = 1;
}

}  // namespace falcon
