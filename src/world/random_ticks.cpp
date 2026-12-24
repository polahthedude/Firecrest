// What the random ticks do to the blocks that grow, spread and rot: grass spreading and dying, leaves that decay once their tree is gone, crops that ripen, sugar cane and cactus that
// grow, farmland that dries, saplings that become trees (the rules of the game's randomTick methods, with the numbers they use).
#include "falcon/world/block_physics.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

}  // namespace

// The largest value of a block's integer property (age 0..7 is 7); 0 when it has none.
static int maxOfProperty(const BlockType& type, const char* property) {
    for (const BlockProperty& p : type.properties) {
        if (p.name == property) return static_cast<int>(p.values.size()) - 1;
    }
    return 0;
}

void BlockPhysics::growthRandomTick(int x, int y, int z, Block b) {
    const StateInfo& st = registry_.state(b);
    const BlockType& type = registry_.type(static_cast<int>(st.block));
    const std::string& name = type.name;
    const auto sky = [&](int px, int py, int pz) {
        int s = 0, bl = 0;
        if (host_.light) host_.light(px, py, pz, s, bl);
        else s = 15;
        return std::max(s, bl);
    };
    const auto opaque = [&](Block at) {
        const StateInfo& info = registry_.state(at);
        return info.dampening >= 15 || info.has(kStateOpaqueCube);
    };
    const auto put = [&](int px, int py, int pz, Block block) {
        if (host_.setBlock) host_.setBlock(px, py, pz, block);
    };
    const auto number = [&](Block at, const char* property) {
        const std::string_view v = registry_.get(at, property);
        return v.empty() ? 0 : std::atoi(std::string(v).c_str());
    };

    // FrogspawnBlock: it hatches 3600 to 11999 ticks after it was laid into two to five tadpoles. ponytail: on a random tick, one in six (about
    // 8200 ticks on average), not a scheduled tick: nothing to keep in the save.
    if (name == "frogspawn") {
        if (nextInt(6) != 0) return;
        put(x, y, z, registry_.find("air").value_or(Block::Air));
        if (host_.sound) host_.sound("block.frogspawn.hatch", 1.0f, 1.0f, x + 0.5, y + 0.5, z + 0.5);
        for (int i = 2 + nextInt(4); i > 0; --i) {
            if (host_.spawnMob) host_.spawnMob("tadpole", x + 0.2 + nextInt(6) * 0.1, y, z + 0.2 + nextInt(6) * 0.1, false);
        }
        return;
    }
    // DriedGhastBlock.randomTick: in water (or still damp) it is looked at again 5000 ticks on (runScheduled: a stage wetter, or drier)
    if (name == "dried_ghast") {
        if (registry_.get(b, "waterlogged") == "true" || number(b, "hydration") > 0) schedule(x, y, z, 5000);
        return;
    }
    // TurtleEggBlock.randomTick: on sand, near dawn (Level.getTimeOfDay between 0.65 and 0.69) or one time in 500, it cracks (hatch 0 to 2);
    // cracked through, each egg is a baby turtle.
    if (name == "turtle_egg") {
        const std::string& under = registry_.type(static_cast<int>(registry_.state(block(x, y - 1, z)).block)).name;
        if (under != "sand" && under != "red_sand" && under != "suspicious_sand") return;
        bool dawn = false;
        if (host_.dayTime) {
            double f = static_cast<double>(((host_.dayTime() % 24000) + 24000) % 24000) / 24000.0 - 0.25;
            if (f < 0.0) f += 1.0;
            const double t = (f * 2.0 + (0.5 - std::cos(f * 3.141592653589793) / 2.0)) / 3.0;
            dawn = t > 0.65 && t < 0.69;
        }
        if (!dawn && nextInt(500) != 0) return;
        const int hatch = number(b, "hatch");
        if (hatch < 2) {
            if (host_.sound) host_.sound("entity.turtle.egg_crack", 0.7f, 0.9f + static_cast<float>(nextInt(20)) * 0.01f, x + 0.5, y, z + 0.5);
            put(x, y, z, registry_.with(b, "hatch", std::to_string(hatch + 1)));
            return;
        }
        if (host_.sound) host_.sound("entity.turtle.egg_hatch", 0.7f, 0.9f + static_cast<float>(nextInt(20)) * 0.01f, x + 0.5, y, z + 0.5);
        put(x, y, z, registry_.find("air").value_or(Block::Air));
        for (int i = number(b, "eggs"); i > 0; --i) {
            if (host_.spawnMob) host_.spawnMob("turtle", x + 0.3 + i * 0.2, y, z + 0.3, true);
        }
        return;
    }
    // SnifferEggBlock.tick: it cracks (hatch 0 to 2); cracked through, a baby sniffer comes out where it was. The game ticks it on a schedule;
    // ponytail: here a 1 in 6 chance on each random tick (it is picked by its block index in BlockPhysics::randomTicks), not the game's timing or moss check.
    if (name == "sniffer_egg") {
        if (nextInt(6) != 0) return;
        const int hatch = number(b, "hatch");
        if (hatch < 2) {
            if (host_.sound) host_.sound("block.sniffer_egg.crack", 0.7f, 0.9f + static_cast<float>(nextInt(20)) * 0.01f, x + 0.5, y, z + 0.5);
            put(x, y, z, registry_.with(b, "hatch", std::to_string(hatch + 1)));
            return;
        }
        if (host_.sound) host_.sound("block.sniffer_egg.hatch", 0.7f, 0.9f + static_cast<float>(nextInt(20)) * 0.01f, x + 0.5, y, z + 0.5);
        put(x, y, z, registry_.find("air").value_or(Block::Air));
        if (host_.spawnMob) host_.spawnMob("sniffer", x + 0.5, y, z + 0.5, true);
        return;
    }
    if (name == "crimson_nylium" || name == "warped_nylium") {  // NyliumBlock.randomTick: covered, it is netherrack again
        if (const auto rack = registry_.find("netherrack"); rack && opaque(block(x, y + 1, z))) put(x, y, z, *rack);
        return;
    }
    if (name == "grass_block" || name == "mycelium") {  // SpreadingSnowyDirtBlock: under a roof it turns to dirt; in the light it spreads to the dirt round it
        const Block above = block(x, y + 1, z);
        if (opaque(above) || (registry_.state(above).has(kStateWater) && registry_.state(above).fluidLevel == 0)) {
            if (const auto dirt = registry_.find("dirt")) put(x, y, z, *dirt);
            return;
        }
        if (sky(x, y + 1, z) < 9) return;
        for (int i = 0; i < 4; ++i) {
            const int bx = x + nextInt(3) - 1, by = y + nextInt(5) - 3, bz = z + nextInt(3) - 1;
            const Block target = block(bx, by, bz);
            if (registry_.type(static_cast<int>(registry_.state(target).block)).name != "dirt") continue;
            const Block over = block(bx, by + 1, bz);
            if (opaque(over) || registry_.state(over).has(kStateWater) || sky(bx, by + 1, bz) < 4) continue;
            if (const auto grass = registry_.find(name)) put(bx, by, bz, *grass);
        }
        return;
    }
    if (endsWith(name, "_leaves")) {  // LeavesBlock.randomTick: no log within six blocks (through the leaves) and it rots away
        if (registry_.get(b, "persistent") == "true") return;
        std::vector<std::array<int, 4>> open{{x, y, z, 0}};
        std::set<std::array<int, 3>> seen{{x, y, z}};
        for (std::size_t i = 0; i < open.size() && i < 2400; ++i) {
            const auto [cx, cy, cz, d] = std::array<int, 4>(open[i]);
            static constexpr int kDir[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            for (const auto& dir : kDir) {
                const int nx = cx + dir[0], ny = cy + dir[1], nz = cz + dir[2];
                if (!seen.insert({nx, ny, nz}).second) continue;
                const Block n = block(nx, ny, nz);
                const std::string& nn = registry_.type(static_cast<int>(registry_.state(n).block)).name;
                if (endsWith(nn, "_log") || endsWith(nn, "_wood") || endsWith(nn, "_stem") || endsWith(nn, "_hyphae")) return;  // (a trunk is near: it stays)
                if (endsWith(nn, "_leaves") && d + 1 < 6) open.push_back({nx, ny, nz, d + 1});
            }
        }
        if (host_.drops) {
            for (const ItemStack& stack : host_.drops(b, x, y, z, 0.0f)) items_.spawn(stack, x + 0.5, y + 0.5, z + 0.5, 0.0, 0.1, 0.0, 10, nextFloat() * 6.2831855f);
        }
        put(x, y, z, Block::Air);
        return;
    }
    const bool torchflower = name == "torchflower_crop", pitcher = name == "pitcher_crop";
    if (name == "wheat" || name == "carrots" || name == "potatoes" || name == "beetroots" || name == "nether_wart" || torchflower || pitcher) {  // CropBlock.randomTick
        const int maxAge = torchflower ? 2 : maxOfProperty(type, "age");  // (its last stage is the flower itself)
        const int age = number(b, "age");
        if (age >= maxAge || (pitcher && registry_.get(b, "half") != "lower") || (torchflower && nextInt(3) == 0)) return;
        const bool wart = name == "nether_wart";
        if (!wart && !pitcher && sky(x, y + 1, z) < 9) return;  // (growPitcher asks for its own light)
        float speed = 1.0f;
        if (!wart) {
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dz = -1; dz <= 1; ++dz) {
                    const Block soil = block(x + dx, y - 1, z + dz);
                    float g = 0.0f;
                    if (registry_.type(static_cast<int>(registry_.state(soil).block)).name == "farmland") g = number(soil, "moisture") > 0 ? 3.0f : 1.0f;
                    if (dx != 0 || dz != 0) g /= 4.0f;
                    speed += g;
                }
            }
            const auto same = [&](int dx, int dz) { return registry_.state(block(x + dx, y, z + dz)).block == st.block; };
            const bool rows = same(-1, 0) || same(1, 0), columns = same(0, -1) || same(0, 1), diagonals = same(-1, -1) || same(1, -1) || same(-1, 1) || same(1, 1);
            if ((rows && columns) || diagonals) speed /= 2.0f;
        }
        if (nextInt(wart ? 10 : static_cast<int>(25.0f / speed) + 1) != 0) return;
        if (pitcher) (void)growPitcher(x, y, z);
        else if (torchflower && age == 1) put(x, y, z, registry_.find("torchflower").value_or(b));
        else put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
        return;
    }
    if (name == "sugar_cane" || name == "cactus") {  // grows a block at the top, up to three high, when it has ripened
        if (!registry_.isAir(block(x, y + 1, z))) return;
        int height = 1;
        while (height < 3 && registry_.type(static_cast<int>(registry_.state(block(x, y - height, z)).block)).name == name) ++height;
        if (height >= 3) return;
        const int age = number(b, "age");
        if (age >= 15) {
            put(x, y + 1, z, registry_.defaultState(static_cast<int>(st.block)));
            put(x, y, z, registry_.with(b, "age", "0"));
        } else {
            put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
        }
        return;
    }
    if (name == "farmland") {  // FarmBlock.randomTick: it drinks from water within four blocks, and dries out into dirt without
        bool water = false;
        for (int dx = -4; dx <= 4 && !water; ++dx) {
            for (int dz = -4; dz <= 4 && !water; ++dz) {
                for (int dy = 0; dy <= 1 && !water; ++dy) water = registry_.state(block(x + dx, y + dy, z + dz)).has(kStateWater);
            }
        }
        if (!water && host_.rainingAt) water = host_.rainingAt(x, y + 1, z);  // (rain on it wets it too)
        const int moisture = number(b, "moisture");
        if (water) {
            if (moisture < 7) put(x, y, z, registry_.with(b, "moisture", "7"));
        } else if (moisture > 0) {
            put(x, y, z, registry_.with(b, "moisture", std::to_string(moisture - 1)));
        } else {
            const std::string& above = registry_.type(static_cast<int>(registry_.state(block(x, y + 1, z)).block)).name;
            // (#maintains_farmland)
            if (above != "wheat" && above != "carrots" && above != "potatoes" && above != "beetroots" && !endsWith(above, "pumpkin_stem") && !endsWith(above, "melon_stem") && above != "torchflower_crop" &&
                above != "torchflower" && above != "pitcher_crop" && above != "moving_piston" && !endsWith(above, "_fence_gate"))
                if (const auto dirt = registry_.find("dirt")) put(x, y, z, *dirt);
        }
        return;
    }
    if ((endsWith(name, "_sapling") && name != "bamboo_sapling") || (name == "mangrove_propagule" && registry_.get(b, "hanging") == "false")) {  // SaplingBlock.randomTick: in the light, one tick in seven moves the stage on, and the second stage is a tree
        if (sky(x, y + 1, z) < 9 || nextInt(7) != 0) return;
        if (number(b, "stage") == 0) {
            put(x, y, z, registry_.with(b, "stage", "1"));
            return;
        }
        if (host_.growTree) {  // the game's own trees (GameSession::growTree)
            (void)host_.growTree(x, y, z);
            return;
        }
        // Without the game's features (the old decoration): a plain tree of the sapling's wood.
        const std::string species = name.substr(0, name.size() - 8);
        const auto log = registry_.find(species + "_log"), leaves = registry_.find(species + "_leaves");
        if (!log || !leaves) return;
        const int height = 4 + nextInt(3);
        for (int k = 1; k <= height + 1; ++k) {
            if (!registry_.isAir(block(x, y + k, z)) && !endsWith(registry_.type(static_cast<int>(registry_.state(block(x, y + k, z)).block)).name, "_leaves")) return;
        }
        const Block leafBlock = registry_.with(*leaves, "persistent", "false");
        for (int dy = height - 2; dy <= height + 1; ++dy) {
            const int r = dy > height - 1 ? 1 : 2;
            for (int dx = -r; dx <= r; ++dx) {
                for (int dz = -r; dz <= r; ++dz) {
                    if (std::abs(dx) == r && std::abs(dz) == r && (dy > height - 1 || nextInt(2) == 0)) continue;
                    if (registry_.isAir(block(x + dx, y + dy, z + dz))) put(x + dx, y + dy, z + dz, leafBlock);
                }
            }
        }
        for (int k = 0; k < height; ++k) put(x, y + k, z, *log);
        return;
    }
    moreRandomTicks(x, y, z, b, name);
}

// PitcherCropBlock.grow, a random tick's or bone meal's: a stage on, from the third two blocks high (then the block above must be free).
bool BlockPhysics::growPitcher(int x, int y, int z) {
    const Block b = block(x, y, z), above = block(x, y + 1, z);
    const int age = std::atoi(std::string(registry_.get(b, "age")).c_str()) + 1;
    int s = 15, bl = 0;
    if (host_.light) host_.light(x, y, z, s, bl);
    if (age > 4 || std::max(s, bl) < 8 || (age >= 3 && !registry_.isAir(above) && registry_.state(above).block != registry_.state(b).block) || !host_.setBlock) return false;
    const Block grown = registry_.with(b, "age", std::to_string(age));
    host_.setBlock(x, y, z, grown);
    if (age >= 3) host_.setBlock(x, y + 1, z, registry_.with(grown, "half", "upper"));
    return true;
}

// ChorusFlowerBlock.randomTick: up while the stem is short enough, else out to the sides a stage older each time, else it is done (age 5).
void BlockPhysics::chorusFlowerTick(int x, int y, int z, Block b) {
    static constexpr int kSides[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
    const auto air = [&](int px, int py, int pz) { return registry_.isAir(block(px, py, pz)); };
    const auto nameAt = [&](int px, int py, int pz) -> const std::string& { return registry_.type(static_cast<int>(registry_.state(block(px, py, pz)).block)).name; };
    const auto free = [&](int px, int py, int pz, int fromX, int fromZ) {  // (allNeighborsEmpty, all but the one it comes from)
        for (const auto& d : kSides) {
            if ((px + d[0] != fromX || pz + d[1] != fromZ) && !air(px + d[0], py, pz + d[1])) return false;
        }
        return true;
    };
    const int age = std::atoi(std::string(registry_.get(b, "age")).c_str());
    if (age >= 5 || !air(x, y + 1, z) || y + 1 >= kMaxY || !host_.setBlock) return;
    const auto flower = [&](int px, int py, int pz, int stage) {
        host_.setBlock(px, py, pz, registry_.with(b, "age", std::to_string(stage)));
        if (host_.sound) host_.sound(stage == 5 ? "block.chorus_flower.death" : "block.chorus_flower.grow", 1.0f, 1.0f, px + 0.5, py + 0.5, pz + 0.5);
    };
    const auto stem = [&] {  // (ChorusPlantBlock.getStateWithConnections)
        const auto plant = registry_.find("chorus_plant");
        if (!plant) return;
        static constexpr std::pair<const char*, std::array<int, 3>> kFaces[6] = {{"down", {0, -1, 0}}, {"up", {0, 1, 0}}, {"north", {0, 0, -1}}, {"south", {0, 0, 1}}, {"west", {-1, 0, 0}}, {"east", {1, 0, 0}}};
        Block joined = *plant;
        for (const auto& [face, d] : kFaces) {
            const std::string& n = nameAt(x + d[0], y + d[1], z + d[2]);
            joined = registry_.with(joined, face, n == "chorus_plant" || n == "chorus_flower" || (d[1] < 0 && n == "end_stone") ? "true" : "false");
        }
        host_.setBlock(x, y, z, joined);
    };
    bool up = false, onStone = false;
    if (const std::string& below = nameAt(x, y - 1, z); below == "end_stone" || air(x, y - 1, z)) {
        up = true;
    } else if (below == "chorus_plant") {
        int height = 1;
        for (int i = 0; i < 4; ++i, ++height) {
            const std::string& n = nameAt(x, y - height - 1, z);
            if (n == "chorus_plant") continue;
            onStone = n == "end_stone";
            break;
        }
        up = height < 2 || height <= nextInt(onStone ? 5 : 4);
    }
    if (up && free(x, y + 1, z, x, z + 9) && air(x, y + 2, z)) {
        flower(x, y + 1, z, age);
        stem();
        return;
    }
    bool branched = false;
    for (int i = age < 4 ? nextInt(4) + (onStone ? 1 : 0) : 0; i > 0; --i) {
        const auto& d = kSides[nextInt(4)];
        const int px = x + d[0], pz = z + d[1];
        if (!air(px, y, pz) || !air(px, y - 1, pz) || !free(px, y, pz, x, z)) continue;
        flower(px, y, pz, age + 1);
        branched = true;
    }
    if (branched) stem();
    else flower(x, y, z, 5);
}

// The rest of the blocks that grow or change by themselves (each the game's randomTick, with its numbers).
void BlockPhysics::moreRandomTicks(int x, int y, int z, Block b, const std::string& name) {
    const auto nameAt = [&](int px, int py, int pz) -> const std::string& { return registry_.type(static_cast<int>(registry_.state(block(px, py, pz)).block)).name; };
    const auto put = [&](int px, int py, int pz, Block block) {
        if (host_.setBlock) host_.setBlock(px, py, pz, block);
    };
    const auto light = [&](int px, int py, int pz, bool blockOnly) {
        int s = 15, bl = 0;
        if (host_.light) host_.light(px, py, pz, s, bl);
        return blockOnly ? bl : std::max(s, bl);
    };
    const auto number = [&](Block at, const char* property) { return std::atoi(std::string(registry_.get(at, property)).c_str()); };
    const auto named = [&](const std::string& n) { return registry_.find(n); };
    const auto isAir = [&](int px, int py, int pz) { return registry_.isAir(block(px, py, pz)); };
    const auto waterSource = [&](Block at) { return registry_.type(static_cast<int>(registry_.state(at).block)).name == "water" && registry_.state(at).fluidLevel == 0; };
    static constexpr int kHorizontal[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};  // north, south, west, east
    static constexpr const char* kHorizontalName[4] = {"north", "south", "west", "east"};

    if (name == "vine") {  // VineBlock.randomTick (one tick in four): out sideways and round corners, up into the open, down below it
        if (!spreadVines_ || nextInt(4) != 0) return;
        static constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};  // down, up, north, south, west, east
        static constexpr const char* kFace[6] = {"down", "up", "north", "south", "west", "east"};
        static constexpr int kClockwise[6] = {-1, -1, 5, 4, 2, 3};  // north->east, south->west, west->north, east->south
        const auto opp = [](int d) { return d ^ 1; };
        const auto full = [&](int px, int py, int pz) { return registry_.state(block(px, py, pz)).has(kStateFullCollision); };  // (isAcceptableNeighbour: a full face)
        const auto vineAt = [&](int px, int py, int pz) { return nameAt(px, py, pz) == "vine"; };
        const auto canSpread = [&] {  // at most four others in the box round it
            int room = 5;
            for (int dx = -4; dx <= 4; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dz = -4; dz <= 4; ++dz)
                        if (vineAt(x + dx, y + dy, z + dz) && --room <= 0) return false;
            return true;
        };
        const auto has = [&](Block v, int d) { return registry_.get(v, kFace[d]) == "true"; };
        const auto withFace = [&](Block v, int d, bool on) { return registry_.with(v, kFace[d], on ? "true" : "false"); };
        const auto horizontal = [&](Block v) { return has(v, 2) || has(v, 3) || has(v, 4) || has(v, 5); };
        const auto vine = named("vine");
        if (!vine) return;
        Block plain = *vine;
        for (int d = 1; d < 6; ++d) plain = withFace(plain, d, false);
        const int d = nextInt(6);
        if (d >= 2 && !has(b, d)) {
            if (!canSpread()) return;
            const int px = x + kStep[d][0], pz = z + kStep[d][2];
            if (isAir(px, y, pz)) {
                const int cw = kClockwise[d], ccw = opp(cw);
                const bool a = has(b, cw), c = has(b, ccw);
                if (a && full(px + kStep[cw][0], y, pz + kStep[cw][2])) put(px, y, pz, withFace(plain, cw, true));
                else if (c && full(px + kStep[ccw][0], y, pz + kStep[ccw][2])) put(px, y, pz, withFace(plain, ccw, true));
                else if (a && isAir(px + kStep[cw][0], y, pz + kStep[cw][2]) && full(x + kStep[cw][0], y, z + kStep[cw][2])) put(px + kStep[cw][0], y, pz + kStep[cw][2], withFace(plain, opp(d), true));
                else if (c && isAir(px + kStep[ccw][0], y, pz + kStep[ccw][2]) && full(x + kStep[ccw][0], y, z + kStep[ccw][2])) put(px + kStep[ccw][0], y, pz + kStep[ccw][2], withFace(plain, opp(d), true));
                else if (nextFloat() < 0.05f && full(px, y + 1, pz)) put(px, y, pz, withFace(plain, 1, true));
            } else if (full(px, y, pz)) {
                put(x, y, z, withFace(b, d, true));
            }
            return;
        }
        if (d == 1 && y < kMaxY - 1) {
            if (full(x, y + 1, z)) {
                put(x, y, z, withFace(b, 1, true));
                return;
            }
            if (isAir(x, y + 1, z)) {
                if (!canSpread()) return;
                Block up = b;
                for (int h = 2; h < 6; ++h) {
                    const bool coin = nextInt(2) == 0;
                    if (coin || !full(x + kStep[h][0], y + 1, z + kStep[h][2])) up = withFace(up, h, false);
                }
                up = withFace(up, 1, false);
                if (horizontal(up)) put(x, y + 1, z, up);
                return;
            }
        }
        if (y > kMinY) {
            const bool airBelow = isAir(x, y - 1, z);
            if (airBelow || vineAt(x, y - 1, z)) {
                const Block target = airBelow ? plain : block(x, y - 1, z);
                Block copied = target;
                for (int h = 2; h < 6; ++h) {
                    if (nextInt(2) == 0 && has(b, h)) copied = withFace(copied, h, true);
                }
                if (copied != target && horizontal(copied)) put(x, y - 1, z, copied);
            }
        }
        return;
    }
    if (name == "redstone_ore" || name == "deepslate_redstone_ore") {  // RedStoneOreBlock.randomTick: the glow goes out
        if (registry_.get(b, "lit") == "true") put(x, y, z, registry_.with(b, "lit", "false"));
        return;
    }
    if (endsWith(name, "eyeblossom")) {
        eyeblossomTick(x, y, z, true);
        return;
    }
    if (name == "nether_portal") {  // NetherPortalBlock.randomTick: a zombified piglin steps out now and then
        if (host_.portalTick) host_.portalTick(x, y, z);
        return;
    }
    if (name == "ice") {  // IceBlock.randomTick: block light above 11 less what the ice dims melts it
        if (light(x, y, z, true) > 11 - registry_.state(b).dampening) {
            if (const auto water = named("water")) put(x, y, z, *water);
        }
        return;
    }
    if (name == "brittle_ice") {  // (the same, but it breaks and leaves nothing)
        if (light(x, y, z, true) > 11 - registry_.state(b).dampening && host_.destroyBlock) host_.destroyBlock(x, y, z);
        return;
    }
    if (name == "snow") {  // SnowLayerBlock.randomTick: block light above 11 (it drops nothing without a shovel)
        if (light(x, y, z, true) > 11) put(x, y, z, Block::Air);
        return;
    }
    if (name == "pumpkin_stem" || name == "melon_stem") {  // StemBlock.randomTick: grows like a crop; a ripe one puts its fruit beside it on soil
        if (light(x, y, z, false) < 9) return;
        float speed = 1.0f;
        for (int dx = -1; dx <= 1; ++dx) {
            for (int dz = -1; dz <= 1; ++dz) {
                const Block soil = block(x + dx, y - 1, z + dz);
                float g = 0.0f;
                if (registry_.type(static_cast<int>(registry_.state(soil).block)).name == "farmland") g = number(soil, "moisture") > 0 ? 3.0f : 1.0f;
                if (dx != 0 || dz != 0) g /= 4.0f;
                speed += g;
            }
        }
        if (nextInt(static_cast<int>(25.0f / speed) + 1) != 0) return;
        const int age = number(b, "age");
        if (age < 7) {
            put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
            return;
        }
        const int d = nextInt(4);
        const int fx = x + kHorizontal[d][0], fz = z + kHorizontal[d][1];
        const std::string& soil = nameAt(fx, y - 1, fz);
        static const char* const kSoil[] = {"farmland", "dirt", "grass_block", "podzol", "coarse_dirt", "mycelium", "rooted_dirt", "moss_block", "pale_moss_block", "mud", "muddy_mangrove_roots"};
        bool soilOk = false;
        for (const char* k : kSoil) soilOk = soilOk || soil == k;
        if (!isAir(fx, y, fz) || !soilOk) return;
        const bool pumpkin = name == "pumpkin_stem";
        const auto fruit = named(pumpkin ? "pumpkin" : "melon");
        const auto attached = named(pumpkin ? "attached_pumpkin_stem" : "attached_melon_stem");
        if (!fruit || !attached) return;
        if (soil == "grass_block") {
            if (const auto dirt = named("dirt")) put(fx, y - 1, fz, *dirt);  // (the soil under the fruit turns to dirt)
        }
        put(fx, y, fz, *fruit);
        put(x, y, z, registry_.with(*attached, "facing", kHorizontalName[d]));
        return;
    }
    // GrowingPlantHeadBlock.randomTick: the tip of kelp and of the nether's and the caves' vines grows a block on, while it is young.
    struct Head {
        const char* head;
        const char* body;
        int dy;
        double chance;
    };
    static constexpr Head kHeads[] = {{"kelp", "kelp_plant", 1, 0.14}, {"weeping_vines", "weeping_vines_plant", -1, 0.1}, {"twisting_vines", "twisting_vines_plant", 1, 0.1},
                                      {"cave_vines", "cave_vines_plant", -1, 0.1}};
    for (const Head& h : kHeads) {
        if (name != h.head) continue;
        const int age = number(b, "age");
        if (age >= 25 || !(nextFloat() < static_cast<float>(h.chance))) return;
        const int ty = y + h.dy;
        const Block into = block(x, ty, z);
        const bool kelp = name == "kelp";
        if (kelp ? !waterSource(into) : !registry_.isAir(into)) return;
        Block grown = registry_.with(b, "age", std::to_string(age + 1));
        if (name == "cave_vines") grown = registry_.with(grown, "berries", nextFloat() < 0.11f ? "true" : "false");
        put(x, ty, z, grown);
        if (const auto body = named(h.body)) {  // (what was the tip is the plant's body now)
            Block now = *body;
            if (name == "cave_vines") now = registry_.with(now, "berries", std::string(registry_.get(b, "berries")));
            put(x, y, z, now);
        }
        return;
    }
    if (name == "bamboo_sapling" || name == "bamboo") {  // BambooSaplingBlock / BambooStalkBlock.randomTick
        if (name == "bamboo" && number(b, "stage") != 0) return;
        if (nextInt(3) != 0 || !isAir(x, y + 1, z) || light(x, y + 1, z, false) < 9) return;
        const auto bamboo = named("bamboo");
        if (!bamboo) return;
        if (name == "bamboo_sapling") {
            put(x, y + 1, z, registry_.with(*bamboo, "leaves", "small"));
            return;
        }
        int height = 0;
        while (height < 16 && nameAt(x, y - height - 1, z) == "bamboo") ++height;
        if (height + 1 >= 16) return;
        // BambooStalkBlock.growBamboo
        const Block below = block(x, y - 1, z), below2 = block(x, y - 2, z);
        const bool belowBamboo = nameAt(x, y - 1, z) == "bamboo", below2Bamboo = nameAt(x, y - 2, z) == "bamboo";
        std::string leaves = "none";
        if (height + 1 >= 1) {
            if (!belowBamboo || registry_.get(below, "leaves") == "none") {
                leaves = "small";
            } else {
                leaves = "large";
                if (below2Bamboo) {
                    put(x, y - 1, z, registry_.with(below, "leaves", "small"));
                    put(x, y - 2, z, registry_.with(below2, "leaves", "none"));
                }
            }
        }
        const int age = number(b, "age") != 1 && !below2Bamboo ? 0 : 1;
        const int stage = ((height + 1) < 11 || !(nextFloat() < 0.25f)) && height + 1 != 15 ? 0 : 1;
        Block grown = registry_.with(*bamboo, "age", std::to_string(age));
        grown = registry_.with(grown, "leaves", leaves);
        put(x, y + 1, z, registry_.with(grown, "stage", std::to_string(stage)));
        return;
    }
    if (name == "brown_mushroom" || name == "red_mushroom") {  // MushroomBlock.randomTick: spreads a little where there are few of its kind
        if (nextInt(25) != 0) return;
        int room = 5;
        for (int dx = -4; dx <= 4; ++dx) {
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -4; dz <= 4; ++dz) {
                    if (nameAt(x + dx, y + dy, z + dz) == name && --room <= 0) return;
                }
            }
        }
        // MushroomBlock.canSurvive: on its own ground anywhere, else on a solid block in the dark (raw light below 13)
        const auto survives = [&](int px, int py, int pz) {
            const std::string& ground = nameAt(px, py - 1, pz);
            if (ground == "mycelium" || ground == "podzol" || ground == "crimson_nylium" || ground == "warped_nylium") return true;
            return light(px, py, pz, false) < 13 && registry_.state(block(px, py - 1, pz)).has(kStateFullCollision);
        };
        int px = x, py = y, pz = z;
        const auto step = [&](int& ox, int& oy, int& oz) {
            ox = px + nextInt(3) - 1;
            const int a = nextInt(2);
            oy = py + a - nextInt(2);
            oz = pz + nextInt(3) - 1;
        };
        int tx, ty, tz;
        step(tx, ty, tz);
        for (int k = 0; k < 4; ++k) {
            if (isAir(tx, ty, tz) && survives(tx, ty, tz)) px = tx, py = ty, pz = tz;
            step(tx, ty, tz);
        }
        if (isAir(tx, ty, tz) && survives(tx, ty, tz)) put(tx, ty, tz, b);
        return;
    }
    if (name == "budding_amethyst") {  // BuddingAmethystBlock.randomTick: a bud on one face grows a size, or a new one starts
        if (nextInt(5) != 0) return;
        static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        static constexpr const char* kDirName[6] = {"down", "up", "north", "south", "west", "east"};
        const int d = nextInt(6);
        const int px = x + kDir[d][0], py = y + kDir[d][1], pz = z + kDir[d][2];
        const Block there = block(px, py, pz);
        const std::string& n = nameAt(px, py, pz);
        const char* next = nullptr;
        if (registry_.isAir(there) || waterSource(there)) next = "small_amethyst_bud";
        else if (registry_.get(there, "facing") == kDirName[d]) next = n == "small_amethyst_bud" ? "medium_amethyst_bud" : n == "medium_amethyst_bud" ? "large_amethyst_bud" : n == "large_amethyst_bud" ? "amethyst_cluster" : nullptr;
        if (next == nullptr) return;
        if (const auto bud = named(next)) put(px, py, pz, registry_.with(registry_.with(*bud, "facing", kDirName[d]), "waterlogged", registry_.state(there).has(kStateWater) ? "true" : "false"));
        return;
    }
    if (name == "pointed_dripstone" || name == "sulfur_spike" || name == "icicle") {  // SpeleothemBlock.randomTick and what each adds
        const bool icicle = name == "icicle", dripstone = name == "pointed_dripstone";
        const auto dir = [&](int px, int py, int pz) -> int {  // -1 down (stalactite), 1 up, 0 not the same block
            if (nameAt(px, py, pz) != name) return 0;
            return registry_.get(block(px, py, pz), "vertical_direction") == "down" ? -1 : 1;
        };
        // calculateDripstoneThickness for the piece at (px, py, pz) pointing `d`.
        const auto thickness = [&](int px, int py, int pz, int d, bool merge) -> const char* {
            const int front = dir(px, py + d, pz);
            if (front == -d) return merge || registry_.get(block(px, py + d, pz), "thickness") == "tip_merge" ? "tip_merge" : "tip";
            if (front != d) return "tip";
            const std::string t(registry_.get(block(px, py + d, pz), "thickness"));
            if (t != "tip" && t != "tip_merge") return dir(px, py - d, pz) != d ? "base" : "middle";
            return "frustum";
        };
        const auto reshape = [&](int px, int py, int pz, int d, bool merge) {  // the piece and the two behind it
            for (int i = 0; i < 3; ++i, py -= d) {
                if (dir(px, py, pz) != d) return;
                const Block now = block(px, py, pz);
                const Block shaped = registry_.with(now, "thickness", thickness(px, py, pz, d, merge && i == 0));
                if (shaped != now) put(px, py, pz, shaped);
            }
        };
        const auto place = [&](int px, int py, int pz, int d) {  // createDripstone (or the merged tips when another tip points back)
            if (dir(px, py, pz) == -d && registry_.get(block(px, py, pz), "thickness") == "tip") {
                if (icicle) return;  // (IcicleBlock.shouldMergeTips)
                put(px, py, pz, registry_.with(block(px, py, pz), "thickness", "tip_merge"));
                reshape(px, py - d, pz, d, true);
                return;
            }
            if (!isAir(px, py, pz) && !waterSource(block(px, py, pz))) return;
            const auto piece = named(name);
            if (!piece) return;
            Block made = registry_.with(registry_.with(*piece, "vertical_direction", d < 0 ? "down" : "up"), "thickness", "tip");
            made = registry_.with(made, "waterlogged", waterSource(block(px, py, pz)) ? "true" : "false");
            put(px, py, pz, made);
            reshape(px, py - d, pz, d, false);
        };
        // IcicleBlock.wouldMelt: block light over 4, the Nether, or magma one or two blocks under it. The piece on the rock itself never goes.
        const auto wouldMelt = [&] { return light(x, y, z, true) > 4 || (host_.waterEvaporates && host_.waterEvaporates()) || nameAt(x, y - 1, z) == "magma_block" || nameAt(x, y - 2, z) == "magma_block"; };
        if (const int d = dir(x, y, z); icicle && dir(x, y - d, z) == d && wouldMelt()) {
            const bool tip = registry_.get(b, "thickness") == "tip" || registry_.get(b, "thickness") == "tip_merge";
            if (d > 0 || (tip && !isAir(x, y - 1, z))) {
                if (host_.destroyBlock) host_.destroyBlock(x, y, z);
            } else {
                dropStalactite(x, y, z);
            }
            return;
        }
        // A stalactite's top piece (isStalactiteStartPos), its tip (findTip, up to `limit` pieces).
        if (dir(x, y, z) != -1 || dir(x, y + 1, z) != 0) return;
        const auto tipOf = [&](int limit) -> std::optional<int> {
            for (int i = 0, py = y; i < limit; ++i, --py) {
                if (dir(x, py, z) != -1) return std::nullopt;
                const std::string t(registry_.get(block(x, py, z), "thickness"));
                if (t == "tip" || t == "tip_merge") return py;
            }
            return std::nullopt;
        };
        const float roll = dripstone ? nextFloat() : 1.0f;
        // maybeTransferFluid: water above the block it hangs from drips (17.6 %), lava (5.9 %), into the first cauldron within 11 below the tip
        // that takes it, 50 ticks and a tick a block of the fall later; mud over it gives up its water and dries to clay instead.
        if (roll < 0.17578125f) {
            const Block over = block(x, y + 2, z);
            const bool mud = nameAt(x, y + 2, z) == "mud";
            const bool water = mud || (registry_.state(over).has(kStateWater) && !registry_.state(over).has(kStateLava));
            if (mud) {  // (getFluidAboveStalactite: mud gives up its water and is clay; nothing drips that time)
                if (const auto clay = named("clay")) put(x, y + 2, z, *clay);
                return;
            }
            const bool lava = registry_.state(over).has(kStateLava);
            if ((water && roll < 0.17578125f) || (lava && roll < 0.05859375f)) {
                if (const auto tip = tipOf(11)) {
                    for (int py = *tip - 1; py >= *tip - 11; --py) {
                        const std::string& below = nameAt(x, py, z);
                        if (below == "cauldron" || (below == "water_cauldron" && water && number(block(x, py, z), "level") < 3)) {
                            drips_[{x, py, z}] = lava;
                            schedule(x, py, z, 50 + (*tip - py));
                            break;
                        }
                        if (below == "water_cauldron") break;
                        if (!isAir(x, py, z)) break;
                    }
                }
            }
        }
        // growStalactiteOrStalagmiteIfPossible (1.1 %): hanging from a dripstone block with a water source over it (a sulfur spike: from sulfur;
        // an icicle: from packed ice, where it would not melt, and only down), the tip (within 7, 2 or 4) grows
        // down a piece or a stalagmite grows up from the floor below (within 10 blocks of air).
        if (!(nextFloat() < 0.011377778f) || nameAt(x, y + 1, z) != (dripstone ? "dripstone_block" : icicle ? "packed_ice" : "sulfur")) return;
        if ((dripstone && !waterSource(block(x, y + 2, z))) || (icicle && wouldMelt())) return;
        const auto tip = tipOf(dripstone ? 7 : icicle ? 4 : 2);
        if (!tip || registry_.get(block(x, *tip, z), "thickness") != "tip" || registry_.get(block(x, *tip, z), "waterlogged") == "true") return;
        if (!isAir(x, *tip - 1, z) && !(dir(x, *tip - 1, z) == 1 && registry_.get(block(x, *tip - 1, z), "thickness") == "tip")) return;  // (canTipGrow)
        if (icicle || nextInt(2) == 0) {
            place(x, *tip - 1, z, -1);
            return;
        }
        for (int py = *tip - 1; py >= *tip - 10; --py) {  // growStalagmiteBelow
            const Block here = block(x, py, z);
            if (registry_.state(here).has(kStateWater) || registry_.state(here).has(kStateLava)) return;
            if (dir(x, py, z) == 1 && registry_.get(here, "thickness") == "tip") {
                place(x, py + 1, z, 1);
                return;
            }
            if (!isAir(x, py, z)) {
                if (registry_.state(here).has(kStateFullCollision)) place(x, py + 1, z, 1);
                return;
            }
        }
        return;
    }
    if (name == "chorus_flower") return chorusFlowerTick(x, y, z, b);
    if (name == "sweet_berry_bush") {  // SweetBerryBushBlock.randomTick
        const int age = number(b, "age");
        if (age < 3 && nextInt(5) == 0 && light(x, y + 1, z, false) >= 9) put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
        return;
    }
    if (name == "cocoa") {  // CocoaBlock.randomTick
        const int age = number(b, "age");
        if (nextInt(5) == 0 && age < 2) put(x, y, z, registry_.with(b, "age", std::to_string(age + 1)));
        return;
    }
    if (name.find("copper") != std::string::npos && name.rfind("waxed_", 0) != 0) {  // WeatheringCopper.changeOverTime
        const auto ageOf = [](const std::string& n) {
            if (n.find("copper") == std::string::npos || n.rfind("waxed_", 0) == 0) return -1;
            return n.rfind("exposed_", 0) == 0 ? 1 : n.rfind("weathered_", 0) == 0 ? 2 : n.rfind("oxidized_", 0) == 0 ? 3 : 0;
        };
        const int age = ageOf(name);
        if (age >= 3 || !(nextFloat() < 0.05688889f)) return;
        // The next stage's block (copper_block -> exposed_copper, cut_copper -> exposed_cut_copper ...), with the same properties.
        static constexpr const char* kPrefix[4] = {"", "exposed_", "weathered_", "oxidized_"};
        const std::string base = name.substr(std::string(kPrefix[age]).size());
        const std::string nextName = std::string(kPrefix[age + 1]) + (base == "copper_block" ? "copper" : base == "copper" ? "copper" : base);
        const auto nextBlock = named(age == 0 && base == "copper_block" ? "exposed_copper" : nextName);
        if (!nextBlock) return;
        int same = 0, older = 0;
        for (int dx = -4; dx <= 4; ++dx) {
            for (int dy = -4; dy <= 4; ++dy) {
                for (int dz = -4; dz <= 4; ++dz) {
                    if ((dx == 0 && dy == 0 && dz == 0) || std::abs(dx) + std::abs(dy) + std::abs(dz) > 4) continue;
                    const Block there = block(x + dx, y + dy, z + dz);
                    if (!registry_.state(there).has(kStateRandomTicks)) continue;  // (copper ore and the like do not weather)
                    const int other = ageOf(registry_.type(static_cast<int>(registry_.state(there).block)).name);
                    if (other < 0) continue;
                    if (other < age) return;  // (a less weathered piece near holds it back)
                    if (other > age) ++older;
                    else ++same;
                }
            }
        }
        const float f = static_cast<float>(older + 1) / static_cast<float>(older + same + 1);
        const float chance = f * f * (age == 0 ? 0.75f : 1.0f);
        if (!(nextFloat() < chance)) return;
        Block next = *nextBlock;
        for (const BlockProperty& prop : registry_.type(static_cast<int>(registry_.state(b).block)).properties) next = registry_.with(next, prop.name, registry_.get(b, prop.name));
        put(x, y, z, next);
        return;
    }
}

}  // namespace falcon
