#include "falcon/util/packed_key_hash.hpp"
#include "falcon/world/decoration.hpp"

#include "falcon/worldgen/legacy_noise.hpp"

#include <algorithm>
#include <limits>
#include <array>
#include <cmath>
#include <initializer_list>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace falcon {
namespace {

constexpr int kSeaLevel = 63;

std::uint64_t mix64(std::uint64_t z) {
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}
std::uint64_t columnHash(std::int64_t seed, int x, int z, std::uint64_t salt) {
    return mix64(static_cast<std::uint64_t>(seed) ^ mix64(static_cast<std::uint64_t>(static_cast<std::int64_t>(x)) * 0x9E3779B97F4A7C15ULL ^
                                                          static_cast<std::uint64_t>(static_cast<std::int64_t>(z)) * 0xC2B2AE3D27D4EB4FULL ^ salt));
}
double unit(std::uint64_t h) { return static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0); }

bool contains(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

}  // namespace

Block Decorator::named(const char* text) const { return registry_.parse(text).value_or(Block::Air); }

Decorator::Decorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed)
    : generator_(generator), registry_(registry), seed_(seed) {
    Blocks& b = b_;
    b.oakLog = named("oak_log[axis=y]");
    b.oakLeaves = named("oak_leaves[persistent=true]");
    b.birchLog = named("birch_log[axis=y]");
    b.birchLeaves = named("birch_leaves[persistent=true]");
    b.spruceLog = named("spruce_log[axis=y]");
    b.spruceLeaves = named("spruce_leaves[persistent=true]");
    b.acaciaLog = named("acacia_log[axis=y]");
    b.acaciaLeaves = named("acacia_leaves[persistent=true]");
    b.jungleLog = named("jungle_log[axis=y]");
    b.jungleLeaves = named("jungle_leaves[persistent=true]");
    b.cherryLog = named("cherry_log[axis=y]");
    b.cherryLeaves = named("cherry_leaves[persistent=true]");
    b.darkOakLog = named("dark_oak_log[axis=y]");
    b.darkOakLeaves = named("dark_oak_leaves[persistent=true]");
    b.shortGrass = named("short_grass");
    b.tallGrassLower = named("tall_grass[half=lower]");
    b.tallGrassUpper = named("tall_grass[half=upper]");
    b.fern = named("fern");
    b.deadBush = named("dead_bush");
    b.cactus = named("cactus");
    b.snow = named("snow[layers=1]");
    b.ice = named("ice");
    b.packedIce = named("packed_ice");
    b.snowBlock = named("snow_block");
    b.seagrass = named("seagrass");
    b.kelp = named("kelp");
    b.kelpPlant = named("kelp_plant");
    b.sugarCane = named("sugar_cane");
    b.grassBlock = named("grass_block");
    b.dirt = named("dirt");
    b.podzol = named("podzol");
    b.sand = named("sand");
    b.redSand = named("red_sand");
    b.water = named("water");
    b.moss = named("moss_block");
    b.lilyPad = named("lily_pad");
    for (const char* amount : {"1", "2", "3", "4"}) {
        for (const char* facing : {"north", "east", "south", "west"}) {
            b.leafLitter.push_back(named((std::string("leaf_litter[facing=") + facing + ",segment_amount=" + amount + "]").c_str()));
            b.wildflowers.push_back(named((std::string("wildflowers[facing=") + facing + ",flower_amount=" + amount + "]").c_str()));
            b.pinkPetals.push_back(named((std::string("pink_petals[facing=") + facing + ",flower_amount=" + amount + "]").c_str()));
        }
    }
    b.poplarLog = named("poplar_log[axis=y]");
    b.redPoplarLeaves = named("red_poplar_leaves[persistent=true]");
    b.orangePoplarLeaves = named("orange_poplar_leaves[persistent=true]");
    b.yellowPoplarLeaves = named("yellow_poplar_leaves[persistent=true]");
    b.pumpkin = named("pumpkin");
    b.brownMushroom = named("brown_mushroom");
    b.redMushroom = named("red_mushroom");
    b.fireflyBush = named("firefly_bush");
    b.bush = named("bush");
    b.shortDryGrass = named("short_dry_grass");
    b.tallDryGrass = named("tall_dry_grass");
    b.largeFernLower = named("large_fern[half=lower]");
    b.largeFernUpper = named("large_fern[half=upper]");
    b.berryBush = named("sweet_berry_bush[age=3]");
    b.melon = named("melon");
    b.redShrub = named("red_shrub");
    b.poppy = named("poppy");
    b.dandelion = named("dandelion");
    const auto list = [&](std::initializer_list<const char*> names) {
        std::vector<Block> out;
        for (const char* n : names) {
            const Block block = named(n);
            if (!registry_.isAir(block)) out.push_back(block);
        }
        return out;
    };
    b.flowersPlains = list({"poppy", "dandelion", "azure_bluet", "oxeye_daisy", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "cornflower"});
    b.flowersForest = list({"poppy", "dandelion", "lily_of_the_valley", "allium"});
    b.flowersMeadow = list({"dandelion", "azure_bluet", "oxeye_daisy", "cornflower", "allium", "poppy"});
    b.flowersFlower = list({"poppy", "dandelion", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy", "cornflower", "lily_of_the_valley"});
    b.flowersSwamp = list({"blue_orchid"});
    b.sunflowerLower = named("sunflower[half=lower]");
    b.sunflowerUpper = named("sunflower[half=upper]");
    b.roseBushLower = named("rose_bush[half=lower]");
    b.roseBushUpper = named("rose_bush[half=upper]");
    b.lilacLower = named("lilac[half=lower]");
    b.lilacUpper = named("lilac[half=upper]");
    b.peonyLower = named("peony[half=lower]");
    b.peonyUpper = named("peony[half=upper]");

    const worldgen::BiomeRegistry& biomes = generator_.biomes();
    profiles_.resize(biomes.size());
    for (std::size_t i = 0; i < biomes.size(); ++i) {
        profiles_[i] = profileFor(biomes.name(static_cast<worldgen::BiomeId>(i)));
        addFeatures(profiles_[i], biomes.info(static_cast<worldgen::BiomeId>(i)).features);
        profiles_[i].snow = biomes.info(static_cast<worldgen::BiomeId>(i)).temperature < 0.15f;
    }
}

worldgen::LodTrees Decorator::treeFacts(worldgen::BiomeId biome) const {
    worldgen::LodTrees out;
    if (biome >= profiles_.size()) return out;
    const Profile& p = profiles_[biome];
    out.kind = p.trees[0] == Tree::Poplar ? static_cast<int>(Tree::Oak) : static_cast<int>(p.trees[0]);  // (the far levels of detail know the 7 kinds)
    if (out.kind == 0) return out;
    out.perChunk = p.treesPerChunk;
    static constexpr int kHeights[8] = {0, 6, 6, 8, 6, 11, 6, 7};  // by kind: the middle of what placeTree makes
    out.height = kHeights[out.kind];
    return out;
}

// What each biome grows. The tree counts and the patch counts follow the game's own placed features: grass comes in a
// few patches a chunk, while flowers and tall grass sit behind a rarity filter (1 in 32 chunks for plains and forest),
// so most chunks have none and the ones that do have a clump.
Decorator::Profile Decorator::profileFor(const std::string& full) const {
    std::string n = full;
    if (n.rfind("minecraft:", 0) == 0) n.erase(0, 10);
    Profile p;
    using T = Tree;
    const auto set = [&p](Plant plant, float patches) { p.patches[static_cast<std::size_t>(plant)] = patches; };
    const auto trees = [&p](float perChunk, T a, T b, T c) {
        p.treesPerChunk = perChunk;
        p.trees[0] = a;
        p.trees[1] = b;
        p.trees[2] = c;
    };
    if (contains(n, "ocean") || contains(n, "river") || contains(n, "beach") || contains(n, "shore")) {
        p.seaPlants = contains(n, "ocean") || contains(n, "river");
        return p;
    }
    if (n == "plains" || n == "sunflower_plains") {
        trees(0.05f, T::Oak, T::None, T::None);
        set(Plant::Grass, 4.0f);
        set(Plant::Flower, 0.30f);  // flower_plains: 4-15 tries behind a 1 in 32 filter
        set(Plant::TallGrass, 0.20f);
        if (n == "sunflower_plains") {
            set(Plant::Sunflower, 0.33f);  // patch_sunflower: a 1 in 3 filter
            p.flowerSet = "plains";
        }
    } else if (n == "forest") {
        trees(9.0f, T::Oak, T::Oak, T::Birch);
        set(Plant::Grass, 2.0f);
        set(Plant::Flower, 0.12f);
        p.flowerSet = "forest";
        p.treeLitter = true;  // trees_birch_and_oak_leaf_litter
    } else if (n == "flower_forest") {
        trees(6.0f, T::Oak, T::Birch, T::Birch);
        set(Plant::Grass, 2.0f);
        set(Plant::Flower, 3.0f);  // the one biome that really is covered in flowers
        p.flowerSet = "flower";
    } else if (contains(n, "birch_forest")) {
        trees(9.0f, T::Birch, T::Birch, T::Birch);
        set(Plant::Grass, 2.0f);
        set(Plant::Flower, 0.12f);
        set(Plant::TallGrass, 0.15f);
        p.flowerSet = "forest";
    } else if (n == "dark_forest" || n == "pale_garden") {
        trees(14.0f, T::DarkOak, T::DarkOak, T::Oak);
        set(Plant::Grass, 1.0f);
        set(Plant::Flower, 0.10f);
        p.flowerSet = "forest";
        if (n == "dark_forest") p.treeLitter = true;  // dark_forest_vegetation: its trees are the *_leaf_litter ones
    } else if (contains(n, "taiga")) {
        trees(10.0f, T::Spruce, T::Spruce, T::Spruce);
        set(Plant::Grass, 1.0f);
        set(Plant::Fern, 2.0f);  // (its flowers are flower_default, from the biome's features)
    } else if (n == "snowy_plains" || n == "ice_spikes") {
        trees(0.3f, T::Spruce, T::None, T::None);
        set(Plant::Grass, 0.3f);
    } else if (contains(n, "jungle")) {
        trees(contains(n, "sparse") ? 3.0f : 18.0f, T::Jungle, T::Jungle, T::Oak);
        set(Plant::Grass, contains(n, "sparse") ? 6.0f : 10.0f);
        set(Plant::Fern, 3.0f);
        set(Plant::TallGrass, 1.0f);
        p.flowerSet = "forest";
    } else if (contains(n, "savanna")) {
        trees(1.2f, T::Acacia, T::Acacia, T::Oak);
        set(Plant::Grass, 6.0f);
        set(Plant::TallGrass, 0.5f);
    } else if (n == "desert") {
        set(Plant::Cactus, 1.0f / 6.0f);  // patch_cactus_desert: rarity_filter 6, then 10 tries
        set(Plant::DeadBush, 2.0f);       // patch_dead_bush_2: count 2, then 4 tries
    } else if (contains(n, "badlands")) {
        trees(contains(n, "wooded") ? 3.0f : 0.0f, T::Oak, T::Oak, T::Oak);
        set(Plant::Cactus, 1.0f / 13.0f);  // patch_cactus_decorated: rarity_filter 13, then 10 tries
        set(Plant::DeadBush, 20.0f);       // patch_dead_bush_badlands: count 20, then 4 tries
    } else if (n == "swamp" || n == "mangrove_swamp") {
        trees(2.5f, T::Oak, T::Oak, T::Oak);
        set(Plant::Grass, 2.0f);
        set(Plant::Flower, 0.15f);
        p.flowerSet = "swamp";
    } else if (n == "meadow") {
        trees(0.05f, T::Oak, T::None, T::None);
        set(Plant::Grass, 4.0f);
        set(Plant::Flower, 2.0f);  // meadows are flowery
        p.flowerSet = "meadow";
    } else if (n == "cherry_grove") {
        trees(5.0f, T::Cherry, T::Cherry, T::Cherry);
        set(Plant::Grass, 3.0f);  // (its flowers are pink petals, flower_cherry, from the biome's features)
    } else if (n == "grove") {
        trees(5.0f, T::Spruce, T::Spruce, T::Spruce);
    } else if (n == "dappled_forest") {
        trees(6.0f, T::Poplar, T::Poplar, T::Poplar);  // trees_dappled_forest: count 6 of poplars (red, orange, yellow), a few spruces, fallen poplars
        set(Plant::Grass, 2.0f);                        // patch_grass_forest
        p.treeLitter = true;                            // the *_poplar_leaf_litter trees
    } else if (contains(n, "windswept")) {
        trees(1.5f, T::Spruce, T::Oak, T::Spruce);
        set(Plant::Grass, 1.0f);
    }
    // snowy_slopes, peaks, mushroom fields and the cave biomes grow nothing here.
    return p;
}

// The patches the game's own data gives a biome (data/minecraft/worldgen/biome/*.json, "features"), with the counts of their placed features: a fraction is
// a rarity filter (1 in n chunks), a whole number a count of patches. noise: the count follows the biome-info noise (5 or 10).
void Decorator::addFeatures(Profile& p, const std::vector<std::string>& features) {
    struct Feature {
        const char* name;
        Plant plant;
        float patches;
        bool noise;
    };
    static const Feature kFeatures[] = {
        {"patch_sugar_cane", Plant::SugarCane, 1.0f / 6, false},
        {"patch_sugar_cane_desert", Plant::SugarCane, 1.0f, false},
        {"patch_sugar_cane_badlands", Plant::SugarCane, 1.0f / 5, false},
        {"patch_sugar_cane_swamp", Plant::SugarCane, 1.0f / 3, false},
        {"patch_pumpkin", Plant::Pumpkin, 1.0f / 300, false},
        {"brown_mushroom_normal", Plant::BrownMushroom, 1.0f / 256, false},
        {"brown_mushroom_taiga", Plant::BrownMushroom, 1.0f / 4, false},
        {"brown_mushroom_old_growth", Plant::BrownMushroom, 3.0f / 4, false},
        {"brown_mushroom_swamp", Plant::BrownMushroom, 2.0f, false},
        {"brown_mushroom_dappled_forest", Plant::BrownMushroom, 1.0f / 2, false},
        {"red_mushroom_normal", Plant::RedMushroom, 1.0f / 512, false},
        {"red_mushroom_taiga", Plant::RedMushroom, 1.0f / 256, false},
        {"red_mushroom_old_growth", Plant::RedMushroom, 1.0f / 171, false},
        {"red_mushroom_swamp", Plant::RedMushroom, 1.0f / 64, false},
        {"patch_firefly_bush_near_water", Plant::FireflyNearWater, 2.0f, false},
        {"patch_firefly_bush_near_water_swamp", Plant::FireflyNearWater, 3.0f, false},
        {"patch_firefly_bush_swamp", Plant::FireflyBush, 1.0f / 8, false},
        {"flower_default", Plant::DefaultFlower, 1.0f / 32, false},
        {"flower_warm", Plant::DefaultFlower, 1.0f / 16, false},
        {"patch_bush", Plant::Bush, 1.0f / 4, false},
        {"wildflowers_birch_forest", Plant::WildflowersBirch, 1.5f, false},
        {"wildflowers_meadow", Plant::WildflowersMeadow, 0.0f, true},
        {"patch_dry_grass_desert", Plant::DryGrass, 1.0f / 3, false},
        {"patch_dry_grass_badlands", Plant::DryGrass, 1.0f / 6, false},
        {"patch_large_fern", Plant::LargeFern, 1.0f / 5, false},
        {"patch_berry_common", Plant::Berry, 1.0f / 32, false},
        {"patch_berry_rare", Plant::Berry, 1.0f / 384, false},
        {"patch_melon", Plant::Melon, 1.0f / 6, false},
        {"patch_melon_sparse", Plant::Melon, 1.0f / 64, false},
        {"patch_red_shrub", Plant::RedShrub, 1.0f, false},
        {"flower_cherry", Plant::PinkPetals, 0.0f, true},
        {"patch_dead_bush", Plant::DeadBush, 1.0f, false},
        {"patch_leaf_litter", Plant::LeafLitter, 2.0f, false},
    };
    for (const std::string& name : features) {
        for (const Feature& f : kFeatures) {
            if (name != f.name) continue;
            p.patches[static_cast<std::size_t>(f.plant)] += f.patches;
            p.noiseCount[static_cast<std::size_t>(f.plant)] = p.noiseCount[static_cast<std::size_t>(f.plant)] || f.noise;
        }
    }
}

double Decorator::treeCandidate(int wx, int wz) const {
    constexpr double kCandidateCap = 0.09;  // no biome grows more than about 14 trees a chunk, so nothing above this can be a tree
    const double u = unit(columnHash(seed_, wx, wz, 0x33));
    if (u >= kCandidateCap) return -1.0;
    for (int dz = -2; dz <= 2; ++dz)  // the tree with the smallest number within two blocks stays, so trunks are never crowded
        for (int dx = -2; dx <= 2; ++dx)
            if ((dx != 0 || dz != 0) && unit(columnHash(seed_, wx + dx, wz + dz, 0x33)) < u) return -1.0;
    return u;
}

Decorator::Tree Decorator::treeChoice(int wx, int wz, double u, int ground, worldgen::BiomeId biome, std::uint64_t& h) const {
    if (ground <= kSeaLevel - 1 || ground >= 200) return Tree::None;
    const Profile& profile = profiles_[biome < profiles_.size() ? biome : 0];
    const double density = profile.treesPerChunk / 256.0 * 1.7;  // (some candidates are beaten by a neighbour)
    if (u >= density || profile.trees[0] == Tree::None) return Tree::None;
    h = columnHash(seed_, wx, wz, 0x44);
    return profile.trees[(h >> 40) % 3];
}

void Decorator::treeBlocks(int x0, int z0, int size, const std::function<int(int, int)>& groundAt, const std::function<void(int, int, int, bool, int)>& block) const {
    std::vector<Edit> none;
    for (int wz = z0 - 4; wz < z0 + size + 4; ++wz) {  // (4: an acacia's bend and canopy)
        for (int wx = x0 - 4; wx < x0 + size + 4; ++wx) {
            const double u = treeCandidate(wx, wz);
            if (u < 0.0) continue;
            int ground = groundAt(wx, wz);
            if (ground == std::numeric_limits<int>::min()) ground = generator_.surfaceHeightAt(wx, wz);
            std::uint64_t h = 0;
            const Tree kind = treeChoice(wx, wz, u, ground, generator_.biomeAt(wx, ground, wz), h);
            if (kind != Tree::None) placeTree(none, kind, 0, 0, wx, ground, wz, h, &block);
        }
    }
}

Decorator::Tree Decorator::placeTree(std::vector<Edit>& edits, Tree kind, int chunkX, int chunkZ, int wx, int groundY, int wz, std::uint64_t h,
                                     const std::function<void(int, int, int, bool, int)>* sink) const {
    const int x0 = chunkX * 16, z0 = chunkZ * 16;
    // (the kind as the far terrain counts them: a poplar's leaves as an oak's)
    const int lodKind = kind == Tree::Poplar ? static_cast<int>(Tree::Oak) : static_cast<int>(kind);
    const auto put = [&](int x, int y, int z, Block block, bool onlyIfAir) {
        if (sink != nullptr) return (*sink)(x, y, z, onlyIfAir, lodKind);
        if (x < x0 || x >= x0 + 16 || z < z0 || z >= z0 + 16 || y < kMinY || y >= kMaxY) return;  // the neighbour chunk draws its own part
        edits.push_back({static_cast<std::uint8_t>(x - x0), static_cast<std::uint8_t>(z - z0), static_cast<std::int16_t>(y), block, onlyIfAir});
    };
    std::uint64_t state = mix64(h);
    const auto rnd = [&](int bound) {
        state = mix64(state);
        return static_cast<int>((state >> 33) % static_cast<std::uint64_t>(bound));
    };
    Block log = b_.oakLog, leaves = b_.oakLeaves;
    if (kind == Tree::Poplar) {
        // trees_dappled_forest's weights: red poplar 200, orange 240, yellow 90, spruce 27, fallen poplar 120 (not made here: none).
        const int pick = rnd(677);
        if (pick >= 557) return Tree::None;
        if (pick >= 530) return placeTree(edits, Tree::Spruce, chunkX, chunkZ, wx, groundY, wz, mix64(h), sink);
        log = b_.poplarLog;
        leaves = pick < 200 ? b_.redPoplarLeaves : pick < 440 ? b_.orangePoplarLeaves : b_.yellowPoplarLeaves;
    }
    int height = 4 + rnd(3);
    switch (kind) {
        case Tree::Birch: log = b_.birchLog; leaves = b_.birchLeaves; height = 5 + rnd(3); break;
        case Tree::Spruce: log = b_.spruceLog; leaves = b_.spruceLeaves; height = 6 + rnd(4); break;
        case Tree::Acacia: log = b_.acaciaLog; leaves = b_.acaciaLeaves; height = 5 + rnd(3); break;
        case Tree::Jungle: log = b_.jungleLog; leaves = b_.jungleLeaves; height = 8 + rnd(6); break;
        case Tree::Cherry: log = b_.cherryLog; leaves = b_.cherryLeaves; height = 5 + rnd(2); break;
        case Tree::DarkOak: log = b_.darkOakLog; leaves = b_.darkOakLeaves; height = 6 + rnd(3); break;
        case Tree::Poplar: height = 7 + rnd(5); break;  // poplar_trunk_placer: base 7, + 0..4
        default: break;
    }
    const int top = groundY + height;  // the y of the highest log
    // A round blob of leaves: radius r around (cx, cz) at height y, corners of the wide layers taken off at random.
    const auto blob = [&](int cx, int cz, int y, int r, bool roundCorners) {
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                if (roundCorners && std::abs(dx) == r && std::abs(dz) == r && (r == 1 || rnd(2) == 0)) continue;
                put(wx + cx + dx, y, wz + cz + dz, leaves, true);
            }
        }
    };
    switch (kind) {
        case Tree::Spruce: {
            for (int y = groundY + 1; y <= top; ++y) put(wx, y, wz, log, false);
            // A cone: the layers widen going down, 0 1 2 1 2 3 ...
            for (int y = top + 1; y >= groundY + 3; --y) {
                const int k = top + 1 - y;
                const int r = k == 0 ? 0 : std::min(3, (k + 1) / 2);
                for (int dz = -r; dz <= r; ++dz) {
                    for (int dx = -r; dx <= r; ++dx) {
                        if (std::abs(dx) + std::abs(dz) > r + (r > 1 ? 1 : 0)) continue;
                        put(wx + dx, y, wz + dz, leaves, true);
                    }
                }
            }
            break;
        }
        case Tree::Acacia: {
            static constexpr int kDir[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            const int* d = kDir[rnd(4)];
            const int bend = groundY + 3 + rnd(2);
            int cx = wx, cz = wz;
            for (int y = groundY + 1; y <= top; ++y) {
                if (y > bend) {
                    cx += d[0];
                    cz += d[1];
                    if (y > bend + 1 && y > top - 1) { /* stays */ }
                }
                put(cx, y, cz, log, false);
            }
            // A flat canopy: wide below, small on top.
            for (int dz = -3; dz <= 3; ++dz) {
                for (int dx = -3; dx <= 3; ++dx) {
                    if (std::abs(dx) + std::abs(dz) > 4 || (std::abs(dx) == 3 && std::abs(dz) == 3)) continue;
                    put(cx + dx, top, cz + dz, leaves, true);
                }
            }
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (std::abs(dx) + std::abs(dz) > 3) continue;
                    put(cx + dx, top + 1, cz + dz, leaves, true);
                }
            }
            break;
        }
        case Tree::Jungle: {
            for (int y = groundY + 1; y <= top; ++y) put(wx, y, wz, log, false);
            blob(0, 0, top - 2, 2, true);
            blob(0, 0, top - 1, 3, true);
            blob(0, 0, top, 3, true);
            blob(0, 0, top + 1, 2, true);
            blob(0, 0, top + 2, 1, true);
            break;
        }
        case Tree::Cherry: {
            for (int y = groundY + 1; y <= top; ++y) put(wx, y, wz, log, false);
            blob(0, 0, top - 2, 2, true);
            blob(0, 0, top - 1, 3, true);
            blob(0, 0, top, 3, true);
            blob(0, 0, top + 1, 2, true);
            break;
        }
        case Tree::DarkOak: {
            for (int y = groundY + 1; y <= top; ++y) put(wx, y, wz, log, false);
            blob(0, 0, top - 2, 2, true);
            blob(0, 0, top - 1, 3, true);
            blob(0, 0, top, 3, true);
            blob(0, 0, top + 1, 2, true);
            break;
        }
        case Tree::Poplar: {
            // ponytail: a tall narrow crown standing in for the game's poplar_foliage_placer (5 or 6 layers, holes in its sides); its 1 to 4 short
            // branches are left out. Read the placer's code if the shape ever matters.
            for (int y = groundY + 1; y <= top; ++y) put(wx, y, wz, log, false);
            const int layers = 5 + rnd(2);
            for (int k = 0; k <= layers; ++k) {
                const int y = top + 1 - k;
                const int r = (k == 0) ? 0 : (k == 1 || k == layers) ? 1 : 2;
                for (int dz = -r; dz <= r; ++dz) {
                    for (int dx = -r; dx <= r; ++dx) {
                        if (r == 2 && std::abs(dx) == 2 && std::abs(dz) == 2) continue;  // (round)
                        if ((std::abs(dx) == r || std::abs(dz) == r) && r > 0 && rnd(100) < 15) continue;  // side_hole_chance 0.15
                        put(wx + dx, y, wz + dz, leaves, true);
                    }
                }
            }
            break;
        }
        default: {  // oak and birch
            for (int y = groundY + 1; y <= top; ++y) put(wx, y, wz, log, false);
            blob(0, 0, top - 2, 2, true);
            blob(0, 0, top - 1, 2, true);
            blob(0, 0, top, 1, true);
            blob(0, 0, top + 1, 1, true);
            break;
        }
    }
    return kind;
}

// The game's place_on_ground tree decorators of the *_leaf_litter trees: 96 tries within 4 blocks of the trunk (1 to 3 segments), then 150 within 2
// (1 to 4). A try picks a column and a height within 2 of the trunk's foot, and lays litter only where that height is the ground there (a solid
// top with air above), so slopes get less and the carpet is thickest by the trunk. Each chunk lays the part that falls inside it.
void Decorator::placeTreeLitter(std::vector<Edit>& edits, const Chunk& chunk, const worldgen::ChunkExtras& extras, int chunkX, int chunkZ, int wx, int groundY, int wz,
                                std::uint64_t h) const {
    if (b_.leafLitter.size() < 16) return;
    const int x0 = chunkX * 16, z0 = chunkZ * 16;
    std::uint64_t state = mix64(h ^ 0x6C69747465720000ULL);
    const auto rnd = [&state](int bound) {
        state = mix64(state);
        return static_cast<int>((state >> 33) % static_cast<std::uint64_t>(bound));
    };
    struct Ring {
        int radius, tries, variants;
    };
    for (const Ring ring : {Ring{4, 96, 12}, Ring{2, 150, 16}}) {
        for (int t = 0; t < ring.tries; ++t) {
            const int x = wx + rnd(2 * ring.radius + 1) - ring.radius, z = wz + rnd(2 * ring.radius + 1) - ring.radius;
            const int y = groundY + rnd(5) - 2;  // the block under the litter: the trunk's foot stands on groundY
            const Block litter = b_.leafLitter[static_cast<std::size_t>(rnd(ring.variants))];
            if (x < x0 || x >= x0 + 16 || z < z0 || z >= z0 + 16) continue;
            const int lx = x - x0, lz = z - z0;
            if (extras.heightmaps.worldSurface[static_cast<std::size_t>(lx + 16 * lz)] - 1 != y || y + 1 >= kMaxY) continue;
            if (!registry_.state(chunk.at(lx, y, lz)).has(kStateOpaqueCube) || !registry_.isAir(chunk.at(lx, y + 1, lz))) continue;
            edits.push_back({static_cast<std::uint8_t>(lx), static_cast<std::uint8_t>(lz), static_cast<std::int16_t>(y + 1), litter, true});
        }
    }
}

void Decorator::decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const {
    std::vector<Edit> edits;
    edits.reserve(512);
    const int x0 = chunkX * 16, z0 = chunkZ * 16;
    const BlockRegistry& reg = registry_;
    const int grassIndex = reg.state(b_.grassBlock).block, podzolIndex = reg.state(b_.podzol).block;
    const int sandIndex = reg.state(b_.sand).block, redSandIndex = reg.state(b_.redSand).block;
    // What a dead bush may stand on besides sand (the game's supports_dry_vegetation: terracotta, and the grounds plants grow on).
    std::unordered_set<int> dryVegetationGround;
    for (const char* name : {"terracotta", "white_terracotta", "orange_terracotta", "magenta_terracotta", "light_blue_terracotta", "yellow_terracotta", "lime_terracotta", "pink_terracotta",
                             "gray_terracotta", "light_gray_terracotta", "cyan_terracotta", "purple_terracotta", "blue_terracotta", "brown_terracotta", "green_terracotta", "red_terracotta",
                             "black_terracotta", "dirt", "coarse_dirt", "rooted_dirt", "podzol", "grass_block", "mycelium", "moss_block", "mud", "farmland"}) {
        const Block block = named(name);
        if (!registry_.isAir(block)) dryVegetationGround.insert(reg.state(block).block);
    }
    // The game's dirt tag: what grass, flowers, bushes and ferns grow on.
    std::unordered_set<int> dirtGround;
    for (const char* name : {"grass_block", "dirt", "coarse_dirt", "rooted_dirt", "podzol", "mycelium", "moss_block", "pale_moss_block", "mud", "muddy_mangrove_roots"}) {
        const Block block = named(name);
        if (!registry_.isAir(block)) dirtGround.insert(reg.state(block).block);
    }
    std::vector<std::array<int, 2>> cactusColumns;  // (the cacti this chunk has laid down so far, by world column)

    // ---- the ground: snow, ice and sea plants, column by column (this chunk's own columns) ----
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const int wx = x0 + x, wz = z0 + z;
            const int surface = extras.heightmaps.worldSurface[static_cast<std::size_t>(x + 16 * z)] - 1;  // the highest block
            if (surface < kMinY || surface + 1 >= kMaxY) continue;
            const Block top = chunk.at(x, surface, z);
            const worldgen::BiomeId biomeId = extras.biomes.at(x >> 2, surface >> 2, z >> 2);
            const Profile& profile = profiles_[biomeId < profiles_.size() ? biomeId : 0];
            const double u = unit(columnHash(seed_, wx, wz, 0x11));
            const double v = unit(columnHash(seed_, wx, wz, 0x22));
            const StateInfo& info = reg.state(top);
            if (info.has(kStateLiquid)) {
                if (!info.has(kStateWater)) continue;
                if (profile.snow) {  // the sea freezes over in the cold
                    edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(surface), b_.ice, false});
                    continue;
                }
                if (profile.seaPlants) {
                    const int floorY = extras.heightmaps.oceanFloor[static_cast<std::size_t>(x + 16 * z)] - 1;
                    const int depth = surface - floorY;
                    if (floorY < kMinY || depth < 1) continue;
                    const Block floorBlock = chunk.at(x, floorY, z);
                    if (reg.state(floorBlock).has(kStateLiquid) || reg.isAir(floorBlock)) continue;
                    if (u < 0.08) {
                        edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(floorY + 1), b_.seagrass, true});
                    } else if (u < 0.105 && depth >= 4) {  // kelp: a stalk of 2..depth-1 blocks, topped by the tip
                        const int length = 2 + static_cast<int>(v * std::max(1, depth - 3));
                        for (int k = 1; k <= length && floorY + k < surface; ++k) {
                            edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(floorY + k),
                                             k == length ? b_.kelp : b_.kelpPlant, true});
                        }
                    }
                } else if (profile.flowerSet != nullptr && std::string(profile.flowerSet) == "swamp" && surface + 1 < kMaxY && u < 0.04 && surface == kSeaLevel - 1) {
                    edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(surface + 1), b_.lilyPad, true});
                }
                continue;
            }
            if (reg.isAir(top)) continue;
            // Snow lies on the ground in the cold biomes (the game's freeze_top_layer, which is also per column).
            if (profile.snow && info.has(kStateFullCollision) && reg.isAir(chunk.at(x, surface + 1, z))) {
                const int blockIndex = info.block;
                if (blockIndex == grassIndex || blockIndex == podzolIndex) {
                    edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(surface), reg.with(top, "snowy", "true"), false});
                }
                edits.push_back({static_cast<std::uint8_t>(x), static_cast<std::uint8_t>(z), static_cast<std::int16_t>(surface + 1), b_.snow, true});
            }
        }
    }

    // ---- trees: decided from their own position, so the neighbouring chunks agree on them. Before the plants, as in the game (its biomes list
    // the trees first): the leaf litter round a trunk takes the ground before grass can ----
    for (int wz = z0 - 4; wz < z0 + 20; ++wz) {  // (4: the leaf litter round a trunk reaches that far; leaves 3)
        for (int wx = x0 - 4; wx < x0 + 20; ++wx) {
            const double u = treeCandidate(wx, wz);
            if (u < 0.0) continue;
            const bool inside = wx >= x0 && wx < x0 + 16 && wz >= z0 && wz < z0 + 16;
            int ground;
            worldgen::BiomeId biomeId;
            if (inside) {
                const int x = wx - x0, z = wz - z0;
                ground = extras.heightmaps.worldSurface[static_cast<std::size_t>(x + 16 * z)] - 1;
                biomeId = extras.biomes.at(x >> 2, ground >> 2, z >> 2);
                const Block top = chunk.at(x, ground, z);
                const StateInfo& ti = reg.state(top);
                if (ti.has(kStateLiquid) || !ti.has(kStateFullCollision)) continue;  // not on water, plants or air
            } else {
                ground = generator_.surfaceHeightAt(wx, wz);
                biomeId = generator_.biomeAt(wx, ground, wz);
            }
            std::uint64_t h = 0;
            const Tree kind = treeChoice(wx, wz, u, ground, biomeId, h);
            if (kind == Tree::None) continue;
            const Tree made = placeTree(edits, kind, chunkX, chunkZ, wx, ground, wz, h);
            const Profile& profile = profiles_[biomeId < profiles_.size() ? biomeId : 0];
            if (profile.treeLitter && (made == Tree::Oak || made == Tree::Birch || made == Tree::DarkOak || made == Tree::Poplar)) {
                placeTreeLitter(edits, chunk, extras, chunkX, chunkZ, wx, ground, wz, h);
            }
        }
    }

    // ---- plants, in patches (plantTries) ----
    // The ground at the spot of a patch that starts in a neighbouring chunk (asked of the generator once per column).
    std::unordered_map<std::uint64_t, int, PackedKeyHash> groundOutside;
    const auto groundAt = [&](int wx, int wz) {
        if (wx >= x0 && wx < x0 + 16 && wz >= z0 && wz < z0 + 16) return extras.heightmaps.worldSurface[static_cast<std::size_t>((wx - x0) + 16 * (wz - z0))] - 1;
        const auto [it, added] = groundOutside.try_emplace(static_cast<std::uint64_t>(static_cast<std::uint32_t>(wx)) << 32 | static_cast<std::uint32_t>(wz), 0);
        if (added) it->second = generator_.surfaceHeightAt(wx, wz);
        return it->second;
    };
    const auto biomeAt = [&](int wx, int y, int wz) { return extras.biomes.at((wx - x0) >> 2, y >> 2, (wz - z0) >> 2); };
    // Water (or a full block) beside a block of this chunk. ponytail: a side in the neighbouring chunk counts as dry and open, so sugar cane and firefly bushes miss
    // the shores that a chunk border runs along.
    const auto beside = [&](int x, int y, int z, StateFlag flag) {
        for (const auto& [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
            const int nx = x + dx, nz = z + dz;
            if (nx >= 0 && nx < 16 && nz >= 0 && nz < 16 && reg.state(chunk.at(nx, y, nz)).has(flag)) return true;
        }
        return false;
    };
    const auto groundOf = [&](int wx, int wz, int surface) {
        const int x = wx - x0, z = wz - z0;
        const StateInfo& info = reg.state(chunk.at(x, surface, z));
        Ground g;
        g.solid = info.has(kStateFullCollision) && !info.has(kStateLiquid);
        g.dirt = dirtGround.count(info.block) != 0;
        g.sandy = info.block == sandIndex || info.block == redSandIndex;
        g.grass = info.block == grassIndex;
        g.dryGround = dryVegetationGround.count(info.block) != 0;
        g.opaque = info.has(kStateOpaqueCube);
        g.airAbove = reg.isAir(chunk.at(x, surface + 1, z));
        g.airTwoAbove = reg.isAir(chunk.at(x, surface + 2, z));
        g.waterBeside = beside(x, surface, z, kStateWater);
        g.solidBeside = beside(x, surface + 1, z, kStateFullCollision);
        return g;
    };
    for (int dcz = -1; dcz <= 1; ++dcz) {
        for (int dcx = -1; dcx <= 1; ++dcx) {
            const int ncx = chunkX + dcx, ncz = chunkZ + dcz;
            // (how many patches a chunk has: from the biome at its middle)
            const worldgen::BiomeId midBiome = dcx == 0 && dcz == 0 ? extras.biomes.at(1, (extras.heightmaps.worldSurface[8 + 16 * 8] - 1) >> 2, 1)
                                                                    : generator_.biomeAt(ncx * 16 + 8, kSeaLevel, ncz * 16 + 8);
            plantTries(ncx, ncz, midBiome, x0, z0, x0 + 16, z0 + 16, groundAt, biomeAt, groundOf, cactusColumns, [&](int wx, int y, int wz, Block block) {
                edits.push_back({static_cast<std::uint8_t>(wx - x0), static_cast<std::uint8_t>(wz - z0), static_cast<std::int16_t>(y), block, true});
            });
        }
    }

    // ---- apply: one rebuilt section per touched section ----
    // (stable: where two trees share a block the later edit wins, and std::sort would leave that to each compiler's library)
    std::stable_sort(edits.begin(), edits.end(), [](const Edit& a, const Edit& b) { return sectionOf(a.y) < sectionOf(b.y); });
    std::size_t i = 0;
    while (i < edits.size()) {
        const int sy = sectionOf(edits[i].y);
        SectionBuilder builder;
        builder.load(chunk.sections[static_cast<std::size_t>(sy)]);
        for (; i < edits.size() && sectionOf(edits[i].y) == sy; ++i) {
            const Edit& e = edits[i];
            const int ly = (e.y - kMinY) & 15;
            if (e.onlyIfAir) {
                const StateInfo& current = reg.state(builder.get(e.x, ly, e.z));
                if (!current.has(kStateAir) && !(current.has(kStateReplaceable) && !current.has(kStateLiquid))) continue;
            }
            builder.set(e.x, ly, e.z, e.block);
        }
        chunk.sections[static_cast<std::size_t>(sy)] = builder.build();
    }
}

// Each patch starts somewhere in a chunk and scatters its tries around that spot, so plants grow in clumps with bare ground between, as the game's random_patch
// features do. Patches of the neighbouring chunks reach into a chunk, so each chunk also lays down the parts of theirs that fall inside it: the borders match
// whatever order chunks are made in. As in the game every try also moves up or down (a trapezoid of `dy`) from the ground at the patch's own spot and only counts
// where that lands in the air just above the ground: on flat ground one try in four of a dy-3 patch, fewer on slopes.
struct Decorator::PatchKind {
    Plant plant;
    Block block;
    Block upper;  // the top half of a two block tall plant (Air: one block tall)
    int tries;
    int spread;
    int dy;
    std::uint64_t salt;
};

void Decorator::plantTries(int ncx, int ncz, worldgen::BiomeId midBiome, int x0, int z0, int x1, int z1, const std::function<int(int, int)>& groundAt,
                           const std::function<worldgen::BiomeId(int, int, int)>& biomeAt, const std::function<Ground(int, int, int)>& groundOf,
                           std::vector<std::array<int, 2>>& cactusColumns, const std::function<void(int, int, int, Block)>& put) const {
    const PatchKind kKinds[] = {
        {Plant::Grass, b_.shortGrass, Block::Air, 32, 7, 3, 0x51},
        {Plant::Fern, b_.fern, Block::Air, 32, 7, 3, 0x52},
        {Plant::TallGrass, b_.tallGrassLower, b_.tallGrassUpper, 48, 7, 3, 0x53},
        {Plant::Flower, Block::Air, Block::Air, 48, 6, 3, 0x54},  // the flower itself is picked per plant
        {Plant::Sunflower, b_.sunflowerLower, b_.sunflowerUpper, 48, 7, 3, 0x55},
        {Plant::Cactus, b_.cactus, Block::Air, 10, 7, 3, 0x56},
        {Plant::DeadBush, b_.deadBush, Block::Air, 4, 7, 3, 0x57},
        {Plant::LeafLitter, Block::Air, Block::Air, 32, 7, 3, 0x58},  // the litter itself is picked per try
        {Plant::SugarCane, b_.sugarCane, Block::Air, 20, 4, 0, 0x59},
        {Plant::Pumpkin, b_.pumpkin, Block::Air, 96, 7, 3, 0x5A},
        {Plant::BrownMushroom, b_.brownMushroom, Block::Air, 96, 7, 3, 0x5B},
        {Plant::RedMushroom, b_.redMushroom, Block::Air, 96, 7, 3, 0x5C},
        {Plant::FireflyBush, b_.fireflyBush, Block::Air, 20, 4, 3, 0x5D},
        {Plant::FireflyNearWater, b_.fireflyBush, Block::Air, 20, 4, 3, 0x5E},
        {Plant::Bush, b_.bush, Block::Air, 24, 5, 3, 0x5F},
        {Plant::WildflowersBirch, Block::Air, Block::Air, 64, 6, 2, 0x60},
        {Plant::WildflowersMeadow, Block::Air, Block::Air, 8, 6, 2, 0x61},
        {Plant::DryGrass, Block::Air, Block::Air, 64, 7, 3, 0x62},
        {Plant::LargeFern, b_.largeFernLower, b_.largeFernUpper, 96, 7, 3, 0x63},
        {Plant::Berry, b_.berryBush, Block::Air, 96, 7, 3, 0x64},
        {Plant::Melon, b_.melon, Block::Air, 64, 7, 3, 0x65},
        {Plant::RedShrub, b_.redShrub, Block::Air, 8, 7, 3, 0x66},
        {Plant::PinkPetals, Block::Air, Block::Air, 96, 6, 2, 0x67},
        {Plant::DefaultFlower, Block::Air, Block::Air, 64, 7, 3, 0x68},
    };
    const worldgen::BiomeTemperatureNoise& infoNoise = worldgen::BiomeTemperatureNoise::instance();
    const Profile& midProfile = profiles_[midBiome < profiles_.size() ? midBiome : 0];
    for (const PatchKind& kind : kKinds) {
        // How many patches the chunk has of this plant: the same everywhere in it, from the biome at its middle.
        float want = midProfile.patchesOf(kind.plant);
        if (midProfile.noiseCount[static_cast<std::size_t>(kind.plant)]) want = infoNoise.biomeInfo(ncx * 16 / 200.0, ncz * 16 / 200.0) < -0.8 ? 5.0f : 10.0f;
        if (want <= 0.0f) continue;
        const std::uint64_t chunkSeed = columnHash(seed_, ncx, ncz, kind.salt);
        int count = static_cast<int>(want);
        if (unit(mix64(chunkSeed)) < static_cast<double>(want) - count) ++count;  // a fraction is the chance of one more
        for (int patch = 0; patch < count; ++patch) {
            std::uint64_t state = mix64(chunkSeed + static_cast<std::uint64_t>(patch) * 0x9E3779B97F4A7C15ULL);
            const auto rnd = [&state](int bound) {
                state = mix64(state);
                return static_cast<int>((state >> 33) % static_cast<std::uint64_t>(bound));
            };
            const int originX = ncx * 16 + rnd(16);
            const int originZ = ncz * 16 + rnd(16);
            // A patch whose tries cannot reach the box is left (and its ground not asked for).
            if (originX + kind.spread < x0 || originX - kind.spread >= x1 || originZ + kind.spread < z0 || originZ - kind.spread >= z1) continue;
            const int originHeight = groundAt(originX, originZ) + 1;  // (the air above the ground at the patch's spot)
            for (int t = 0; t < kind.tries; ++t) {
                // The game's trapezoid offset: two rolls added, so the middle of the patch is the thickest.
                const int ox = (rnd(kind.spread + 1) + rnd(kind.spread + 1)) - kind.spread;
                const int oz = (rnd(kind.spread + 1) + rnd(kind.spread + 1)) - kind.spread;
                const int oy = kind.dy > 0 ? rnd(kind.dy + 1) + rnd(kind.dy + 1) - kind.dy : 0;
                const int roll = rnd(1024);
                const int wx = originX + ox, wz = originZ + oz;
                if (wx < x0 || wx >= x1 || wz < z0 || wz >= z1) continue;  // laid down by whoever asks for that spot
                const int surface = groundAt(wx, wz);
                if (surface < kMinY || surface + 2 >= kMaxY) continue;
                // The biome where the plant actually lands has to grow it too (the game's biome filter).
                const worldgen::BiomeId here = biomeAt(wx, surface, wz);
                const Profile& hereProfile = profiles_[here < profiles_.size() ? here : 0];
                if (hereProfile.patchesOf(kind.plant) <= 0.0f && !hereProfile.noiseCount[static_cast<std::size_t>(kind.plant)]) continue;
                if (originHeight + oy != surface + 1) continue;  // (not in the air on the ground here)
                const Ground g = groundOf(wx, wz, surface);
                if (!g.solid || !g.airAbove) continue;
                Block lower = kind.block, upper = kind.upper;
                bool ground = g.dirt;  // (the game's dirt tag: what grass, flowers and bushes grow on)
                switch (kind.plant) {
                    case Plant::Cactus: ground = g.sandy; break;  // (the game's tag of what a cactus stands on: sand, red sand)
                    case Plant::DeadBush: ground = g.sandy || g.dryGround; break;  // (sand, terracotta, dirt)
                    case Plant::DryGrass:
                        ground = g.sandy || g.dryGround;
                        lower = (roll & 1) ? b_.tallDryGrass : b_.shortDryGrass;
                        break;
                    case Plant::LeafLitter:
                        ground = g.grass && b_.leafLitter.size() >= 12;  // (on grass blocks only)
                        if (ground) lower = b_.leafLitter[static_cast<std::size_t>(roll % 12)];
                        break;
                    case Plant::Pumpkin:
                    case Plant::Berry:
                    case Plant::Melon: ground = g.grass; break;  // (the game's filters: a grass block below)
                    case Plant::BrownMushroom:
                    case Plant::RedMushroom: ground = g.opaque; break;  // (any solid block: there is no light yet while a world is made)
                    case Plant::SugarCane: ground = (g.dirt || g.sandy) && g.waterBeside; break;
                    case Plant::FireflyNearWater: ground = g.dirt && g.waterBeside; break;
                    case Plant::WildflowersBirch:
                    case Plant::WildflowersMeadow:
                        if (b_.wildflowers.size() >= 16) lower = b_.wildflowers[static_cast<std::size_t>(roll % 16)];
                        break;
                    case Plant::PinkPetals:
                        if (b_.pinkPetals.size() >= 16) lower = b_.pinkPetals[static_cast<std::size_t>(roll % 16)];
                        break;
                    case Plant::DefaultFlower: lower = roll % 3 < 2 ? b_.poppy : b_.dandelion; break;  // (poppy 2 : dandelion 1)
                    default: break;
                }
                if (!ground) continue;
                if (kind.plant == Plant::Flower) {
                    const std::string setName = hereProfile.flowerSet ? hereProfile.flowerSet : "plains";
                    const std::vector<Block>& flowers = setName == "forest" ? b_.flowersForest : setName == "meadow" ? b_.flowersMeadow
                                                        : setName == "flower" ? b_.flowersFlower : setName == "swamp" ? b_.flowersSwamp
                                                                                                                     : b_.flowersPlains;
                    if (flowers.empty()) continue;
                    if (setName == "flower" && roll < 70) {  // a flower forest also has the tall ones
                        const int which = roll % 3;
                        lower = which == 0 ? b_.lilacLower : which == 1 ? b_.roseBushLower : b_.peonyLower;
                        upper = which == 0 ? b_.lilacUpper : which == 1 ? b_.roseBushUpper : b_.peonyUpper;
                    } else {
                        lower = flowers[static_cast<std::size_t>(roll) % flowers.size()];
                        upper = Block::Air;
                    }
                }
                if (registry_.isAir(lower)) continue;
                if (!registry_.isAir(upper) && !g.airTwoAbove) continue;
                if (kind.plant == Plant::Cactus || kind.plant == Plant::SugarCane) {
                    if (kind.plant == Plant::Cactus) {
                        // A cactus lives only where nothing solid is beside its foot (CactusBlock.canSurvive): not against a dune's slope, not next to another cactus.
                        bool crowded = g.solidBeside;
                        for (const auto& [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}})
                            for (const auto& column : cactusColumns) crowded = crowded || (column[0] == wx + dx && column[1] == wz + dz);
                        if (crowded) continue;
                        cactusColumns.push_back({wx, wz});
                    }
                    // A column, mostly short (BiasedToBottomInt): a cactus 1 to 3 blocks, sugar cane 2 to 4.
                    const int inner = (roll >> 2) % 3;
                    const int height = (kind.plant == Plant::Cactus ? 1 : 2) + ((roll >> 5) % (inner + 1));
                    for (int k = 1; k <= height && surface + k < kMaxY; ++k) put(wx, surface + k, wz, lower);
                    continue;
                }
                put(wx, surface + 1, wz, lower);
                if (!registry_.isAir(upper)) put(wx, surface + 2, wz, upper);
            }
        }
    }
}

void Decorator::plantBlocks(int x0, int z0, int size, const std::function<std::pair<int, worldgen::LodGround>(int, int)>& groundAt,
                            const std::function<void(int, int, int, Block)>& block) const {
    using worldgen::LodGround;
    const auto height = [&](int x, int z) { return groundAt(x, z).first; };
    const auto biomeAt = [&](int x, int y, int z) { return generator_.biomeAt(x, y, z); };
    // ponytail: the ground's top block is guessed from what the far terrain knows of it (grass, sand, ...): podzol, moss and coarse dirt count as grass, and the
    // block over it as air (a plant under a tree's leaves is kept).
    const auto groundOf = [&](int x, int z, int surface) {
        const LodGround kind = groundAt(x, z).second;
        Ground g;
        g.solid = kind != LodGround::Water;
        g.airAbove = kind != LodGround::Snow;  // (a snow layer lies there)
        g.dirt = kind == LodGround::Grass || kind == LodGround::Mycelium;
        g.grass = kind == LodGround::Grass;
        g.sandy = kind == LodGround::Sand;
        g.dryGround = g.dirt || kind == LodGround::Terracotta;
        g.opaque = g.solid;
        for (const auto& [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
            const auto [h, k] = groundAt(x + dx, z + dz);
            g.waterBeside = g.waterBeside || (k == LodGround::Water && h >= surface);
            g.solidBeside = g.solidBeside || h > surface;
        }
        return g;
    };
    const auto floorDiv = [](int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); };
    std::vector<std::array<int, 2>> cactusColumns;
    for (int ncz = floorDiv(z0 - 8, 16); ncz <= floorDiv(z0 + size + 7, 16); ++ncz)
        for (int ncx = floorDiv(x0 - 8, 16); ncx <= floorDiv(x0 + size + 7, 16); ++ncx) {
            // ponytail: every chunk's patch count from its own middle, as the chunk itself counts them (a neighbour asks the generator at another spot: a patch near a
            // biome's edge may differ there)
            const worldgen::BiomeId midBiome = generator_.biomeAt(ncx * 16 + 4, height(ncx * 16 + 8, ncz * 16 + 8), ncz * 16 + 4);
            plantTries(ncx, ncz, midBiome, x0, z0, x0 + size, z0 + size, height, biomeAt, groundOf, cactusColumns, block);
        }
}

}  // namespace falcon
