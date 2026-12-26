// Falcon's own path finding for walking mobs: A* over the cells a mob can stand in. The game's PathNavigation looks at much more (node types, door and fence rules, penalties by
// biome); this keeps what makes a mob look sensible: it walks round walls and water, steps up one block, drops a few and never walks into lava or fire.
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>

namespace falcon {
namespace {

// Hazard flags by block, found once: 1 for lava, fire, magma, cactus, berry bushes, campfires, wither roses; 2 for powder snow (SnowWalk).
const std::vector<std::uint8_t>& hazardTable() {
    static const std::vector<std::uint8_t> table = [] {
        const BlockRegistry& registry = blockRegistry();
        std::vector<std::uint8_t> t(registry.stateCount(), 0);
        for (std::size_t i = 0; i < t.size(); ++i) {
            const StateInfo& info = registry.state(static_cast<Block>(i));
            const std::string& name = registry.blocks()[info.block].name;
            t[i] = name == "powder_snow" ? 2 : info.has(kStateLava) || name == "fire" || name == "soul_fire" || name == "magma_block" || name == "cactus" || name == "sweet_berry_bush" || name == "campfire" ||
                   name == "soul_campfire" || name == "wither_rose" || name == "cobweb";
        }
        return t;
    }();
    return table;
}

// WalkNodeEvaluator's fence and door rules, found once: 1 for what no walker goes through or stands on (fences, walls, closed fence gates, a
// closed iron door), 2 for a closed wooden door (only a mob that opens or breaks doors goes through).
const std::vector<std::uint8_t>& gateTable() {
    static const std::vector<std::uint8_t> table = [] {
        const BlockRegistry& registry = blockRegistry();
        std::vector<std::uint8_t> t(registry.stateCount(), 0);
        for (std::size_t i = 0; i < t.size(); ++i) {
            const Block b = static_cast<Block>(i);
            const std::string& name = registry.blocks()[registry.state(b).block].name;
            if (!name.ends_with("_fence") && !name.ends_with("_wall") && !name.ends_with("_fence_gate") && !name.ends_with("_door")) continue;  // (most: their properties are slow to read)
            const bool closed = registry.get(b, "open") != "true";
            if (name.ends_with("_fence") || name.ends_with("_wall") || (name.ends_with("_fence_gate") && closed) || (name == "iron_door" && closed)) t[i] = 1;
            else if (name.ends_with("_door") && closed) t[i] = 2;
        }
        return t;
    }();
    return table;
}
int gate(Block b) {
    const auto& table = gateTable();
    const std::size_t i = static_cast<std::size_t>(stateId(b));
    return i < table.size() ? table[i] : 0;
}

struct Key {
    int x, y, z;
    bool operator==(const Key& o) const { return x == o.x && y == o.y && z == o.z; }
};
struct KeyHash {
    std::size_t operator()(const Key& k) const {
        return static_cast<std::size_t>(k.x) * 73856093u ^ static_cast<std::size_t>(k.y) * 19349663u ^ static_cast<std::size_t>(k.z) * 83492791u;
    }
};
struct Node {
    Key key;
    float g = 0.0f, f = 0.0f;
    Key parent{0, 0, 0};
    bool hasParent = false;
};

}  // namespace

void indexMobBlocks() { (void)hazardTable(), (void)gateTable(); }

bool mobBlocks(Block b) {
    if (b == Block::Air) return false;
    const StateInfo& s = blockRegistry().state(b);
    return s.has(kStateFullCollision) || s.has(kStateOpaqueCube);
}

bool mobHazard(Block b) {
    if (b == Block::Air) return false;
    const auto& table = hazardTable();
    const std::size_t i = static_cast<std::size_t>(stateId(b));
    return i < table.size() && table[i] != 0;
}

namespace {

bool powderSnow(Block b) {
    const auto& table = hazardTable();
    const std::size_t i = static_cast<std::size_t>(stateId(b));
    return i < table.size() && table[i] == 2;
}

// Whether a mob of `rows` cells of height can have its feet in the cell (x, y, z): the cells it fills are open and none is dangerous.
bool roomFor(const Level& level, int x, int y, int z, int rows, bool canSwim, bool opensDoors, SnowWalk snow) {
    for (int i = 0; i < rows; ++i) {
        const Block b = level.block(x, y + i, z);
        if (mobBlocks(b) || (mobHazard(b) && !(snow == SnowWalk::Through && powderSnow(b)))) return false;
        if (const int g = gate(b); g == 1 || (g == 2 && !opensDoors)) return false;
        if (!canSwim && i == 0 && blockRegistry().state(b).has(kStateWater) && blockRegistry().state(level.block(x, y + 1, z)).has(kStateWater)) return false;  // deep water
    }
    return true;
}

// Ground under the feet: a block that holds a mob up (water does not, unless it can swim).
bool groundBelow(const Level& level, int x, int y, int z, bool canSwim, SnowWalk snow) {
    const Block below = level.block(x, y - 1, z);
    if (powderSnow(below)) return snow == SnowWalk::Over;
    if (gate(below) == 1) return false;  // (a fence or wall is 1.5 high: nothing stands on it)
    if (mobBlocks(below)) return true;
    const StateInfo& s = blockRegistry().state(below);
    if (s.has(kStateWater)) return canSwim;
    return !s.has(kStateAir) && !s.has(kStateReplaceable) && !s.has(kStateLiquid) && !mobHazard(below);  // slabs, stairs, fences and the like
}

}  // namespace

std::vector<std::array<int, 3>> findMobPath(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, float width, float height, int maxNodes, bool canSwim, bool opensDoors, SnowWalk snow) {
    const int rows = std::max(2, static_cast<int>(std::ceil(static_cast<double>(height) - 1.0e-6)));
    (void)width;  // (a mob wider than a block is treated as one block wide: it still has to get through a one-block gap here)
    const auto heuristic = [&](const Key& k) {
        const float dx = static_cast<float>(std::abs(k.x - goal[0])), dy = static_cast<float>(std::abs(k.y - goal[1])), dz = static_cast<float>(std::abs(k.z - goal[2]));
        return (dx + dz + dy) * 1.1f;
    };
    struct Cmp {
        bool operator()(const Node& a, const Node& b) const { return a.f > b.f; }
    };
    std::priority_queue<Node, std::vector<Node>, Cmp> open;
    std::unordered_map<Key, Node, KeyHash> closed;
    std::unordered_map<Key, float, KeyHash> best;
    const Key start{from[0], from[1], from[2]};
    Node first;
    first.key = start;
    first.f = heuristic(start);
    open.push(first);
    best[start] = 0.0f;
    Key nearest = start;
    float nearestH = heuristic(start);
    bool found = false;
    Key end = start;
    int expanded = 0;
    while (!open.empty() && expanded < maxNodes) {
        const Node n = open.top();
        open.pop();
        if (closed.count(n.key) != 0) continue;
        closed[n.key] = n;
        ++expanded;
        const float h = heuristic(n.key);
        if (h < nearestH) {
            nearestH = h;
            nearest = n.key;
        }
        if (std::abs(n.key.x - goal[0]) <= 1 && std::abs(n.key.z - goal[2]) <= 1 && std::abs(n.key.y - goal[1]) <= 1) {
            found = true;
            end = n.key;
            break;
        }
        static const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (const auto& d : dirs) {
            const int nx = n.key.x + d[0], nz = n.key.z + d[1];
            if (!level.isLoaded(nx, nz)) continue;
            const auto consider = [&](int ny, float cost) {
                const Key k{nx, ny, nz};
                if (closed.count(k) != 0) return;
                const float g = n.g + cost;
                const auto it = best.find(k);
                if (it != best.end() && it->second <= g) return;
                best[k] = g;
                Node next;
                next.key = k;
                next.g = g;
                next.f = g + heuristic(k);
                next.parent = n.key;
                next.hasParent = true;
                open.push(next);
            };
            // Level: the cell beside is open with ground under it.
            if (roomFor(level, nx, n.key.y, nz, rows, canSwim, opensDoors, snow)) {
                if (groundBelow(level, nx, n.key.y, nz, canSwim, snow)) {
                    const bool wet = blockRegistry().state(level.block(nx, n.key.y, nz)).has(kStateWater);
                    consider(n.key.y, wet ? 3.0f : 1.0f);
                } else {  // nothing to stand on: it would fall, up to three blocks
                    for (int drop = 1; drop <= 3; ++drop) {
                        const int ny = n.key.y - drop;
                        if (!roomFor(level, nx, ny, nz, rows, canSwim, opensDoors, snow)) break;
                        if (groundBelow(level, nx, ny, nz, canSwim, snow)) {
                            consider(ny, 1.0f + static_cast<float>(drop) * 0.6f);
                            break;
                        }
                    }
                }
            } else if (roomFor(level, n.key.x, n.key.y + rows, n.key.z, 1, canSwim, opensDoors, snow) && roomFor(level, nx, n.key.y + 1, nz, rows, canSwim, opensDoors, snow) && groundBelow(level, nx, n.key.y + 1, nz, canSwim, snow)) {
                consider(n.key.y + 1, 1.8f);  // a step up of one block (it jumps)
            }
        }
    }
    if (!found) end = nearest;
    std::vector<std::array<int, 3>> path;
    Key at = end;
    for (int guard = 0; guard < 4096; ++guard) {
        path.push_back({at.x, at.y, at.z});
        const auto it = closed.find(at);
        if (it == closed.end() || !it->second.hasParent) break;
        at = it->second.parent;
    }
    std::reverse(path.begin(), path.end());
    if (!path.empty()) path.erase(path.begin());  // (the cell it stands in)
    return path;
}

// A flyer's path (FlyNodeEvaluator, simply): A* through open, dry, safe cells in the six directions, to a cell next to `goal`, or the nearest it got.
std::vector<std::array<int, 3>> findFlyPath(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, int maxNodes) {
    const auto open = [&](int x, int y, int z) {
        const Block b = level.block(x, y, z);
        return level.isLoaded(x, z) && !mobBlocks(b) && !mobHazard(b) && gate(b) == 0 && !blockRegistry().state(b).has(kStateWater);
    };
    const auto heuristic = [&](const Key& k) { return static_cast<float>(std::abs(k.x - goal[0]) + std::abs(k.y - goal[1]) + std::abs(k.z - goal[2])); };
    struct Cmp {
        bool operator()(const Node& a, const Node& b) const { return a.f > b.f; }
    };
    std::priority_queue<Node, std::vector<Node>, Cmp> frontier;
    std::unordered_map<Key, Node, KeyHash> closed;
    std::unordered_map<Key, float, KeyHash> best;
    Node first;
    first.key = Key{from[0], from[1], from[2]};
    first.f = heuristic(first.key);
    frontier.push(first);
    Key end = first.key;
    float endH = first.f;
    for (int expanded = 0; !frontier.empty() && expanded < maxNodes;) {
        const Node n = frontier.top();
        frontier.pop();
        if (closed.count(n.key) != 0) continue;
        closed[n.key] = n;
        ++expanded;
        if (const float h = heuristic(n.key); h < endH) endH = h, end = n.key;
        if (std::abs(n.key.x - goal[0]) <= 1 && std::abs(n.key.y - goal[1]) <= 1 && std::abs(n.key.z - goal[2]) <= 1) {
            end = n.key;
            break;
        }
        static const int dirs[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto& d : dirs) {
            const Key k{n.key.x + d[0], n.key.y + d[1], n.key.z + d[2]};
            if (closed.count(k) != 0 || !open(k.x, k.y, k.z)) continue;
            const float g = n.g + 1.0f;
            if (const auto it = best.find(k); it != best.end() && it->second <= g) continue;
            best[k] = g;
            Node next;
            next.key = k;
            next.g = g;
            next.f = g + heuristic(k) * 1.1f;
            next.parent = n.key;
            next.hasParent = true;
            frontier.push(next);
        }
    }
    std::vector<std::array<int, 3>> path;
    for (Key at = end;;) {
        path.push_back({at.x, at.y, at.z});
        const auto it = closed.find(at);
        if (it == closed.end() || !it->second.hasParent || path.size() > 4096) break;
        at = it->second.parent;
    }
    std::reverse(path.begin(), path.end());
    if (!path.empty()) path.erase(path.begin());
    return path;
}

}  // namespace falcon
