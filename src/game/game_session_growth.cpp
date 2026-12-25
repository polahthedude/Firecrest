// GameSession: what grows from the game's own features: a sapling's tree (TreeGrower) and what bone meal does (BoneMealItem and the blocks'
// performBonemeal).
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_tags.hpp"
#include "falcon/world/world_pipeline.hpp"

#include <nlohmann/json.hpp>

#include <cmath>
#include <cstdio>
#include <fstream>

namespace falcon {
namespace {

// TreeGrower: the trees a sapling can become. The chance picks the second tree (or the mega tree's second); a "bees" tree when flowers are near.
struct Grower {
    const char* sapling;
    float secondaryChance;
    const char *mega, *secondaryMega, *tree, *secondaryTree, *flowers, *secondaryFlowers;
};
constexpr Grower kGrowers[] = {
    {"oak_sapling", 0.1f, nullptr, nullptr, "oak", "fancy_oak", "oak_bees_005", "fancy_oak_bees_005"},
    {"spruce_sapling", 0.5f, "mega_spruce", "mega_pine", "spruce", nullptr, nullptr, nullptr},
    {"mangrove_propagule", 0.85f, nullptr, nullptr, "mangrove", "tall_mangrove", nullptr, nullptr},
    {"azalea", 0.0f, nullptr, nullptr, "azalea_tree", nullptr, nullptr, nullptr},
    {"flowering_azalea", 0.0f, nullptr, nullptr, "azalea_tree", nullptr, nullptr, nullptr},
    {"birch_sapling", 0.0f, nullptr, nullptr, "birch", nullptr, "birch_bees_005", nullptr},
    {"jungle_sapling", 0.0f, "mega_jungle_tree", nullptr, "jungle_tree_no_vine", nullptr, nullptr, nullptr},
    {"acacia_sapling", 0.0f, nullptr, nullptr, "acacia", nullptr, nullptr, nullptr},
    {"cherry_sapling", 0.0f, nullptr, nullptr, "cherry", nullptr, "cherry_bees_005", nullptr},
    {"dark_oak_sapling", 0.0f, "dark_oak", nullptr, nullptr, nullptr, nullptr, nullptr},
    {"pale_oak_sapling", 0.0f, "pale_oak_bonemeal", nullptr, nullptr, nullptr, nullptr, nullptr},
};

std::string withNs(const char* name) { return std::string("minecraft:") + name; }

}  // namespace

// TreeGrower.growTree: a 2 x 2 of the sapling (looked for with this one in each corner) makes the mega tree, if the kind has one; else the
// tree of one sapling. The saplings are taken away first and come back if the tree does not fit.
bool GameSession::growTree(int x, int y, int z) {
    const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
    if (pipeline == nullptr) return false;
    const Level& level = renderer_.level();
    const Block sapling = level.block(x, y, z);
    const std::string& name = registry_->type(sapling).name;
    const Grower* g = nullptr;
    for (const Grower& candidate : kGrowers) {
        if (name == candidate.sapling) g = &candidate;
    }
    if (g == nullptr) return false;
    const auto unit = [this] { return randomFloat(); };
    const auto same = [&](int dx, int dz) { return registry_->state(level.block(x + dx, y, z + dz)).block == registry_->state(sapling).block; };
    std::vector<WorldPipeline::Placement> placements;
    std::vector<DecorationRegion::Write> before;
    const WorldPipeline::ChunkReader read = [this](int cx, int cz) -> const Chunk* { return renderer_.level().chunk({cx, cz}); };
    if (g->mega != nullptr) {
        for (int i = 0; i >= -1 && placements.empty(); --i) {
            for (int j = 0; j >= -1 && placements.empty(); --j) {
                if (!same(i, j) || !same(i + 1, j) || !same(i, j + 1) || !same(i + 1, j + 1)) continue;
                const char* tree = g->secondaryMega != nullptr && unit() < g->secondaryChance ? g->secondaryMega : g->mega;
                placements.push_back({withNs(tree), x + i, y, z + j});
                for (const auto& [dx, dz] : {std::pair{i, j}, {i + 1, j}, {i, j + 1}, {i + 1, j + 1}}) before.push_back({x + dx, y, z + dz, Block::Air});
            }
        }
    }
    if (placements.empty()) {
        // hasFlowers: a flower within two blocks across and one up or down.
        bool flowers = false;
        for (int dy = -1; dy <= 1 && !flowers && blockTags_; ++dy) {
            for (int dx = -2; dx <= 2 && !flowers; ++dx) {
                for (int dz = -2; dz <= 2 && !flowers; ++dz) flowers = blockTags_->contains("flowers", registry_->state(level.block(x + dx, y + dy, z + dz)).block);
            }
        }
        const char* tree = nullptr;
        if (unit() < g->secondaryChance) tree = flowers && g->secondaryFlowers != nullptr ? g->secondaryFlowers : g->secondaryTree;
        if (tree == nullptr) tree = flowers && g->flowers != nullptr ? g->flowers : g->tree;
        if (tree == nullptr) return false;  // (a dark oak or pale oak sapling alone grows nothing)
        placements.push_back({withNs(tree), x, y, z});
        before.push_back({x, y, z, Block::Air});
    }
    std::vector<DecorationRegion::Write> writes;
    if (pipeline->placeFeatures(x, z, placements, before, read, writes) == 0) return false;
    renderer_.beginBatch();
    for (const DecorationRegion::Write& w : writes) {
        if (renderer_.level().isLoaded(w.x, w.z)) (void)setBlock(w.x, w.y, w.z, w.block);
    }
    renderer_.endBatch();
    return true;
}

// The flower a grass block's bone meal can grow in a biome: the configured feature of the biome's first flower patch (flower_* placed
// feature), read from the game's data once per biome.
const std::string& GameSession::flowerFeatureOf(std::string_view biome) {
    const std::string key(biome);
    if (const auto it = flowerFeatures_.find(key); it != flowerFeatures_.end()) return it->second;
    std::string found;
    const std::filesystem::path worldgen = dataRoot_ / "data" / "minecraft" / "worldgen";
    std::string path = key.substr(key.find(':') == std::string::npos ? 0 : key.find(':') + 1);
    std::ifstream in(worldgen / "biome" / (path + ".json"));
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (doc.is_object() && doc.contains("features") && doc["features"].is_array()) {
        for (const nlohmann::json& step : doc["features"]) {
            for (const nlohmann::json& f : step.is_array() ? step : nlohmann::json::array({step})) {
                if (!found.empty() || !f.is_string()) continue;
                std::string placed = f.get<std::string>();
                placed = placed.substr(placed.find(':') == std::string::npos ? 0 : placed.find(':') + 1);
                if (placed.rfind("flower_", 0) != 0) continue;
                std::ifstream pin(worldgen / "placed_feature" / (placed + ".json"));
                const nlohmann::json p = nlohmann::json::parse(pin, nullptr, false);
                if (p.is_object() && p.contains("feature") && p["feature"].is_string()) found = p["feature"].get<std::string>();
            }
        }
    }
    return flowerFeatures_.emplace(key, found).first->second;
}

// SweetBerryBushBlock.useWithoutItem, CaveVines.use and PumpkinBlock.useItemOn: ripe berries come off by hand (1 or 2, one more from a full bush,
// which goes back to its second stage), glow berries too, and shears carve a pumpkin's face on the side clicked (the one toward the player from
// above or below) and get 4 seeds out of it. The numbers are those of the game's loot tables harvest/ and carve/.
bool GameSession::harvestBlock(int x, int y, int z, int face) {
    const Block b = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(b).name;
    const std::string held = inventory_.selectedItem().isEmpty() ? std::string() : inventory_.selectedItem().type().name;
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    const auto jitter = [this] { return static_cast<double>(randomFloat()) * 0.5 - 0.25; };
    const auto drop = [&](const char* item, int count) {
        const auto it = itemRegistry().find(item);
        if (!it) return;
        const double dx = jitter(), dy = jitter(), dz = jitter();
        const double vx = randomFloat() * 0.2 - 0.1, vz = randomFloat() * 0.2 - 0.1;
        itemEntities_.spawn(ItemStack(*it, count), at[0] + dx, at[1] + dy, at[2] + dz, vx, 0.2, vz, 10, randomFloat() * 6.2831855f);
    };
    if (name == "sweet_berry_bush") {
        const int age = std::atoi(std::string(registry_->get(b, "age")).c_str());
        if (age < 2 || (age != 3 && held == "bone_meal")) return false;
        drop("sweet_berries", 1 + static_cast<int>(rng_() % 2u) + (age == 3 ? 1 : 0));
        playWorldSound("block.sweet_berry_bush.pick_berries", SoundSource::Blocks, 1.0f, 0.8f + randomFloat() * 0.4f, &at);
        setBlock(x, y, z, registry_->with(b, "age", "1"));
        return true;
    }
    if ((name == "cave_vines" || name == "cave_vines_plant") && registry_->get(b, "berries") == "true") {
        drop("glow_berries", 1);
        playWorldSound("block.cave_vines.pick_berries", SoundSource::Blocks, 1.0f, 0.8f + randomFloat() * 0.4f, &at);
        setBlock(x, y, z, registry_->with(b, "berries", "false"));
        return true;
    }
    if (name == "pumpkin" && held == "shears") {
        static constexpr const char* kSides[6] = {"east", "west", "", "", "south", "north"};
        int side = face;
        if (side == 2 || side == 3) {  // (the top or the bottom: toward the player)
            const auto look = Look{player_.yaw, 0.0f}.forward();
            side = std::abs(look[0]) > std::abs(look[2]) ? (look[0] > 0.0 ? 1 : 0) : (look[2] > 0.0 ? 5 : 4);
        }
        const auto carved = registry_->find("carved_pumpkin");
        if (!carved) return false;
        const double fx = side == 0 ? 1.0 : side == 1 ? -1.0 : 0.0, fz = side == 4 ? 1.0 : side == 5 ? -1.0 : 0.0;
        const double vx = 0.05 * fx + randomFloat() * 0.02, vz = 0.05 * fz + randomFloat() * 0.02;
        if (const auto seeds = itemRegistry().find("pumpkin_seeds"))
            itemEntities_.spawn(ItemStack(*seeds, 4), at[0] + fx * 0.65, y + 0.1, at[2] + fz * 0.65, vx, 0.05, vz, 10, randomFloat() * 6.2831855f);
        playWorldSound("block.pumpkin.carve", SoundSource::Blocks, 1.0f, 1.0f, &at);
        setBlock(x, y, z, registry_->with(*carved, "facing", kSides[side]));
        if (!creative()) damageHeldTool(1);
        return true;
    }
    return false;
}

// BoneMealItem.useOn: a block that bone meal grows takes it (the item is used up whether or not the growing works this time).
bool GameSession::useBoneMeal(int x, int y, int z) {
    const Level& level = renderer_.level();
    const Block b = level.block(x, y, z);
    const std::string& name = registry_->type(b).name;
    const auto number = [&](const char* property) { return std::atoi(std::string(registry_->get(b, property)).c_str()); };
    const auto between = [this](int lo, int hi) { return lo + static_cast<int>(rng_() % static_cast<unsigned>(hi - lo + 1)); };
    bool used = false;
    if (name == "wheat" || name == "carrots" || name == "potatoes" || name == "beetroots") {  // CropBlock.growCrops: 2 to 5 stages (a beetroot a third of that)
        const int maxAge = name == "beetroots" ? 3 : 7;
        const int age = number("age");
        if (age < maxAge) {
            int grow = between(2, 5);
            if (name == "beetroots") grow /= 3;
            setBlock(x, y, z, registry_->with(b, "age", std::to_string(std::min(maxAge, age + grow))));
            used = true;
        }
    } else if (name == "torchflower_crop") {  // TorchflowerCropBlock: one stage, and then the flower
        const auto flower = registry_->find("torchflower");
        setBlock(x, y, z, number("age") == 0 || !flower ? registry_->with(b, "age", "1") : *flower);
        used = true;
    } else if (name == "pitcher_crop") {  // PitcherCropBlock: one stage, whichever half was clicked
        used = physics_ && physics_->growPitcher(x, registry_->get(b, "half") == "upper" ? y - 1 : y, z);
    } else if ((name.size() > 8 && name.compare(name.size() - 8, 8, "_sapling") == 0 && name != "bamboo_sapling") || (name == "mangrove_propagule" && registry_->get(b, "hanging") == "false") ||
               name == "azalea" || name == "flowering_azalea") {
        // SaplingBlock: 45 % of the time the next stage (the second is the tree); azalea: 45 % its tree
        used = true;
        if (randomFloat() < 0.45f) {
            const bool staged = !registry_->get(b, "stage").empty();
            if (staged && number("stage") == 0) setBlock(x, y, z, registry_->with(b, "stage", "1"));
            else (void)growTree(x, y, z);
        }
    } else if (name == "pumpkin_stem" || name == "melon_stem") {  // StemBlock: 2 to 5 stages
        const int age = number("age");
        if (age < 7) {
            setBlock(x, y, z, registry_->with(b, "age", std::to_string(std::min(7, age + between(2, 5)))));
            used = true;
        }
    } else if (name == "sweet_berry_bush" || name == "cocoa") {  // a stage on
        const int age = number("age"), maxAge = name == "cocoa" ? 2 : 3;
        if (age < maxAge) {
            setBlock(x, y, z, registry_->with(b, "age", std::to_string(age + 1)));
            used = true;
        }
    } else if ((name == "cave_vines" || name == "cave_vines_plant") && registry_->get(b, "berries") == "false") {  // CaveVines: berries
        setBlock(x, y, z, registry_->with(b, "berries", "true"));
        used = true;
    } else if (name == "brown_mushroom" || name == "red_mushroom" || name == "crimson_fungus" || name == "warped_fungus" || name == "moss_block" ||
               name == "pale_moss_block" || name == "crimson_nylium" || name == "warped_nylium") {
        // MushroomBlock / FungusBlock (40 %: the huge one), MossBlock and NyliumBlock (their patch on top): the game's features
        const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
        const bool onTop = name.find("moss") != std::string::npos || name.find("nylium") != std::string::npos;
        if (onTop && !registry_->isAir(level.block(x, y + 1, z))) return false;
        used = true;
        const char* feature = name == "brown_mushroom" ? "huge_brown_mushroom" : name == "red_mushroom" ? "huge_red_mushroom" : name == "crimson_fungus" ? "crimson_fungus_planted"
                            : name == "warped_fungus" ? "warped_fungus_planted" : name == "moss_block" ? "moss_patch_bonemeal" : name == "pale_moss_block" ? "pale_moss_patch_bonemeal"
                                                                                                                                   : "nylium_bonemeal";
        if (pipeline != nullptr && (onTop || randomFloat() < 0.4f)) {
            std::vector<DecorationRegion::Write> writes, before;
            if (!onTop) before.push_back({x, y, z, Block::Air});
            const WorldPipeline::ChunkReader read = [this](int cx, int cz) -> const Chunk* { return renderer_.level().chunk({cx, cz}); };
            if (pipeline->placeFeatures(x, z, {{std::string("minecraft:") + feature, x, onTop ? y + 1 : y, z}}, before, read, writes) > 0) {
                renderer_.beginBatch();
                for (const DecorationRegion::Write& w : writes) {
                    if (renderer_.level().isLoaded(w.x, w.z)) (void)setBlock(w.x, w.y, w.z, w.block);
                }
                renderer_.endBatch();
            }
        }
    } else if (name == "sea_pickle" && blockTags_ && blockTags_->contains("coral_blocks", registry_->state(level.block(x, y - 1, z)).block)) {
        // SeaPickleBlock.performBonemeal: more of them on the coral round it (a diamond five across), and this one full
        used = true;
        for (int dx = -2; dx <= 2; ++dx) {
            const int span = 2 - std::abs(dx);
            for (int dz = -span; dz <= span; ++dz) {
                for (int dy = -1; dy <= 0; ++dy) {
                    if ((dx == 0 && dz == 0 && dy == 0) || between(0, 5) != 0) continue;
                    if (registry_->type(level.block(x + dx, y + dy, z + dz)).name != "water") continue;
                    if (!blockTags_->contains("coral_blocks", registry_->state(level.block(x + dx, y + dy - 1, z + dz)).block)) continue;
                    const int pickles = between(1, 4);
                    setBlock(x + dx, y + dy, z + dz, registry_->with(b, "pickles", std::to_string(pickles)));
                }
            }
        }
        setBlock(x, y, z, registry_->with(b, "pickles", "4"));
    } else if (name == "seagrass" && registry_->type(level.block(x, y + 1, z)).name == "water") {  // SeagrassBlock.performBonemeal: tall seagrass
        used = true;
        if (const auto tall = registry_->find("tall_seagrass")) {
            setBlock(x, y, z, registry_->with(*tall, "half", "lower"));
            setBlock(x, y + 1, z, registry_->with(*tall, "half", "upper"));
        }
    } else if (name.rfind("weeping_vines", 0) == 0 || name.rfind("twisting_vines", 0) == 0 || name.rfind("kelp", 0) == 0) {
        // GrowingPlantHeadBlock.performBonemeal: from the head (found along the plant), kelp one block into water, nether vines one and then
        // more while a draw stays under 0.826 (NetherVines.getBlocksToGrowWhenBonemealed), each new head a stage older.
        const std::string family = name.rfind("weeping_vines", 0) == 0 ? "weeping_vines" : name.rfind("twisting_vines", 0) == 0 ? "twisting_vines" : "kelp";
        const int dir = family == "weeping_vines" ? -1 : 1;
        int hy = y;
        while (registry_->type(level.block(x, hy + dir, z)).name.rfind(family, 0) == 0 && std::abs(hy - y) < 512) hy += dir;
        const Block head = level.block(x, hy, z);
        int grow = 1;
        if (family != "kelp") {
            while (std::uniform_real_distribution<double>(0.0, 1.0)(rng_) < 0.826) ++grow;
        }
        const auto headType = registry_->find(family), plantType = registry_->find(family + "_plant");
        int age = std::atoi(std::string(registry_->get(head, "age")).c_str());
        for (int i = 0; i < grow && headType && plantType; ++i) {
            const int ny = hy + dir;
            const Block next = level.block(x, ny, z);
            const bool room = family == "kelp" ? registry_->type(next).name == "water" && registry_->get(next, "level") == "0" : registry_->isAir(next);
            if (!room || age >= 25) break;
            used = true;
            setBlock(x, hy, z, *plantType);
            age = std::min(25, age + 1);
            setBlock(x, ny, z, registry_->with(*headType, "age", std::to_string(age)));
            hy = ny;
        }
    } else if (name == "short_grass" || name == "fern") {  // TallGrassBlock: the two-block-high kind, if there is room
        const Block above = level.block(x, y + 1, z);
        if (registry_->isAir(above)) {
            used = true;
            const auto tall = registry_->find(name == "fern" ? "large_fern" : "tall_grass");
            if (tall) {
                setBlock(x, y, z, registry_->with(*tall, "half", "lower"));
                setBlock(x, y + 1, z, registry_->with(*tall, "half", "upper"));
            }
        }
    } else if (name == "grass_block" && registry_->isAir(level.block(x, y + 1, z))) {
        // GrassBlock.performBonemeal: 128 walks out from the block above; where one ends in air, grass (a flower one time in eight, the biome's own)
        used = true;
        const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
        const int grassBlock = registry_->state(b).block;
        std::vector<WorldPipeline::Placement> placements;
        for (int i = 0; i < 128; ++i) {
            int px = x, py = y + 1, pz = z;
            bool ok = true;
            for (int j = 0; j < i / 16; ++j) {
                px += between(0, 2) - 1;
                const int a = between(0, 2) - 1;
                const int c = between(0, 2);
                py += a * c / 2;
                pz += between(0, 2) - 1;
                if (registry_->state(level.block(px, py - 1, pz)).block != grassBlock || registry_->state(level.block(px, py, pz)).has(kStateFullCollision)) {
                    ok = false;
                    break;
                }
            }
            if (!ok) continue;
            const Block here = level.block(px, py, pz);
            if (registry_->type(here).name == "short_grass" && between(0, 9) == 0) {
                if (const auto tall = registry_->find("tall_grass"); tall && registry_->isAir(level.block(px, py + 1, pz))) {
                    setBlock(px, py, pz, registry_->with(*tall, "half", "lower"));
                    setBlock(px, py + 1, pz, registry_->with(*tall, "half", "upper"));
                }
            }
            if (!registry_->isAir(here)) continue;
            std::string feature = "minecraft:grass";
            if (between(0, 7) == 0) {
                const WorldPipeline* p = pipeline;
                const auto* generator = activeGenerator();
                if (p == nullptr || generator == nullptr) continue;
                feature = flowerFeatureOf(biomeNameAt(px, py, pz));
                if (feature.empty()) continue;
            }
            placements.push_back({feature, px, py, pz});
        }
        if (pipeline != nullptr && !placements.empty()) {
            std::vector<DecorationRegion::Write> writes;
            const WorldPipeline::ChunkReader read = [this](int cx, int cz) -> const Chunk* { return renderer_.level().chunk({cx, cz}); };
            if (pipeline->placeFeatures(x, z, placements, {}, read, writes) > 0) {
                renderer_.beginBatch();
                for (const DecorationRegion::Write& w : writes) {
                    if (renderer_.level().isLoaded(w.x, w.z)) (void)setBlock(w.x, w.y, w.z, w.block);
                }
                renderer_.endBatch();
            }
        }
    }
    if (used) {
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound("item.bone_meal.use", SoundSource::Blocks, 1.0f, 1.0f, &where);
        // BoneMealItem.addGrowthParticles: green sparks over the block, or on the tops around it for grass that spreads (three times as many)
        const bool spread = registry_->type(renderer_.level().block(x, y, z)).name == "grass_block";
        for (int i = 0; i < (spread ? 45 : 15); ++i) {
            const double px = spread ? x + 0.5 + (randomFloat() * 2.0 - 1.0) * 3.0 : x + randomFloat(), pz = spread ? z + 0.5 + (randomFloat() * 2.0 - 1.0) * 3.0 : z + randomFloat();
            particles_.spawn("happy_villager", px, spread ? y + 1.1 + randomFloat() * 0.3 : y + randomFloat(), pz, 0.0, 0.0, 0.0);
        }
    }
    return used;
}

// (128 walks out from the cell, each a step longer every sixteen; where one ends in still water with something to stand on, a plant.)
bool GameSession::growWaterPlants(int x, int y, int z, int face) {
    const Level& level = renderer_.level();
    const auto source = [&](int px, int py, int pz) {
        const Block b = level.block(px, py, pz);
        return registry_->type(b).name == "water" && registry_->get(b, "level") == "0";
    };
    const auto seagrass = registry_->find("seagrass"), tall = registry_->find("tall_seagrass");
    if (!source(x, y, z) || !support_ || !blockTags_ || !seagrass) return false;
    const auto between = [this](int lo, int hi) { return lo + static_cast<int>(rng_() % static_cast<unsigned>(hi - lo + 1)); };
    std::vector<Block> plants, walls;  // #underwater_bonemeals and #wall_corals
    const auto* generator = activeGenerator();
    static constexpr const char* kFacing[6] = {"east", "west", "", "", "south", "north"};
    static constexpr int kBack[6][2] = {{-1, 0}, {1, 0}, {0, 0}, {0, 0}, {0, -1}, {0, 1}};
    for (int i = 0; i < 128; ++i) {
        int px = x, py = y, pz = z;
        bool open = true;
        for (int j = 0; j < i / 16 && open; ++j) {
            px += between(0, 2) - 1;
            const int a = between(0, 2) - 1;
            const int c = between(0, 2);
            py += a * c / 2;
            pz += between(0, 2) - 1;
            open = !registry_->state(level.block(px, py, pz)).has(kStateFullCollision);
        }
        if (!open) continue;
        Block grow = *seagrass;
        bool onWall = false;
        if (generator != nullptr && biomeNameAt(px, py, pz) == "minecraft:warm_ocean") {  // (#produces_corals_from_bonemeal)
            if (plants.empty()) {
                const auto& blocks = registry_->blocks();
                for (std::size_t k = 0; k < blocks.size(); ++k) {
                    if (!blockTags_->contains("underwater_bonemeals", k)) continue;
                    const auto plant = registry_->find(blocks[k].name);
                    if (!plant) continue;
                    plants.push_back(*plant);
                    if (blockTags_->contains("wall_corals", k)) walls.push_back(*plant);
                }
            }
            if (i == 0 && face != 2 && face != 3 && !walls.empty()) grow = walls[rng_() % walls.size()];
            else if (between(0, 3) == 0 && !plants.empty()) grow = plants[rng_() % plants.size()];
            onWall = blockTags_->contains("wall_corals", registry_->state(grow).block);
        }
        bool stands = false;
        if (onWall) {
            static constexpr int kSides[4] = {0, 1, 4, 5};
            for (int d = 0; d < 5 && !stands; ++d) {
                const int side = d == 0 && i == 0 && face != 2 && face != 3 ? face : kSides[rng_() % 4u];
                grow = registry_->with(grow, "facing", kFacing[side]);
                stands = support_->sturdy(level.block(px + kBack[side][0], py, pz + kBack[side][1]), side);
            }
        } else {
            const Block under = level.block(px, py - 1, pz);
            stands = support_->sturdy(under, 2) && (grow != *seagrass || registry_->type(under).name != "magma_block");
        }
        if (!stands) continue;
        if (source(px, py, pz)) {
            setBlock(px, py, pz, grow);
        } else if (tall && level.block(px, py, pz) == *seagrass && source(px, py + 1, pz) && between(0, 9) == 0) {
            setBlock(px, py, pz, registry_->with(*tall, "half", "lower"));
            setBlock(px, py + 1, pz, registry_->with(*tall, "half", "upper"));
        }
    }
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("item.bone_meal.use", SoundSource::Blocks, 1.0f, 1.0f, &where);
    for (int i = 0; i < 15; ++i) {
        const double px = x + randomFloat(), py = y + randomFloat(), pz = z + randomFloat();
        particles_.spawn("happy_villager", px, py, pz, 0.0, 0.0, 0.0);
    }
    return true;
}

std::optional<nlohmann::json> GameSession::dataFileSoon(const std::string& file) {
    const auto read = [path = dataRoot_ / "data" / "minecraft" / file] {
        std::ifstream in(path);
        return nlohmann::json::parse(in, nullptr, false);
    };
#ifdef __3DS__
    std::future<nlohmann::json>& coming = filesComing_[file];
    if (!coming.valid()) coming = std::async(std::launch::async, read);
    if (coming.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return std::nullopt;
    nlohmann::json doc = coming.get();
    filesComing_.erase(file);
    return doc;
#else
    return read();
#endif
}

// A biome's natural spawns (attributes "minecraft:gameplay/natural_mob_spawns" of its file): per category, the species, weights and group sizes.
const std::vector<MobSpawnChoice>* GameSession::biomeSpawns(const char* category, int x, int y, int z) {
    static const std::vector<MobSpawnChoice> none;
    if (biomes() == nullptr) return nullptr;
    // NaturalSpawner.mobsAt: a structure's spawn_overrides for the category take the biome's place where they apply (its "full" box, or
    // its pieces' boxes for "piece"): a monument's guardians, a fortress's blazes and wither skeletons, a witch hut's witches, an
    // outpost's pillagers, and none at all in a trial chamber.
    if (const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get()) {
        const auto in = pipeline->structuresSoonAt(x, y, z);
        if (!in) return nullptr;  // (not known yet: nothing spawns there this time)
        for (const auto& [name, inPiece] : *in) {
            auto found = structureSpawns_.find(name);
            if (found == structureSpawns_.end()) {
                std::map<std::string, std::pair<bool, std::vector<MobSpawnChoice>>> overrides;
                const std::string path = name.substr(name.find(':') == std::string::npos ? 0 : name.find(':') + 1);
                const std::optional<nlohmann::json> file = dataFileSoon("worldgen/structure/" + path + ".json");
                if (!file) return &none;  // (nothing spawns there this time)
                const nlohmann::json& doc = *file;
                if (doc.is_object() && doc.contains("spawn_overrides") && doc["spawn_overrides"].is_object()) {
                    for (const auto& [cat, o] : doc["spawn_overrides"].items()) {
                        std::vector<MobSpawnChoice> list;
                        if (o.contains("spawns") && o["spawns"].is_array()) {
                            for (const nlohmann::json& e : o["spawns"]) {
                                std::string id = e.value("type", std::string());
                                if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
                                int lo = e.value("minCount", 1), hi = e.value("maxCount", lo);
                                if (e.contains("count")) {
                                    if (e["count"].is_number()) lo = hi = e["count"].get<int>();
                                    else if (e["count"].is_object()) lo = e["count"].value("min_inclusive", 1), hi = e["count"].value("max_inclusive", lo);
                                }
                                list.push_back({id, e.value("weight", 1), lo, std::max(lo, hi)});
                            }
                        }
                        overrides[cat] = {o.value("bounding_box", std::string("piece")) == "full", std::move(list)};
                    }
                }
                found = structureSpawns_.emplace(name, std::move(overrides)).first;
            }
            const auto cat = found->second.find(category);
            if (cat == found->second.end() || (!cat->second.first && !inPiece)) continue;
            return &cat->second.second;
        }
    }
    const std::string biome(biomeNameAt(x, y, z));
    auto it = biomeSpawns_.find(biome);
    if (it == biomeSpawns_.end()) {
        std::map<std::string, std::vector<MobSpawnChoice>> table;
        const std::string path = biome.substr(biome.find(':') == std::string::npos ? 0 : biome.find(':') + 1);
        const std::optional<nlohmann::json> file = dataFileSoon("worldgen/biome/" + path + ".json");
        if (!file) return &none;
        const nlohmann::json& doc = *file;
        const auto strip = [](std::string n) { return n.rfind("minecraft:", 0) == 0 ? n.substr(10) : n; };
        if (doc.is_object() && doc.contains("attributes") && doc["attributes"].contains("minecraft:gameplay/natural_mob_spawns")) {
            const nlohmann::json& spawns = doc["attributes"]["minecraft:gameplay/natural_mob_spawns"];
            const nlohmann::json& byCategory = spawns.contains("argument") ? spawns["argument"]["spawns_by_category"] : spawns["spawns_by_category"];
            if (byCategory.is_object()) {
                for (const auto& [name, list] : byCategory.items()) {
                    std::vector<MobSpawnChoice>& out = table[name];
                    for (const nlohmann::json& e : list) {
                        MobSpawnChoice c;
                        c.id = strip(e.value("type", std::string()));
                        c.weight = e.value("weight", 1);
                        const nlohmann::json& count = e.contains("count") ? e["count"] : nlohmann::json(1);
                        if (count.is_number()) c.minCount = c.maxCount = count.get<int>();
                        else if (count.is_object()) c.minCount = count.value("min_inclusive", 1), c.maxCount = count.value("max_inclusive", 1);
                        out.push_back(std::move(c));
                    }
                }
            }
        }
        it = biomeSpawns_.emplace(biome, std::move(table)).first;
    }
    const auto found = it->second.find(category);
    return found == it->second.end() ? &none : &found->second;
}

// An environment attribute where the player is (26.x keeps these in the dimension type and the biome files): the biome's value in place of
// the dimension's. Null when neither has it. Read once per file and kept.
const nlohmann::json& GameSession::placeAttribute(const char* name) {
    const auto attribute = [&](const std::string& key, const std::filesystem::path& file) -> const nlohmann::json& {
        auto it = musicAttributes_.find(key);
        if (it == musicAttributes_.end()) {
            std::ifstream in(file);
            it = musicAttributes_.emplace(key, nlohmann::json::parse(in, nullptr, false)).first;
        }
        static const nlohmann::json none;
        const nlohmann::json& doc = it->second;
        if (!doc.is_object() || !doc.contains("attributes") || !doc["attributes"].contains(name)) return none;
        return doc["attributes"][name];
    };
    const std::filesystem::path data = dataRoot_ / "data" / "minecraft";
    const int in = skyDimension();
    const char* dimension = in == 1 ? "the_nether" : in == 2 ? "the_end" : "overworld";
    if (biomes() != nullptr && in != 2) {
        const std::array<int, 4> here{static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())), static_cast<int>(std::floor(player_.z)), in};
        if (here != biomeHereAt_) biomeHereAt_ = here, biomeHere_ = std::string(biomeNameAt(here[0], here[1], here[2]));
        const std::string& biome = biomeHere_;
        const std::string path = biome.substr(biome.find(':') == std::string::npos ? 0 : biome.find(':') + 1);
        const nlohmann::json& own = attribute("biome:" + biome, data / "worldgen" / "biome" / (path + ".json"));
        if (!own.is_null()) return own;
    }
    return attribute(std::string("dimension:") + dimension, data / "dimension_type" / (std::string(dimension) + ".json"));
}

GameSession::BackgroundMusic GameSession::backgroundMusic() {
    const nlohmann::json* music = &placeAttribute("minecraft:audio/background_music");
    BackgroundMusic out;
    if (!music->is_object()) return out;
    // BackgroundMusic.select: underwater, then creative, then the default
    const char* pick = "default";
    if (player_.isUnderWater() && music->contains("underwater")) pick = "underwater";
    else if (info_.gameType == 1 && music->contains("creative")) pick = "creative";
    if (!music->contains(pick)) return out;
    const nlohmann::json& m = (*music)[pick];
    std::string sound = m.value("sound", std::string());
    if (sound.rfind("minecraft:", 0) == 0) sound.erase(0, 10);
    out.sound = sound;
    out.minDelay = m.value("min_delay", 12000);
    out.maxDelay = m.value("max_delay", 24000);
    out.replaceCurrent = m.value("replace_current_music", false);
    return out;
}

// AmbientSoundHandlers (minecraft:audio/ambient_sounds): the additions now and then (a chance a tick), and the mood: dark places near the
// player build it up over minutes (tick_delay) until its sound plays from one of them (the cave noises).
void GameSession::tickAmbience() {
    const nlohmann::json& a = placeAttribute("minecraft:audio/ambient_sounds");
    // LocalPlayer.updateIsUnderwater and UnderwaterAmbientSoundHandler: going under plays the enter sound and starts the underwater loop,
    // coming up the exit sound; under water now and then one of its additions (1 %, rare 0.1 %, ultra rare 0.01 % a tick).
    const bool under = player_.isUnderWater();
    if (under != wasUnderwaterAmbience_) {
        playWorldSound(under ? "ambient.underwater.enter" : "ambient.underwater.exit", SoundSource::Ambient, 1.0f, 1.0f);
        wasUnderwaterAmbience_ = under;
    }
    if (under && --underwaterAdditionDelay_ <= 0) {
        const float f = randomFloat();
        const char* sub = f < 1.0e-4f ? "ambient.underwater.loop.additions.ultra_rare" : f < 0.001f ? "ambient.underwater.loop.additions.rare" : f < 0.01f ? "ambient.underwater.loop.additions" : nullptr;
        if (sub != nullptr) {
            underwaterAdditionDelay_ = 0;
            playWorldSound(sub, SoundSource::Ambient, 1.0f, 1.0f);
        }
    }
    std::vector<std::string> loops;
    if (a.is_object() && a.contains("loop") && a["loop"].is_string()) loops.push_back(a["loop"].get<std::string>());
    if (under) loops.push_back("ambient.underwater.loop");
    tickAmbientLoop(loops);
    tickMovingLoops();
    // Biome.getAmbientParticle: the ash and spores of the Nether's air; and how dark it is at the eyes, for the vignette.
    if (gameTime_ % 20 == 0) {
        const nlohmann::json& air = placeAttribute("minecraft:visual/ambient_particles");
        const nlohmann::json& list = air.is_object() && air.contains("argument") ? air["argument"] : air;
        std::string kind;
        double chance = 0.0;
        if (list.is_array() && !list.empty() && list[0].contains("particle")) {
            kind = list[0]["particle"].value("type", std::string());
            if (kind.rfind("minecraft:", 0) == 0) kind.erase(0, 10);
            chance = list[0].value("probability", 0.0);
        }
        particles_.setAir(kind, chance);
    }
    {
        int sky = 15, block = 0;
        renderer_.lightAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())), static_cast<int>(std::floor(player_.z)), sky, block);
        const float dark = (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
        particles_.setSkyDark(dark);
        const float f = std::max(static_cast<float>(block), dimension_ == 0 ? static_cast<float>(sky) - dark : 0.0f) / 15.0f;
        const float ambient = dimension_ == 1 ? 0.1f : dimension_ == 2 ? 0.25f : 0.0f;  // (the dimension types' ambient_light)
        vignette_ += ((1.0f - ambient) * std::clamp(1.0f - f / (4.0f - 3.0f * f), 0.0f, 1.0f) - vignette_) * 0.01f;
    }
    if (!a.is_object()) return;
    const auto strip = [](std::string n) { return n.rfind("minecraft:", 0) == 0 ? n.substr(10) : n; };
    const std::array<double, 3> eye = {player_.x, player_.eyeY(), player_.z};
    if (a.contains("additions") && a["additions"].is_object()) {
        const nlohmann::json& add = a["additions"];
        if (randomFloat() < add.value("tick_chance", 0.0f)) playWorldSound(strip(add.value("sound", std::string())), SoundSource::Ambient, 1.0f, 1.0f, &eye);
    }
    if (!a.contains("mood") || !a["mood"].is_object()) return;
    const nlohmann::json& mood = a["mood"];
    const int extent = mood.value("block_search_extent", 8), delay = std::max(1, mood.value("tick_delay", 6000));
    const int span = extent * 2 + 1;
    const int px = static_cast<int>(std::floor(eye[0])) + static_cast<int>(rng_() % static_cast<unsigned>(span)) - extent;
    const int py = static_cast<int>(std::floor(eye[1])) + static_cast<int>(rng_() % static_cast<unsigned>(span)) - extent;
    const int pz = static_cast<int>(std::floor(eye[2])) + static_cast<int>(rng_() % static_cast<unsigned>(span)) - extent;
    int sky = 0, block = 0;
    renderer_.lightAt(px, py, pz, sky, block);
    if (sky > 0) moodiness_ -= static_cast<float>(sky) / 15.0f * 0.001f;
    else moodiness_ -= static_cast<float>(block - 1) / static_cast<float>(delay);
    if (moodiness_ >= 1.0f) {
        const double dx = px + 0.5 - eye[0], dy = py + 0.5 - eye[1], dz = pz + 0.5 - eye[2];
        const double len = std::max(1.0e-6, std::sqrt(dx * dx + dy * dy + dz * dz));
        const double offset = mood.value("offset", 2.0);
        const std::array<double, 3> at = {eye[0] + dx / len * offset, eye[1] + dy / len * offset, eye[2] + dz / len * offset};
        playWorldSound(strip(mood.value("sound", std::string())), SoundSource::Ambient, 1.0f, 1.0f, &at);
        moodiness_ = 0.0f;
    } else {
        moodiness_ = std::clamp(moodiness_, 0.0f, 1.0f);
    }
}

// BiomeAmbientSoundsHandler: the place's ambience loop (the Nether biomes' have them) plays round the player, fading in over two seconds, and the
// one of the place left fades out as the new one comes in. The loops are "stream" sounds, decoded as they play (a few hundred KB each).
void GameSession::tickAmbientLoop(std::vector<std::string> loops) {
    for (std::string& loop : loops) {
        if (loop.rfind("minecraft:", 0) == 0) loop.erase(0, 10);
    }
    for (AmbientLoop& l : ambientLoops_) {
        const bool wanted = std::find(loops.begin(), loops.end(), l.event) != loops.end();
        l.fade = std::clamp(l.fade + (wanted ? 1 : -1), 0, 40);  // (LoopSoundInstance: fadeDirection, 40 ticks)
        services_.sounds.setVolume(l.voice, static_cast<float>(l.fade) / 40.0f, SoundSource::Ambient);
    }
    std::erase_if(ambientLoops_, [this](const AmbientLoop& l) {
        if (l.fade > 0 && services_.sounds.active(l.voice)) return false;
        services_.sounds.stop(l.voice);
        return true;
    });
    for (const std::string& loop : loops) {
        if (std::any_of(ambientLoops_.begin(), ambientLoops_.end(), [&](const AmbientLoop& l) { return l.event == loop; })) continue;
        const std::uint64_t voice = services_.sounds.play(loop, SoundSource::Ambient, 1.0f / 40.0f, 1.0f, true);
        if (voice != 0) ambientLoops_.push_back({loop, voice, 1});
    }
}

void GameSession::tickMovingLoops() {
    for (MovingLoop& l : movingLoops_) l.wanted = false;
    const auto want = [&](int id, const char* event, SoundSource source, float volume, float pitch, float pan) {
        auto it = std::find_if(movingLoops_.begin(), movingLoops_.end(), [&](const MovingLoop& l) { return l.id == id && std::string_view(l.event) == event; });
        if (it == movingLoops_.end()) movingLoops_.push_back({id, event, source}), it = movingLoops_.end() - 1;
        it->volume = volume, it->pitch = pitch, it->pan = pan, it->wanted = true;
    };
    glideTicks_ = player_.isFallFlying() ? glideTicks_ + 1 : 0;
    if (glideTicks_ > 20) {  // (a second of silence, then in over another)
        const double speed = player_.vx * player_.vx + player_.vy * player_.vy + player_.vz * player_.vz;
        const float v = std::clamp(static_cast<float>(speed) / 4.0f, 0.0f, 1.0f) * std::min(1.0f, static_cast<float>(glideTicks_ - 20) / 20.0f);
        want(-1, "item.elytra.flying", SoundSource::Players, v * 0.6f, v > 0.8f ? 1.0f + (v - 0.8f) : 1.0f, 0.0f);  // (0.6: the sound's own volume, sounds.json)
    }
    if (mobSim_ && !remote_) {
        // ponytail: the four nearest carts (two under FALCON_LOW_MEM, whose mixer is short of time), not all in earshot
        static const std::size_t most = std::getenv("FALCON_LOW_MEM") != nullptr ? 2 : 4;
        std::vector<std::pair<double, const Mob*>> carts;
        for (const Mob& m : mobSim_->mobs()) {
            if (const std::string_view k = m.species->id; m.id == mount_ && (k == "happy_ghast" || k == "nautilus" || k == "zombie_nautilus")) {  // RidingEntitySoundInstance: louder the faster it goes
                const char* const event = k == "happy_ghast" ? "entity.happy_ghast.riding" : k == "nautilus" ? "entity.nautilus.riding" : "entity.zombie_nautilus.riding";
                const double pace = std::sqrt((m.x - m.xo) * (m.x - m.xo) + (m.y - m.yo) * (m.y - m.yo) + (m.z - m.zo) * (m.z - m.zo));
                want(-3, event, SoundSource::Neutral, pace < 0.01 || (k != "happy_ghast" && !m.inWater) ? 0.0f : std::min(1.0f, static_cast<float>(pace) * 5.0f), 1.0f, 0.0f);
            }
            if ((m.species->traits & kMobCart) == 0 || m.dead()) continue;
            const double speed = std::hypot(m.x - m.xo, m.z - m.zo);
            if (m.id == mount_) {
                if (speed >= 0.01) want(-2, player_.isUnderWater() ? "entity.minecart.inside.underwater" : "entity.minecart.inside", SoundSource::Neutral, std::min(0.75f, static_cast<float>(speed) * 0.75f), 1.0f, 0.0f);
            }
            const double away = std::sqrt((m.x - player_.x) * (m.x - player_.x) + (m.y - player_.eyeY()) * (m.y - player_.eyeY()) + (m.z - player_.z) * (m.z - player_.z));
            if (away < 16.0 && speed >= 0.01) carts.push_back({away, &m});
        }
        std::sort(carts.begin(), carts.end());
        if (carts.size() > most) carts.resize(most);
        for (const auto& [away, m] : carts) {  // MinecartSoundInstance: louder with the speed, its pitch creeping up as it runs
            const auto had = std::find_if(movingLoops_.begin(), movingLoops_.end(), [&, id = m->id](const MovingLoop& l) { return l.id == id; });
            const float pitch = std::min(1.0f, had != movingLoops_.end() ? had->pitch + 0.0025f : 0.0025f), speed = static_cast<float>(std::min(0.5, std::hypot(m->x - m->xo, m->z - m->zo)));
            want(m->id, "entity.minecart.riding", SoundSource::Neutral, speed * 0.7f * static_cast<float>(1.0 - std::max(0.0, away - 1.0) / 15.0), pitch, panTo(m->x, m->z));
        }
    }
    std::erase_if(movingLoops_, [&](const MovingLoop& l) {
        if (!l.wanted) services_.sounds.stop(l.voice);
        return !l.wanted;
    });
    for (MovingLoop& l : movingLoops_) {
        const float heard = std::clamp(l.pitch, 0.5f, 2.0f);  // (SoundEngine.calculatePitch)
        if (l.voice == 0 || !services_.sounds.active(l.voice)) l.voice = l.volume > 0.001f ? services_.sounds.play(l.event, l.source, l.volume, heard, true) : 0;
        services_.sounds.setVolume(l.voice, l.volume, l.source);
        services_.sounds.setPitch(l.voice, heard);
        services_.sounds.setPan(l.voice, l.pan);
    }
}

}  // namespace falcon
