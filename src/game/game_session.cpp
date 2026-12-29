#include "falcon/assets/data_packs.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/pack_icons.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/render/keyframe_animation.hpp"
#include "falcon/util/replace_file.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/game_export.hpp"
#include "falcon/world/hanging.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/world/new_world.hpp"
#include "falcon/util/frame_parts.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/platform/sampling_profiler.hpp"
#include "falcon/util/slow_part.hpp"
#include "falcon/assets/file_bundle.hpp"
#include "falcon/assets/zip_archive.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/underground.hpp"

#include <limits>
#include <algorithm>
#include <fstream>
#include <set>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <numeric>
#include <stdexcept>
#include <thread>

#include <GLFW/glfw3.h>

namespace falcon {
namespace {

// The block registry, read from the game's data on first use and then shared by every world this run opens.
// (a world opening and the pictures made for a set of resource packs (pack_icons.hpp) read these, each on a thread of its own)
std::mutex gRegistryMutex;

std::shared_ptr<const BlockRegistry> loadRegistry(const ScreenServices& services, const ResourceManager& resources) {
    const std::lock_guard<std::mutex> lock(gRegistryMutex);
    std::shared_ptr<const BlockRegistry> registry = currentBlockRegistry();
    if (!registry || !registry->isFromGameData()) {
        std::string error;
        // The data sits next to the assets: <game>/assets and <game>/data, registries.json, ...
        registry = BlockRegistry::loadFromGameData(resources.dataRoot(), services.gameDir / "falcon_cache", error);
        if (!registry) throw std::runtime_error(error);
        installBlockRegistry(registry);
    }
    // The collision shapes of the same blocks, installed beside the registry. Without them only full cubes collide.
    if (!hasCollisionShapesFromGameData()) {
        std::string error;
        auto shapes = CollisionShapes::loadFromGameData(resources.dataRoot(), services.gameDir / "falcon_cache", *registry, error);
        if (shapes) {
            installCollisionShapes(std::move(shapes));
        } else {
            falcon::log::line("collision shapes: %s (only full blocks will collide)\n", error.c_str());
        }
    }
    // The outline shapes: what the cursor can hit (a torch is a small post, not a block) and the lines drawn round it.
    if (!hasBlockOutlinesFromGameData()) {
        std::string error;
        auto outlines = BlockOutlines::loadFromGameData(resources.dataRoot(), services.gameDir / "falcon_cache", *registry, error);
        if (outlines) {
            installBlockOutlines(std::move(outlines));
        } else {
            falcon::log::line("block outlines: %s (every block will be aimed at as a full cube)\n", error.c_str());
        }
    }
    return registry;
}

std::atomic<std::uint64_t> gRecipePacks{0};  // datapacks::revision() the recipes were read at

// Recipes and enchantments on a thread of their own; read again when the packs in use change.
void loadRecipes(const std::shared_ptr<const ItemRegistry>& items, const std::filesystem::path& dataDir, const std::filesystem::path& cache) {
    gRecipePacks = datapacks::revision();
    std::thread([items, dataDir, cache, revision = gRecipePacks.load()] {
        static std::mutex one;  // (after those still being read for the title or the world before; what is not wanted any more is not read)
        const std::lock_guard<std::mutex> lock(one);
        if (gRecipePacks != revision) return;
        std::string recipeError;
        if (auto recipes = RecipeManager::loadFromGameData(dataDir, cache, *items, recipeError)) {
            installRecipeManager(std::move(recipes));
        } else {
            falcon::log::line("recipes: %s\n", recipeError.c_str());
        }
        loadTrims(dataDir);  // (armour trims: tooltips and pictures)
        std::string enchantError;  // (the enchantments: tooltips, the enchanting table)
        if (auto enchantments = Enchantments::load(dataDir, enchantError)) installEnchantments(std::move(enchantments));
        else falcon::log::line("enchantments: %s\n", enchantError.c_str());
    }).detach();
}

// The item registry, the creative tabs and the recipes, read from the game's data on first use and shared by every world this run
// opens. The recipes (about 2000 small files the first time, one cache file afterwards) load on a background thread: until
// they are there the crafting grids simply show no result.
std::shared_ptr<const ItemRegistry> loadItems(const ScreenServices& services, const ResourceManager& resources, const BlockRegistry& blocks) {
    const std::lock_guard<std::mutex> lock(gRegistryMutex);
    std::shared_ptr<const ItemRegistry> items = currentItemRegistry();
    if (!items || !items->isFromGameData()) {
        std::string error;
        const std::filesystem::path dataDir = resources.dataRoot();
        const std::filesystem::path cache = services.gameDir / "falcon_cache";
        items = ItemRegistry::loadFromGameData(dataDir, cache, &blocks, error);
        if (!items) throw std::runtime_error(error);
        installItemRegistry(items);
        std::string tabError;
        if (auto tabs = CreativeTabs::loadFromGameData(dataDir, *items, tabError)) {
            if (consoleStyle) (void)CreativeTabs::consoleCategories(tabs, *items);  // (its slow part, once, while the world opens and not with the menu)
            installCreativeTabs(std::move(tabs));
        } else {
            falcon::log::line("creative tabs: %s\n", tabError.c_str());
        }
        loadRecipes(items, dataDir, cache);
    } else if (gRecipePacks != datapacks::revision()) {
        loadRecipes(items, resources.dataRoot(), services.gameDir / "falcon_cache");  // (another world, other packs)
    }
    return items;
}


// The game-exact world generator for this world's type (normal, amplified), or null for Superflat and when the game's
// data cannot be read (the simple built-in terrain is used then).
// `pipeline`: the game's own features and structures on it (docs/decoration-pipeline.md), when its data can be read; else
// the old decoration (world/decoration.cpp) is used. FALCON_OLD_DECORATION=1 keeps the old one.
std::shared_ptr<const worldgen::OverworldGenerator> makeOverworld(const ResourceManager& resources, const BlockRegistry& registry, const LevelInfo& info,
                                                                  const std::filesystem::path& cacheDir, std::shared_ptr<WorldPipeline>& pipeline) {
    if (info.remote) return nullptr;  // (a server makes the world)
    const char* preset = info.preset.empty() ? worldgen::worldPresetFor(info.style) : info.preset.c_str();
    if (preset == nullptr) return nullptr;
    const std::filesystem::path dataDir = resources.dataRoot();
    SlowSteps steps;
    worldgen::GeneratorOptions options;
    std::string error;
    if (!worldgen::loadWorldPreset(dataDir, preset, options, error)) {
        // A data pack's world type whose pack is gone: the normal world's terrain (the chat tells of the changed packs).
        falcon::log::line("world preset %s unreadable (%s): using the normal world's\n", preset, error.c_str());
        options = {};
        if (info.preset.empty() || !worldgen::loadWorldPreset(dataDir, "minecraft:normal", options, error)) return nullptr;
    }
    if (!info.singleBiome.empty()) options.singleBiome = info.singleBiome;
    std::unique_ptr<worldgen::OverworldGenerator> generator = worldgen::OverworldGenerator::create(dataDir, registry, info.seed, error, options);
    steps.done("prepare: generator");
    if (!generator) {
        falcon::log::line("the world generator could not start (%s): using the simple terrain\n", error.c_str());
        return nullptr;
    }
    if (std::getenv("FALCON_OLD_DECORATION") == nullptr) {
        const auto started = std::chrono::steady_clock::now();
        pipeline = WorldPipeline::create(*generator, registry, dataDir, cacheDir, info.seed, error, info.neighbours);
        if (pipeline) {
            falcon::log::line("the game's features and structures loaded (%.0f ms)\n",
                              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        } else {
            falcon::log::line("the game's features and structures could not be read (%s): using the old decoration\n", error.c_str());
        }
    }
    if (!pipeline) {  // the old decoration's caves and ores (the pipeline has its own carvers, and its ores are features; see worldgen/underground.hpp)
        auto underground = std::make_shared<const worldgen::Underground>(registry, info.seed);
        underground->attach(*generator, underground);
    }
    return generator;
}

}  // namespace

namespace {
GameSession::Prepared::Rules readRules(const std::filesystem::path& root, const BlockRegistry& registry) {
    SlowSteps steps;
    GameSession::Prepared::Rules r;
    r.behaviours = BlockBehaviours::loadFromGameData(root, registry, r.behaviourError);
    steps.done("rules: behaviours");
    if (!loadKeyframeAnimations(root)) log::line("mobs: keyframe-animations.txt is missing or old in the game data (falcon_make_animations or Firecrest Builder makes it): some mobs move less\n");
    indexEntityModels(root);  // (here, not when the first mob of a kind comes into view mid-game)
    indexMobBlocks();  // (nor these when the first one walks: 0.2 to 0.35 s of a 3DS's frame)
    steps.done("rules: mob models");
    r.advancements = AdvancementTree::load(root);
    steps.done("rules: advancements");
    r.waterFogs = WaterFogTable::load(root);  // the biomes' water fog colours (data/.../worldgen/biome)
    r.support = BlockSupport::loadFromGameData(root, registry, r.supportError);
    r.timeline = daycycle::Timeline::loadFromGameData(root, r.timelineError);
    r.blockTags = std::make_unique<BlockTags>(root / "data" / "minecraft" / "tags" / "block", registry);
    r.mining = std::make_unique<MiningRules>(registry, *r.blockTags);
    r.commands = CommandTree::loadFromGameData(root, r.commandError);
    steps.done("rules: the rest");
    return r;
}
}  // namespace
GameSession::FlatWorld GameSession::makeFlatWorld(const ResourceManager& resources, const LevelInfo& info) {
    FlatWorld out;
    if (info.style != TerrainStyle::Flat || info.remote) return out;
    if (!info.flat.empty()) out.settings = FlatSettings::parse(info.flat, [](const std::string& block) { return blockRegistry().find(block).has_value(); });
    std::string error;
    out.registry = worldgen::BiomeRegistry::load(resources.dataRoot() / "data" / "minecraft" / "worldgen" / "biome", error);
    if (!out.registry) {
        falcon::log::line("the biomes could not be read (%s)\n", error.c_str());
        return out;
    }
    out.biome = out.registry->find(out.settings.biome);
    if (out.biome == worldgen::kNoBiome) out.biome = out.registry->find("plains");
    if (out.biome == worldgen::kNoBiome) out.biome = 0;
    auto grid = std::make_shared<BiomeGrid>();
    grid->ids.fill(static_cast<std::uint8_t>(out.biome));
    out.grid = std::move(grid);
    return out;
}

void loadGameRegistries(const ScreenServices& services, const ResourceManager& resources) {
    const auto registry = loadRegistry(services, resources);
    (void)loadItems(services, resources, *registry);
}

namespace {
std::atomic<const char*> preparingWhat{""};
std::atomic<long> preparingFrom{0};  // (files read before it)
long filesRead() {
    const bundle::Counts c = bundle::counts();
    return c.bundled + c.loose + ZipArchive::filesDone();
}
}  // namespace

// ponytail: by how many files were read. A world without packs reads about kFiles; one with big packs reads more, so the bar slows towards the end.
std::pair<float, const char*> GameSession::prepareProgress() {
    constexpr float kFiles = 6000.0f;
    return {kPrepareShare * (1.0f - std::exp(-2.0f * static_cast<float>(filesRead() - preparingFrom) / kFiles)), preparingWhat};
}

GameSession::Prepared GameSession::prepare(const ScreenServices& services, const ResourceManager& resources, const LevelInfo& info) {
    SlowSteps steps;
    const auto began = std::chrono::steady_clock::now();
    const bundle::Counts before = bundle::counts();
    const long zipReads = ZipArchive::readsDone();
    preparingFrom = filesRead();
    preparingWhat = "Reading blocks and items";
    // What reads files over and over does it from memory while the world is opened; that memory is the chunks' afterwards.
    struct Kept {
        Kept() { bundle::keep(32), ZipArchive::readAhead(8); }
        ~Kept() { bundle::keep(2), ZipArchive::readAhead(0); }
    } kept;
    Prepared p;
    p.registry = loadRegistry(services, resources);
    steps.done("prepare: registry");
    // The world's data packs, before anything of the game's data is read for it (a server's world has none of its own).
    datapacks::use(resources.dataRoot(), info.remote ? std::vector<std::filesystem::path>{} : worldDataPacks(services.gameDir / "saves" / info.folder));
    (void)loadItems(services, resources, *p.registry);
    steps.done("prepare: items");
    preparingWhat = "Reading land and structures";
    nextThreadMakesChunks(1);  // (a New 3DS: on the chunk workers' other core)
#ifdef __wii__
    const auto beside = std::launch::deferred;  // (one core, and no memory for both at once)
#else
    const auto beside = std::launch::async;
#endif
    auto rules = std::async(beside, [root = resources.dataRoot(), registry = p.registry] { return readRules(root, *registry); });
    p.overworld = makeOverworld(resources, *p.registry, info, services.gameDir / "falcon_cache", p.pipeline);
    steps.done("prepare: the generator");
    preparingWhat = "Reading rules and advancements";
    p.rules = rules.get();
    const bundle::Counts after = bundle::counts();
    log::line("the world prepared in %.1f s: %ld files from files.fcb (%ld blocks), %ld from the card, %ld reads of data packs\n",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count(), after.bundled - before.bundled, after.blocks - before.blocks, after.loose - before.loose, ZipArchive::readsDone() - zipReads);
    return p;
}

GameSession::GameSession(ScreenServices& services, const ResourceManager& resources, Window& window, const LevelInfo& info, Prepared prepared)
    : services_(services),
      resources_(resources),
      window_(window),
      info_(info),
      registry_(prepared.registry ? prepared.registry : loadRegistry(services, resources)),
      models_(resources, *registry_),
      itemIcons_(models_),
      hand_(resources, models_, itemIcons_),
      pipeline_(std::move(prepared.pipeline)),
      flatWorld_(makeFlatWorld(resources, info)),
      overworld_(prepared.registry ? prepared.overworld : makeOverworld(resources, *registry_, info, services.gameDir / "falcon_cache", pipeline_)),
      renderer_(models_, info.seed, info.style, loadWorkerCount(), overworld_, info.style == TerrainStyle::Flat && !info.flat.empty() ? &flatWorld_.settings : nullptr, flatWorld_.grid) {
    SlowSteps steps;
    renderer_.reserveMeshes(renderDistance());
    steps.done("session: meshes");
    itemIcons_.inBackground = std::getenv("FALCON_LOW_MEM") != nullptr;
    itemIcons_.makeAtlas();
    steps.done("session: atlas");
    (void)loadItems(services, resources, *registry_);
    steps.done("session: items");
    dataRoot_ = resources.dataRoot();
    if (!prepared.rules) prepared.rules = readRules(dataRoot_, *registry_);
    Prepared::Rules& rules = *prepared.rules;
    advancementTree_ = std::move(rules.advancements);
    if (!services.playerUuid.empty()) {  // the account's own skin (what anyone sees of an account is public)
        localSkins_ = std::make_unique<net::SkinFetcher>();
        localSkins_->requestProfile(services.playerUuid);
    }
    models_.setBiomes(overworld_ ? &overworld_->biomes() : flatWorld_.registry.get());  // grass, leaves and water follow the biomes
    gItemCooldown = [this](const ItemStack& stack) {  // (ItemCooldowns: the pearl's 20 ticks, a shield an axe knocked down for 100)
        const std::string& n = stack.type().name;
        if (remote_) {
            const auto it = itemCooldowns_.find(cooldownGroup(stack));
            if (it == itemCooldowns_.end() || gameTime_ >= it->second.second) return 0.0f;
            return static_cast<float>(it->second.second - gameTime_) / static_cast<float>(std::max(1LL, it->second.second - it->second.first));
        }
        if (n == "goat_horn") return static_cast<float>(hornCooldown_) / 140.0f;
        if (n == "wind_charge") return static_cast<float>(windCooldown_) / 10.0f;
        return n == "ender_pearl" ? static_cast<float>(pearlCooldown_) / 20.0f : n == "shield" ? static_cast<float>(shieldCooldown_) / 100.0f : 0.0f;
    };
    particles_.playSound = [this](const char* event, double x, double y, double z, float volume, float pitch) {  // (furnace crackles, lava pops)
        const std::array<double, 3> at = {x, y, z};
        playWorldSound(event, SoundSource::Blocks, volume, pitch, &at);
    };
    inventory_.infiniteMaterials = info.gameType == 1;
    MenuPlayer menuPlayer;
    menuPlayer.inventory = &inventory_;
    menuPlayer.infiniteMaterials = info.gameType == 1;
    menuPlayer.crafted = [this](const ItemStack& made, int count) { addStat("crafted/" + made.type().name, count); };
    menuPlayer.recipeCrafted = [this](const std::string& recipe, const std::vector<ItemStack>& used) {
        if (!advancementWaits("recipe_crafted")) return;
        AdvancementContext c;
        c.is("recipes", recipe);
        for (const ItemStack& s : used) {
            if (!s.isEmpty()) c.is("ingredients.items", s.type().name);
        }
        advancementEvent("recipe_crafted", std::move(c));
    };
    menuPlayer.bundleSound = [this](const char* event) {
        const bool fail = std::string_view(event) == "insert_fail";
        const float pitch = fail ? 1.0f : 0.8f + randomFloat() * 0.4f;
        playWorldSound(std::string("item.bundle.") + event, SoundSource::Players, fail ? 1.0f : 0.8f, pitch);
    };
    menuPlayer.dropHook = [this](const ItemStack& thrown) {
        countDropped(thrown);
        if (!remote_) dropFromPlayer(thrown);  // (on a server the click is told to it and it throws the item)
    };  // (Player.drop: a click outside the menu throws it)
    menuPlayer.mayCraft = [this](const std::string& recipe) { return recipe.empty() || remote_ || recipes_.count(recipe) != 0 || !gameRuleOn("limited_crafting"); };
    inventoryMenu_ = std::make_unique<InventoryMenu>(menuPlayer);
    waterFogs_ = std::move(rules.waterFogs);
    {
        const std::string supportError = rules.supportError;
        support_ = std::move(rules.support);
        {  // blocks that fall, fire and TNT
            const std::string behaviourError = rules.behaviourError;
            behaviours_ = std::move(rules.behaviours);
            if (!behaviours_) {
                falcon::log::line("block behaviours: %s (sand will not fall, fire and TNT will not work)\n", behaviourError.c_str());
            } else {
                BlockPhysics::Host host;
                host.setBlock = [this](int x, int y, int z, Block b) { return setBlock(x, y, z, b); };
                host.exploded = [this](double x, double y, double z, float power, bool blocks) { particles_.explosion(x, y, z, power >= 2.0f && blocks); };
                host.sound = [this](const std::string& event, float volume, float pitch, double x, double y, double z) {
                    const std::array<double, 3> at = {x, y, z};
                    playWorldSound(event, SoundSource::Blocks, volume, pitch, &at);
                };
                host.drops = [this](Block b, int x, int y, int z, float blast) {
                    if (!gameRuleOn("block_drops")) return std::vector<ItemStack>{};
                    std::mt19937 random(rng_());
                    const std::array<int, 3> at = {x, y, z};
                    return loot_ ? loot_->drops(b, ItemStack(), random, &at, blast) : std::vector<ItemStack>{};
                };
                host.player = [this] {
                    PhysicsPlayer p;
                    p.box = player_.boundingBox();
                    p.eyeY = player_.eyeY();
                    p.hurtable = survivalBars();
                    return p;
                };
                host.eachPlayer = [this](const std::function<void()>& one) { eachPlayer(one); };
                host.hurtPlayer = [this](float amount) {
                    const int by = mobSim_ == nullptr ? 0 : mobSim_->attacker() != 0 ? mobSim_->attacker() : mobSim_->shooter();  // (a creeper; a ghast's fireball)
                    hurtFrom(by);
                    hurt(amount, false, false, DamageKind::Explosion, by != 0 ? "explosion.player" : nullptr);
                };
                host.crush = [this](const Aabb& box, float amount, const char* cause) {  // (FallingBlockEntity.causeFallDamage)
                    eachPlayer([&] {
                        if (survivalBars() && box.intersects(player_.boundingBox())) hurt(amount, false, false, DamageKind::Generic, cause);
                    });
                    if (!mobSim_) return;
                    std::vector<int> under;
                    for (const Mob& m : mobSim_->mobs()) if (!m.dead() && m.box().intersects(box)) under.push_back(m.id);
                    for (const int id : under) mobSim_->hurt(id, amount, box.minX, box.minZ, 0.0f, false);
                };
                host.destroyBlock = [this](int x, int y, int z) { popOff(x, y, z, renderer_.level().block(x, y, z)); };
                host.waterEvaporates = [this] { return this->rules().waterEvaporates; };
                host.debris = [this](Block b, int x, int y, int z) { particles_.blockBroken(b, x, y, z, services_.options.particles); };
                host.stands = [this](Block b, int x, int y, int z) {
                    return !support_ || support_->stands(b, x, y, z, [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); });
                };
                host.dropDecay = [this](BlockPhysics::Blast blast) {
                    return gameRuleOn(blast == BlockPhysics::Blast::Tnt ? "tnt_explosion_drop_decay" : blast == BlockPhysics::Blast::Mob ? "mob_explosion_drop_decay" : "block_explosion_drop_decay");
                };
                host.shieldBlocks = [this](double x, double z, float amount) { return shieldBlocks(x, z, amount); };
                host.hurtEntities = [this](double x, double y, double z, float power, const std::function<float(const Aabb&)>& seen) {
                    if (mobSim_) mobSim_->explosion(x, y, z, power, seen);
                };
                host.light = [this](int lx, int ly, int lz, int& sky, int& blockLight) { renderer_.lightAt(lx, ly, lz, sky, blockLight); };
                host.pushPlayer = [this](double dx, double dy, double dz) {
                    const double kept = 1.0 - std::clamp(equipment().apply(Attribute::ExplosionKnockbackResistance, 0.15 * wornLevels("blast_protection")), 0.0, 1.0);
                    player_.vx += dx * kept;
                    player_.vy += dy * kept;
                    player_.vz += dz * kept;
                };
                host.beginBatch = [this] { renderer_.beginBatch(); };
                host.endBatch = [this] { renderer_.endBatch(); };
                host.growTree = [this](int tx, int ty, int tz) { return growTree(tx, ty, tz); };
                host.rainingAt = [this](int rx, int ry, int rz) { return isRainingAt(rx, ry, rz); };
                host.dayTime = [this] { return dayTime_; };
                host.difficulty = [this] { return difficulty_; };
                host.inTheEnd = [this] { return dimension_ == 2; };
                host.dampBiome = [this](int x, int y, int z) {  // (ponytail: the game's biomes with gameplay/increased_fire_burnout, by name)
                    std::string_view biome = biomeNameAt(x, y, z);
                    if (biome.starts_with("minecraft:")) biome.remove_prefix(10);
                    for (const std::string_view damp : {"bamboo_jungle", "frozen_peaks", "jagged_peaks", "jungle", "mangrove_swamp", "mushroom_fields", "snowy_slopes", "swamp"}) {
                        if (biome == damp) return true;
                    }
                    return false;
                };
                host.portalTick = [this](int px, int py, int pz) {  // NetherPortalBlock.randomTick, in the Overworld
                    if (dimension_ != 0 || !mobSim_ || !gameRuleOn("spawn_mobs") || !gameRuleOn("spawn_monsters") || static_cast<int>(rng_() % 2000u) >= difficulty_) return;
                    while (isBlockNamed(renderer_.level().block(px, py - 1, pz), "nether_portal")) --py;
                    if (mobBlocks(renderer_.level().block(px, py - 1, pz))) {
                        if (Mob* m = mobSim_->spawn("zombified_piglin", px + 0.5, py, pz + 0.5, false)) m->portalWait = 300;  // (it does not go back in at once)
                    }
                };
                host.spawnMob = [this](const std::string& id, double sx, double sy, double sz, bool baby) {
                    if (!mobSim_) return;
                    if (Mob* m = mobSim_->spawn(id, sx, sy, sz, false); m != nullptr && baby) {
                        m->growth = -24000;
                        m->fitSize();
                    }
                };
                host.infestedBreak = [this](int x, int y, int z) {  // (InfestedBlock.spawnAfterBreak: a blast breaks it, so its silverfish, unless block_drops is off)
                    if (mobSim_ && gameRuleOn("block_drops")) mobSim_->queueSpawn("silverfish", x + 0.5, y, z + 0.5);
                };
                physics_ = std::make_unique<BlockPhysics>(renderer_.level(), behaviours_, itemEntities_, std::move(host), static_cast<std::uint32_t>(rng_()));
                physics_->setTickQueue(&blockTicks_);
                Redstone::Host redstone;
                redstone.setBlock = [this](int x, int y, int z, Block b) { return setBlock(x, y, z, b); };
                redstone.sound = [this](const std::string& event, float volume, float pitch, double x, double y, double z) {
                    const std::array<double, 3> at = {x, y, z};
                    playWorldSound(event, SoundSource::Blocks, volume, pitch, &at);
                    if (mobSim_ && event.rfind("block.note_block.", 0) == 0) mobSim_->heardNoteBlock(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
                };
                redstone.primeTnt = [this](int x, int y, int z) {
                    if (physics_) physics_->primeTnt(x, y, z);
                };
                redstone.forEachEntity = [this](const std::function<void(const Aabb&, bool, bool)>& see) {
                    if (info_.gameType != 3 && !dead_) see(player_.boundingBox(), true, false);
                    if (const Player* other = otherPlayer(); other != nullptr && info_.gameType != 3) see(other->boundingBox(), true, false);
                    for (const ItemEntity& e : itemEntities_.items()) {
                        if (!e.stack.isEmpty()) see(e.box(), false, false);
                    }
                    if (!mobSim_) return;
                    for (const Mob& m : mobSim_->mobs()) {
                        const std::string_view id = m.species->id;
                        if (m.dead() || id == "bat") continue;  // (Entity.isIgnoringBlockTriggers)
                        see(m.box(), !id.ends_with("minecart") && !id.ends_with("_boat") && !id.ends_with("_raft"), false);
                    }
                    for (const Projectile& a : mobSim_->projectiles()) {
                        if (a.kind == Projectile::Kind::Arrow && a.age < 100000) see({a.x - 0.25, a.y, a.z - 0.25, a.x + 0.25, a.y + 0.5, a.z + 0.25}, false, true);
                    }
                };
                redstone.cartOn = [this](int x, int y, int z) {
                    const auto it = detectorsHit_.find({x, y, z});
                    return it != detectorsHit_.end() && it->second >= gameTime_ - 1;
                };
                redstone.chestViewers = [this](int x, int y, int z) {  // (one player here: one viewer, or none)
                    const auto it = blockAnims_.find({x, y, z});
                    return it != blockAnims_.end() && it->second.kind == 0 && it->second.lid.open ? 1 : 0;
                };
                redstone.destroyBlock = [this](int x, int y, int z) { popOff(x, y, z, renderer_.level().block(x, y, z)); };
                redstone.pushEntities = [this](const Aabb& box, int dx, int dy, int dz, bool slime) {  // PistonMovingBlockEntity.moveCollidedEntities
                    const int axis = dx != 0 ? 0 : dy != 0 ? 1 : 2;
                    // How far a box must go to leave the moving one (at most half a block), and the slime block's launch: the speed along
                    // the way set to 1 (the old position stays: the push is drawn smoothly).
                    const auto shove = [&](const Aabb& me, double& x, double& y, double& z, double& vx, double& vy, double& vz) {
                        if (!me.intersects(box)) return;
                        const double out = std::min(dx + dy + dz > 0 ? box.max(axis) - me.min(axis) : me.max(axis) - box.min(axis), 0.5) + 0.01;
                        x += dx * out;
                        y += dy * out;
                        z += dz * out;
                        if (slime) (axis == 0 ? vx : axis == 1 ? vy : vz) = dx + dy + dz;
                    };
                    if (info_.gameType != 3) eachPlayer([&] { shove(player_.boundingBox(), player_.x, player_.y, player_.z, player_.vx, player_.vy, player_.vz); });
                    if (mobSim_) {
                        for (Mob& m : mobSim_->mobs()) {
                            if (!m.dead()) shove(m.box(), m.x, m.y, m.z, m.vx, m.vy, m.vz);
                        }
                    }
                    for (ItemEntity& e : itemEntities_.items()) {
                        const double h = ItemEntity::kSize / 2.0;
                        shove(Aabb{e.x - h, e.y, e.z - h, e.x + h, e.y + ItemEntity::kSize, e.z + h}, e.x, e.y, e.z, e.vx, e.vy, e.vz);
                    }
                };
                redstone.carryEntities = [this](const Aabb& box, int dx, int dy, int dz, double amount) {
                    const auto carry = [&](const Aabb& me, bool onGround, double& x, double& y, double& z) {
                        if (!onGround || me.min(1) < box.min(1) - 0.01 || me.min(1) > box.min(1) + 0.1 || me.max(0) <= box.min(0) || me.min(0) >= box.max(0) ||
                            me.max(2) <= box.min(2) || me.min(2) >= box.max(2)) {
                            return;
                        }
                        x += dx * amount;
                        y += dy * amount;
                        z += dz * amount;
                    };
                    if (info_.gameType != 3) eachPlayer([&] { carry(player_.boundingBox(), player_.onGround, player_.x, player_.y, player_.z); });
                    if (mobSim_) {
                        for (Mob& m : mobSim_->mobs()) {
                            if (!m.dead()) carry(m.box(), m.onGround, m.x, m.y, m.z);
                        }
                    }
                };
                // AbstractContainerMenu.getRedstoneSignalFromContainer: how full a container is, 0 to 15
                redstone.jukeboxPlaying = [this](int x, int y, int z) {
                    BlockStorage* s = storages_.find({x, y, z});
                    return s != nullptr && s->kind == StorageKind::Jukebox && !s->items.item(0).isEmpty() && s->data.getInt("ends") > gameTime_;
                };
                redstone.containerSignal = [this](int x, int y, int z) {
                    if (const Block rail = renderer_.level().block(x, y, z); registry_->type(rail).name == "detector_rail") {  // DetectorRailBlock: the cart on it with a container
                        if (!mobSim_ || registry_->get(rail, "powered") != "true") return 0;
                        const Aabb over{x + 0.2, static_cast<double>(y), z + 0.2, x + 0.8, y + 0.8, z + 0.8};
                        for (const Mob& cart : mobSim_->mobs()) {
                            if (!cart.cartItems || cart.dead() || !cart.box().intersects(over)) continue;
                            float full = 0.0f;
                            for (int i = 0; i < cart.cartItems->size(); ++i) {
                                const ItemStack& s = cart.cartItems->item(i);
                                if (!s.isEmpty()) full += static_cast<float>(s.count) / static_cast<float>(std::min(64, s.maxStackSize()));
                            }
                            return static_cast<int>(std::floor(full / static_cast<float>(cart.cartItems->size()) * 14.0f)) + (full > 0.0f ? 1 : 0);
                        }
                        return 0;
                    }
                    if (const Block b = renderer_.level().block(x, y, z); isMasterBlock(b)) {  // (CommandBlock.getAnalogOutputSignal: how often it succeeded)
                        const BlockStorage* s = storages_.find({x, y, z});
                        return s != nullptr && s->kind == StorageKind::Command ? std::clamp(static_cast<int>(s->data.getInt("SuccessCount")), 0, 15) : isBlockNamed(b, "jigsaw") || isBlockNamed(b, "structure_block") ? -1 : 0;
                    }
                    if (const std::string& n = registry_->type(renderer_.level().block(x, y, z)).name; n == "sculk_sensor" || n == "calibrated_sculk_sensor") {
                        const auto it = sculkFrequency_.find({x, y, z});  // (SculkSensorBlock.getAnalogOutputSignal: the last vibration's frequency)
                        return it == sculkFrequency_.end() ? 0 : it->second;
                    }
                    if (const std::string& n = registry_->type(renderer_.level().block(x, y, z)).name; n == "jukebox" || n == "decorated_pot") {
                        BlockStorage* s = storages_.find({x, y, z});
                        if (s == nullptr || s->items.size() == 0 || s->items.item(0).isEmpty()) return 0;
                        const ItemStack& held = s->items.item(0);
                        if (n == "jukebox") return held.type().name.rfind("music_disc_", 0) == 0 ? jukeboxSong(held.type().name.substr(11)).second : 0;  // (the song's comparator_output)
                        return static_cast<int>(std::floor(static_cast<float>(held.count) / static_cast<float>(held.maxStackSize()) * 14.0f)) + 1;
                    }
                    if (registry_->type(renderer_.level().block(x, y, z)).name == "chiseled_bookshelf") {  // (ChiseledBookShelfBlock: the last slot changed, plus one)
                        BlockStorage* s = storages_.find({x, y, z});
                        return chiseledBookshelfSignal(s != nullptr ? static_cast<int>(s->data.getInt("last_interacted_slot", -1)) : -1);
                    }
                    if (isShelfBlock(registry_->type(renderer_.level().block(x, y, z)).name)) {  // (ShelfBlock: its occupied slots, read from the back: see Redstone::analogOutput)
                        BlockStorage* s = storages_.find({x, y, z});
                        return s != nullptr ? shelfSignal(s->items) : 0;
                    }
                    if (registry_->type(renderer_.level().block(x, y, z)).name == "lectern") {  // (LecternBlockEntity.getRedstoneSignal: 0 with no book)
                        BlockStorage* s = storages_.find({x, y, z});
                        if (s == nullptr || s->items.size() == 0 || s->items.item(0).isEmpty()) return 0;
                        return lecternSignal(s->items.item(0), static_cast<int>(s->data.getInt("page")));
                    }
                    if (storageKindOf(registry_->type(renderer_.level().block(x, y, z)).name) == StorageKind::None) return -1;
                    BlockStorage* storage = storages_.find({x, y, z});
                    if (storage == nullptr || storage->items.size() == 0) return 0;
                    if (registry_->type(renderer_.level().block(x, y, z)).name == "crafter") return crafterSignal(*storage);
                    float full = 0.0f;
                    bool any = false;
                    for (int i = 0; i < storage->items.size(); ++i) {
                        const ItemStack& s = storage->items.item(i);
                        if (s.isEmpty()) continue;
                        any = true;
                        full += static_cast<float>(s.count) / static_cast<float>(std::min(64, s.maxStackSize()));
                    }
                    full /= static_cast<float>(storage->items.size());
                    return static_cast<int>(std::floor(full * 14.0f)) + (any ? 1 : 0);
                };
                // ComparatorBlock.getItemFrame: exactly one frame in that cell, looking out that way
                redstone.frameSignal = [this](int x, int y, int z, int face) {
                    int signal = -1, found = 0;
                    for (const LocalFrame& f : frames_) {
                        if (f.dimension == dimension_ && f.face == face && f.pos == std::array<int, 3>{x, y, z}) signal = hanging::frameSignal(!f.item.isEmpty(), f.rotation), ++found;
                    }
                    return found == 1 ? signal : -1;
                };
                redstone.daylight = [this](int x, int y, int z, int& sky, float& darken, float& sunAngle) {
                    int blockLight = 0;
                    renderer_.lightAt(x, y, z, sky, blockLight);
                    const daycycle::Sky now = daycycle::sky(static_cast<double>(dayTime_));
                    darken = now.darkSteps;
                    sunAngle = std::atan2(now.sunDir[0], now.sunDir[1]);  // (0 at noon, pi at midnight)
                    if (sunAngle < 0.0f) sunAngle += 6.2831855f;
                };
                redstone.dispense = [this](int x, int y, int z) {
                    if (isMasterBlock(renderer_.level().block(x, y, z))) tickCommandBlock(x, y, z);
                    else dispenseFrom(x, y, z);
                };
                redstone.masterPower = [this](int x, int y, int z, bool power) { masterPower(x, y, z, power); };
                redstone.ringBell = [this](int x, int y, int z) {  // (toward its facing)
                    const std::string_view f = registry_->get(renderer_.level().block(x, y, z), "facing");
                    ringBell(x, y, z, f == "east" ? 1 : f == "south" ? 2 : f == "west" ? 3 : 0);
                };
                redstone_ = std::make_unique<Redstone>(renderer_.level(), std::move(redstone), static_cast<std::uint32_t>(rng_()));
                redstone_->setTickQueue(&blockTicks_);
                redstone_->setSupport(support_);
                if (const char* speed = std::getenv("FALCON_RANDOM_TICK_SPEED")) physics_->setRandomTickSpeed(std::atoi(speed));  // (tests: lava starts fires in seconds)
            }
        }
        {
            const std::string commandError = rules.commandError;
            commands_ = std::move(rules.commands);
            if (!commands_) falcon::log::line("commands: %s (the chat cannot run commands)\n", commandError.c_str());
        }
        {
            const std::string timelineError = rules.timelineError;
            timeline_ = std::move(rules.timeline);
            if (!timeline_) falcon::log::line("day cycle: %s (using the approximation)\n", timelineError.c_str());
        }
        blockTags_ = std::move(rules.blockTags);
        mining_ = std::move(rules.mining);
        loot_ = std::make_unique<BlockLoot>(resources.dataRoot(), *registry_);
        if (info_.tradeRebalance) loot_->pack = resources.dataRoot() / "data" / "minecraft" / "datapacks" / "trade_rebalance";
        loot_->exploreMap = [this](ItemStack& s, const nlohmann::json& j) { return exploreMap(s, j); };
        loot_->blockAt = [this](int x, int y, int z) { return renderer_.level().block(x, y, z); };
        loot_->biomeAt = [this](int x, int y, int z) { return std::string(biomeNameAt(x, y, z)); };
        {  // the mobs: what they need of the world
            MobsHost mobHost;
            mobHost.sound = [this](const std::string& event, double x, double y, double z, float volume, float pitch, bool hostile) {
                const std::array<double, 3> at = {x, y, z};
                if (event == "entity.wither.spawn" || event == "entity.ender_dragon.death") return globalSound(event, SoundSource::Hostile, 1.0f, at);
                playWorldSound(event, hostile ? SoundSource::Hostile : SoundSource::Neutral, volume, pitch, &at);
            };
            mobHost.tntExplodes = [this] { return physics_ == nullptr || physics_->tntExplodes(); };
            mobHost.powered = [this](int x, int y, int z) { return redstone_ != nullptr && redstone_->bestNeighborSignal(x, y, z) > 0; };
            mobHost.landed = [this](double x, double y, double z, double fell) {
                if (std::abs(x - player_.x) < 32.0 && std::abs(y - player_.y) < 32.0 && std::abs(z - player_.z) < 32.0) landingBits(x, y, z, fell);  // (sendParticles: within 32)
            };
            mobHost.vibration = [this](double x, double y, double z, int frequency) {
                if (!dampensVibrations(renderer_.level().block(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y - 0.2)), static_cast<int>(std::floor(z))))) vibration(x, y, z, frequency, 35, false);
            };
            mobHost.hurtPlayer = [this](float amount, double fromX, double fromZ, float knockback) { mobHitsPlayer(amount, fromX, fromZ, knockback); };
            mobHost.flingPlayer = [this](double dx, double dy, double dz) {
                if (!dead_ && info_.gameType != 3 && !player_.flying) player_.vx += dx, player_.vy += dy, player_.vz += dz;
            };
            mobHost.explode = [this](double x, double y, double z, float power, bool blocks, bool railProof) {
                if (physics_) physics_->explode(x, y, z, power, blocks, railProof, -1.0f, railProof ? BlockPhysics::Blast::Tnt : BlockPhysics::Blast::Mob);
            };
            mobHost.crystalBlast = [this](double x, double y, double z) {
                if (physics_) physics_->explode(x, y, z, 6.0f, true, false, -1.0f, BlockPhysics::Blast::Block);
            };
            mobHost.dangerousSkullBlast = [this](double x, double y, double z, bool blocks) {
                if (physics_) physics_->explode(x, y, z, 1.0f, blocks, false, 0.8f, BlockPhysics::Blast::Mob);
            };
            mobHost.dropItem = [this](ItemStack stack, double x, double y, double z) {
                if (!gameRuleOn("mob_drops")) return;
                itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f).thrower = mobSim_ ? mobSim_->attacker() : 0;
            };
            mobHost.stepOnIce = [this](int x, int y, int z) { if (physics_) physics_->stepOnIce(x, y, z); };
            mobHost.witherBreak = [this](int x, int y, int z) {  // (WitherBoss.canDestroy: not #wither_immune; Level.destroyBlock with drops)
                const Block b = renderer_.level().block(x, y, z);
                if (registry_->isAir(b) || (blockTags_ && blockTags_->contains("wither_immune", registry_->state(b).block))) return;
                setBlock(x, y, z, Block::Air);
                particles_.blockBroken(b, x, y, z, services_.options.particles);
                if (gameRuleOn("block_drops")) collectDrop(b, x, y, z, ItemStack(), true);
                if (gameRuleOn("block_drops") && mobSim_ && registry_->type(b).name.starts_with("infested_")) mobSim_->queueSpawn("silverfish", x + 0.5, y, z + 0.5);  // (Level.destroyBlock: spawnAfterBreak)
            };
            mobHost.spellParticles = [this](const Mob& m, std::uint32_t rgb) {  // SpellcasterIllager.tick: a spell particle at each hand
                const double yr = static_cast<double>(m.yaw) * 3.14159265358979 / 180.0 + std::cos(static_cast<double>(m.age) * 0.6662) * 0.25;
                for (const double side : {1.0, -1.0}) particles_.effect(m.x + std::cos(yr) * 0.6 * side, m.y + 1.8, m.z + std::sin(yr) * 0.6 * side, 0.0, 0.0, 0.0, rgb);
            };
            mobHost.hurtPlayerAt = [this](double x, double y, double z, double halfWidth, double height, float amount) {
                eachPlayer([&] {
                    if (dead_ || !survivalBars()) return;
                    if (std::abs(player_.x - x) > halfWidth + 0.3 || std::abs(player_.z - z) > halfWidth + 0.3 || player_.y > y + height || player_.y + 1.8 < y) return;
                    hurt(amount, true);
                });
            };
            mobHost.weaveCobwebs = [this](double x, double y, double z) { weaveCobwebs(x, y, z); };
            mobHost.windBurst = [this](double x, double y, double z, bool thrown) {
                const float radius = thrown ? 1.2f : 3.0f;
                const double strength = thrown ? 1.22 : 1.0;
                particles_.gustBurst(x, y, z, radius >= 2.0f);  // (ServerExplosion: the large emitter from a radius of 2)
                const double reach = 2.0 * static_cast<double>(radius);
                eachPlayer([&] {  // the player thrown (no damage)
                    const double dx = player_.x - x, dy = player_.eyeY() - y, dz = player_.z - z, d = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const double feet = std::sqrt(dx * dx + (player_.y - y) * (player_.y - y) + dz * dz);
                    if (feet < reach && d > 1.0e-6 && !dead_ && info_.gameType != 3 && !player_.flying) {
                        if (thrown) player_.windJumpY = player_.y;  // (ServerPlayer.onExplosionHit: the fall counts from here)
                        const double e = (1.0 - feet / reach) * strength;
                        player_.vx += dx / d * e, player_.vy += dy / d * e, player_.vz += dz / d * e;
                    }
                });
                if (mobSim_) mobSim_->windPush(x, y, z, radius, strength);
                // the blocks it works (Block.onExplosionHit with TRIGGER_BLOCK): wooden doors, trapdoors and gates, levers, buttons; bells ring; candles go out
                const int r = static_cast<int>(std::ceil(radius));
                for (int bx = static_cast<int>(std::floor(x)) - r; bx <= static_cast<int>(std::floor(x)) + r; ++bx) {
                    for (int by = static_cast<int>(std::floor(y)) - r; by <= static_cast<int>(std::floor(y)) + r; ++by) {
                        for (int bz = static_cast<int>(std::floor(z)) - r; bz <= static_cast<int>(std::floor(z)) + r; ++bz) {
                            const double cx = bx + 0.5 - x, cy = by + 0.5 - y, cz = bz + 0.5 - z;
                            if (cx * cx + cy * cy + cz * cz > static_cast<double>(radius) * radius) continue;
                            const Block b = renderer_.level().block(bx, by, bz);
                            const std::string& n = registry_->type(b).name;
                            if (n.rfind("iron_", 0) == 0) continue;
                            const bool lower = registry_->get(b, "half") != "upper";
                            if ((n.ends_with("_door") && lower) || n.ends_with("_trapdoor") || n.ends_with("_fence_gate") || n == "lever" ||
                                (n.ends_with("_button") && registry_->get(b, "powered") != "true")) {
                                if (redstone_) (void)redstone_->use(bx, by, bz);
                            } else if (n == "bell") {
                                ringBell(bx, by, bz, 0);
                            } else if ((n == "candle" || n.ends_with("_candle")) && registry_->get(b, "lit") == "true") {
                                setBlock(bx, by, bz, registry_->with(b, "lit", "false"));
                            }
                        }
                    }
                }
            };
            mobHost.cushionBroken = [this](const Mob& m, bool byPlayer) {  // (Cushion.showBreakingParticles / dropItem)
                if (mount_ == m.id) dismount();
                const std::string item = m.species->id;
                if (const auto wool = registry_->find(item.substr(0, item.size() - 7) + "wool")) {
                    particles_.blockBroken(*wool, static_cast<int>(std::floor(m.x)), static_cast<int>(std::floor(m.y)), static_cast<int>(std::floor(m.z)), services_.options.particles);
                }
                const auto kind = itemRegistry().find(item);
                if (!kind || !gameRuleOn("entity_drops") || (byPlayer && creative())) return;
                ItemStack stack(*kind, 1);
                stack.customName = m.customName;
                itemEntities_.spawn(stack, m.x, m.y, m.z, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
            };
            mobHost.creakingTrail = [this](int hx, int hy, int hz, const Mob& c) {  // (Creaking.hurtServer: resin bits, and a trail to the heart)
                if (const auto resin = registry_->find("resin_block")) particles_.blockBroken(*resin, static_cast<int>(std::floor(c.x)), static_cast<int>(std::floor(c.y + 1.0)), static_cast<int>(std::floor(c.z)), services_.options.particles);
                const double tx = hx + 0.5 - c.x, ty = hy + 0.5 - (c.y + 1.5), tz = hz + 0.5 - c.z;
                for (int i = 0; i < 12; ++i) {
                    const double t = (i + randomFloat()) / 12.0;
                    particles_.effect(c.x + tx * t, c.y + 1.5 + ty * t, c.z + tz * t, 0.0, 0.0, 0.0, 0xFC7812);
                }
            };
            mobHost.pickVariant = [this](const std::string& kind, int x, int y, int z) { return pickMobVariant(kind, x, y, z); };
            mobHost.dropLoot = [this](const std::string& table, double x, double y, double z) {
                if (!loot_) return;
                for (ItemStack& stack : loot_->rollTable(table, rng_, false)) {
                    itemEntities_.spawn(std::move(stack), x, y, z, static_cast<double>(randomFloat()) * 0.2 - 0.1, 0.2, static_cast<double>(randomFloat()) * 0.2 - 0.1, 10, randomFloat() * 6.2831855f);
                }
            };
            mobHost.deathLoot = [this](const Mob& m, bool byPlayer, int looting) -> std::optional<std::vector<ItemStack>> {
                const std::string table = "entities/" + std::string(m.species->id);
                if (!loot_ || !loot_->hasTable(table)) return std::nullopt;
                BlockLoot::EntityKill k;
                k.onFire = m.burn > 0;
                k.baby = m.growth < 0;
                k.byPlayer = byPlayer;
                k.captain = m.captain;
                k.sheared = m.sheared;
                k.size = m.size;
                k.looting = looting;
                static const char* const kDyes[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
                k.sheepColor = kDyes[std::clamp(m.color, 0, 15)];
                if (const Mob* v = m.vehicle != 0 && mobSim_ ? mobSim_->find(m.vehicle) : nullptr) k.vehicle = v->species->id;
                if (m.lastHurtBy == -1 || byPlayer) {
                    k.attacker = "player";
                    k.smelts = enchantmentLevel(inventory_.selectedItem(), "fire_aspect") > 0;
                } else if (const Mob* a = m.lastHurtBy > 0 && mobSim_ ? mobSim_->find(m.lastHurtBy) : nullptr) {
                    k.attacker = a->species->id;
                    k.frogVariant = a->variant;
                }
                return loot_->entityDrops(table, k, rng_, &randomSequences_);
            };
            mobHost.advancement = [this](const char* event, const Mob& mob, const std::string& subject, float amount) { mobAdvancement(event, mob, subject, amount); };
            mobHost.spawnTable = [this](const char* category, int x, int y, int z) { return biomeSpawns(category, x, y, z); };
            mobHost.slimeSurface = [this](int x, int y, int z) {
                if (dimension_ != 0) return false;
                const std::string_view biome = biomeNameAt(x, y, z);
                return biome == "minecraft:swamp" || biome == "minecraft:mangrove_swamp";
            };
            mobHost.rainingAt = [this](int x, int y, int z) { return isRainingAt(x, y, z); };
            mobHost.treasureNear = [this](int x, int y, int z) -> std::optional<std::array<int, 3>> {  // (Dolphin: findNearestMapStructure(#dolphin_located, 50))
                const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
                if (pipeline == nullptr) return std::nullopt;
                const auto found = pipeline->locate(pipeline->structures().structuresNamed("#minecraft:dolphin_located"), x, y, z, 50);
                if (!found) return std::nullopt;
                return std::array<int, 3>{found->x, found->y, found->z};
            };
            mobHost.villagerTypeAt = [this](int x, int y, int z) -> std::string {  // VillagerType.BY_BIOME
                std::string biome(biomeNameAt(x, y, z));
                if (biome.rfind("minecraft:", 0) == 0) biome.erase(0, 10);
                static const std::pair<const char*, const char*> kTypes[] = {
                    {"desert", "desert"}, {"bamboo_jungle", "jungle"}, {"jungle", "jungle"}, {"sparse_jungle", "jungle"}, {"badlands", "savanna"},
                    {"eroded_badlands", "savanna"}, {"wooded_badlands", "savanna"}, {"savanna", "savanna"}, {"savanna_plateau", "savanna"},
                    {"windswept_savanna", "savanna"}, {"deep_frozen_ocean", "snow"}, {"frozen_ocean", "snow"}, {"frozen_river", "snow"}, {"ice_spikes", "snow"},
                    {"snowy_beach", "snow"}, {"snowy_plains", "snow"}, {"snowy_taiga", "snow"}, {"grove", "snow"}, {"snowy_slopes", "snow"},
                    {"jagged_peaks", "snow"}, {"frozen_peaks", "snow"}, {"mangrove_swamp", "swamp"}, {"swamp", "swamp"}, {"old_growth_pine_taiga", "taiga"},
                    {"old_growth_spruce_taiga", "taiga"}, {"taiga", "taiga"}, {"windswept_forest", "taiga"}, {"windswept_gravelly_hills", "taiga"}, {"windswept_hills", "taiga"}};
                for (const auto& [name, type] : kTypes) {
                    if (biome == name) return type;
                }
                return "plains";
            };
            mobHost.biomeIn = [this](int x, int y, int z, const char* tag) { return biomeInTag(std::string(biomeNameAt(x, y, z)), tag); };
            mobHost.inhabited = [this](double x, double z) -> long long {
                const auto it = inhabited_.find({dimension_, static_cast<int>(std::floor(x / 64.0)), static_cast<int>(std::floor(z / 64.0))});
                return it != inhabited_.end() ? it->second : 0;
            };
            mobHost.ballBits = [this](const char* item, double x, double y, double z) {
                for (int i = 0; i < 8; ++i) particles_.itemBit(std::string("item/") + item, x, y, z, 0.0, 0.0, 0.0);
            };
            mobHost.meltsSnowGolems = [this](int x, int y, int z) {  // (the game's biomes with gameplay/snow_golem_melts are those above 1.0: deserts, savannas, badlands)
                const worldgen::BiomeInfo* here = biomeAt(x, y, z);
                return here != nullptr && dimension_ == 0 && here->temperature > 1.0f;
            };
            mobHost.eatGrass = [this](int x, int y, int z) {  // EatBlockGoal.tick: short grass goes; else the grass block below turns to dirt (with mob_griefing)
                const std::string& here = registry_->type(renderer_.level().block(x, y, z)).name;
                const bool griefing = gameRuleOn("mob_griefing");
                if (here == "short_grass") {
                    if (griefing) setBlock(x, y, z, Block::Air);
                    return true;
                }
                if (registry_->type(renderer_.level().block(x, y - 1, z)).name != "grass_block") return false;
                if (griefing) {
                    if (const auto dirt = registry_->find("dirt")) setBlock(x, y - 1, z, *dirt);
                }
                return true;
            };
            mobHost.setBlock = [this](int x, int y, int z, Block b) { setBlock(x, y, z, b); };
            mobHost.stewOf = [](const std::string& flower) {  // (SuspiciousEffectHolder: what the flower's own recipe makes)
                const auto recipes = currentRecipeManager();
                const auto item = itemRegistry().find(flower), stew = itemRegistry().find("suspicious_stew"), bowl = itemRegistry().find("bowl");
                if (!recipes || !item || !stew || !bowl || *item == *bowl) return ItemStack();
                for (const ShapelessRecipe& r : recipes->shapeless()) {
                    if (r.result.item != *stew) continue;
                    for (const Ingredient& i : r.ingredients) {
                        if (i.items.size() == 1 && i.test(*item) && !flower.ends_with("_mushroom")) return r.result;
                    }
                }
                return ItemStack();
            };
            mobHost.canStay = [this](int x, int y, int z, Block b) {
                return !support_ || support_->canSurvive(b, x, y, z, [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); });
            };
            mobHost.placeSnow = [this](int x, int y, int z) {  // SnowGolem.aiStep: a layer of snow where the cell is air and snow stays
                static const std::optional<Block> snow = registry_->find("snow");
                if (!snow || !registry_->isAir(renderer_.level().block(x, y, z))) return;
                const BlockSupport::Reader at = [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); };
                if (support_ && !support_->canSurvive(*snow, x, y, z, at)) return;
                setBlock(x, y, z, *snow);
            };
            mobHost.dropExperience = [this](int points, double x, double y, double z) {
                if (gameRuleOn("mob_drops")) orbs_.award(x, y, z, points);
            };
            mobHost.catalystTakes = [this](int points, double x, double y, double z) { return catalystTakes(points, x, y, z); };
            mobHost.burnPlayer = [this](int ticks) { ignitePlayer(ticks); };
            mobHost.throwRider = [this]() { dismount(); };
            // An item in an item tag of the game's data ("sulfur_cube_swallowable"; read once).
            const auto inTag = [this](const std::string& tag, const std::string& item) {
                static std::optional<ItemTags> tags;
                if (!tags) {
                    std::string error;
                    tags = ItemTags::load(dataRoot_, itemRegistry(), error);
                }
                const auto id = itemRegistry().find(item);
                if (!id) return false;
                const auto& members = tags->items(tag);
                return std::binary_search(members.begin(), members.end(), itemId(*id));
            };
            mobHost.itemInTag = inTag;
            mobHost.cubeKinds = [this] { return readCubeKinds(); };
            mobHost.blockInTag = [tags = std::make_shared<BlockTags>(dataRoot_ / "data" / "minecraft" / "tags" / "block", *registry_), this](const char* tag, Block b) {
                return tags->contains(tag, static_cast<std::size_t>(registry_->state(b).block));
            };
            mobHost.findItem = [this, inTag](const std::string& item, double x, double y, double z, double r) -> std::optional<std::array<double, 4>> {
                std::optional<std::array<double, 4>> best;
                double bestD = r * r;
                for (const ItemEntity& e : itemEntities_.items()) {
                    if (e.stack.isEmpty() || e.pickupDelay > 0) continue;
                    if (!item.empty() && (item == "ominous_banner" ? !isOminousBanner(e.stack) : item[0] == '#' ? !inTag(item.substr(1), e.stack.type().name) : e.stack.type().name != item)) continue;
                    const double d = (e.x - x) * (e.x - x) + (e.y - y) * (e.y - y) + (e.z - z) * (e.z - z);
                    if (d < bestD) bestD = d, best = std::array<double, 4>{e.x, e.y, e.z, static_cast<double>(e.id)};
                }
                return best;
            };
            mobHost.grabItem = [this](int id) {
                ItemStack taken;
                std::erase_if(itemEntities_.items(), [&](const ItemEntity& e) {
                    if (e.id != id) return false;
                    taken = e.stack;
                    takenThrower_ = e.thrower;
                    return true;
                });
                return taken;
            };
            mobHost.takeItem = [this](int id) {
                int n = 0;
                std::erase_if(itemEntities_.items(), [&](const ItemEntity& e) {
                    if (e.id != id) return false;
                    n = e.stack.count;
                    takenThrower_ = e.thrower;
                    return true;
                });
                return n;
            };
            mobHost.freeBed = [this](int x, int y, int z) { return freeVillagerBed(x, y, z); };
            mobHost.setBedOccupied = [this](int x, int y, int z, bool occupied) {
                const Block b = renderer_.level().block(x, y, z);
                if (!registry_->type(b).name.ends_with("_bed")) return false;
                if (registry_->get(b, "occupied") != (occupied ? "true" : "false")) setBlock(x, y, z, registry_->with(b, "occupied", occupied ? "true" : "false"));
                return true;
            };
            mobHost.heartAt = [this](int x, int y, int z) { return registry_->type(renderer_.level().block(x, y, z)).name == "creaking_heart"; };
            // CreakingHeartBlockEntity.creakingHurt / spreadResin: 2 or 3 resin clumps, each on the first free side (air, or a water source:
            // waterlogged; or a clump without that face) of a pale oak log found from the heart through the logs, two steps out at most, in
            // a random order. ponytail: no particle trail from the creaking to the heart.
            mobHost.creakingHurt = [this](int hx, int hy, int hz) {
                static constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
                static constexpr const char* kFace[6] = {"down", "up", "north", "south", "west", "east"};  // (the clump's face toward the log: the opposite way)
                const auto paleLog = [&](int x, int y, int z) {
                    const std::string& n = registry_->type(renderer_.level().block(x, y, z)).name;
                    return n == "pale_oak_log" || n == "pale_oak_wood" || n == "stripped_pale_oak_log" || n == "stripped_pale_oak_wood";
                };
                const auto shuffled = [&] {
                    std::array<int, 6> order{0, 1, 2, 3, 4, 5};
                    for (int i = 5; i > 0; --i) std::swap(order[static_cast<std::size_t>(i)], order[rng_() % static_cast<unsigned>(i + 1)]);
                    return order;
                };
                const int count = 2 + static_cast<int>(rng_() % 2u);
                for (int n = 0; n < count; ++n) {
                    std::vector<std::array<int, 4>> queue{{hx, hy, hz, 0}};
                    std::set<std::array<int, 3>> seen{{hx, hy, hz}};
                    bool placed = false;
                    for (std::size_t q = 0; q < queue.size() && !placed && seen.size() <= 64; ++q) {
                        const auto [x, y, z, depth] = queue[q];
                        if (depth > 0) {  // (a log: a clump on one of its free sides)
                            for (const int d : shuffled()) {
                                const int cx = x + kStep[d][0], cy = y + kStep[d][1], cz = z + kStep[d][2];
                                const Block at = renderer_.level().block(cx, cy, cz);
                                const std::string& name = registry_->type(at).name;
                                const char* face = kFace[d ^ 1];
                                Block clump = Block::Air;
                                const auto base = registry_->find("resin_clump");
                                if (!base) return;
                                if (registry_->isAir(at)) clump = registry_->with(*base, face, "true");
                                else if (name == "water" && registry_->get(at, "level") == "0") clump = registry_->with(registry_->with(*base, face, "true"), "waterlogged", "true");
                                else if (name == "resin_clump" && registry_->get(at, face) == "false") clump = registry_->with(at, face, "true");
                                if (clump == Block::Air) continue;
                                setBlock(cx, cy, cz, clump);
                                placed = true;
                                break;
                            }
                        }
                        if (placed || depth >= 2) continue;
                        for (const int d : shuffled()) {
                            const std::array<int, 3> next{x + kStep[d][0], y + kStep[d][1], z + kStep[d][2]};
                            if (seen.count(next) == 0 && paleLog(next[0], next[1], next[2])) {
                                seen.insert(next);
                                queue.push_back({next[0], next[1], next[2], depth + 1});
                            }
                        }
                    }
                }
            };
            mobHost.pearlLanded = [this](double x, double y, double z) {  // ThrownEnderpearl.onHit: 5 % an endermite where the player was, then there, 5 damage
                if (dead_ || sleepTicks_ >= 0) return;
                if (mount_ != 0 || ridingEntity_ >= 0 || boat_) leaveVehicle();
                if (randomFloat() < 0.05f && mobSim_ && gameRuleOn("spawn_mobs")) (void)mobSim_->spawn("endermite", player_.x, player_.y, player_.z, false);
                player_.x = player_.xo = x;
                player_.y = player_.yo = y;
                player_.z = player_.zo = z;
                player_.vx = player_.vy = player_.vz = 0.0;
                player_.fallDistance = 0.0;
                playWorldSound("entity.player.teleport", SoundSource::Players, 1.0f, 1.0f);
                if (!creative()) hurt(5.0f, false, false, DamageKind::Fall);
            };
            mobHost.villagerWorks = [this](Mob& m) { villagerWorks(m); };
            mobHost.nameBlock = [this](int x, int y, int z, const std::string& name) { storages_.ensure({x, y, z}, StorageKind::Statue).data.put("CustomName", NbtTag::ofString(name)); };
            mobHost.villagerFarm = [this](int x, int y, int z, const char* block) {  // (Level.destroyBlock with drops, or the seeds' crop put down)
                if (block != nullptr) {
                    if (const auto b = registry_->find(block)) setBlock(x, y, z, *b);
                    return;
                }
                const Block broken = renderer_.level().block(x, y, z);
                if (registry_->isAir(broken)) return;
                setBlock(x, y, z, Block::Air);
                vibration(x + 0.5, y + 0.5, z + 0.5, 12, 35, false);
                particles_.blockBroken(broken, x, y, z, services_.options.particles);
                const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
                const BlockType& type = registry_->type(broken);
                playBlockSound(broken, "break", breakOrPlaceMix(type.soundVolume, type.soundPitch), SoundSource::Blocks, &where);
                if (gameRuleOn("block_drops")) collectDrop(broken, x, y, z, ItemStack(), true);
            };
            mobHost.compost = [this](int x, int y, int z, const char* item) { return compost(x, y, z, item); };
            // A copper golem's chests (Mob copperGolem): the nearest of them in the search box (inChestSearchBox), not one it skips; up to 16 of the first stack taken out; a stack put in one item at a time.
            mobHost.findChest = [this](double x, double y, double z, bool copper, const std::vector<std::array<int, 3>>& skip) -> std::optional<std::array<int, 3>> {
                std::optional<std::array<int, 3>> best;
                double bestD = 0.0;
                for (const auto& [pos, storage] : storages_.all()) {
                    const std::string& name = registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name;
                    bool full = false;
                    for (int i = 0; i < storage->items.size(); ++i) full = full || !storage->items.item(i).isEmpty();
                    if (copper ? !(name.ends_with("copper_chest") && full) : !(name == "chest" || name == "trapped_chest")) continue;
                    if (std::find(skip.begin(), skip.end(), pos) != skip.end()) continue;
                    if (!inChestSearchBox(pos, x, y, z)) continue;
                    const double dx = pos[0] + 0.5 - x, dy = pos[1] + 0.5 - y, dz = pos[2] + 0.5 - z;
                    const double d = dx * dx + dy * dy + dz * dz;
                    if (!best || d < bestD) {
                        bestD = d;
                        best = pos;
                    }
                }
                return best;
            };
            mobHost.takeFromChest = [this](int x, int y, int z) {
                BlockStorage* s = storages_.find({x, y, z});
                for (int i = 0; s != nullptr && i < s->items.size(); ++i) {
                    ItemStack& slot = s->items.item(i);
                    if (slot.isEmpty()) continue;
                    ItemStack taken = slot.copyWithCount(std::min(slot.count, 16));
                    slot.count -= taken.count;
                    if (slot.isEmpty()) slot = ItemStack();
                    return taken;
                }
                return ItemStack();
            };
            mobHost.putInChest = [this](int x, int y, int z, ItemStack& stack) {
                while (!stack.isEmpty()) {
                    ItemStack one = stack.copyWithCount(1);
                    if (!hopperInsert({x, y, z}, 1, one)) return;  // (from above, as a hopper's)
                    --stack.count;
                }
            };
            mobHost.boneMeal = [this](int x, int y, int z) { return useBoneMeal(x, y, z); };
            mobHost.mobParticles = [this](const char* type, const Mob& m, int count) {
                std::normal_distribution<double> gauss(0.0, 1.0);
                for (int i = 0; i < count; ++i) {
                    const double x = m.x + m.width * (2.0 * randomFloat() - 1.0);
                    const double y = m.y + m.height * randomFloat() + 0.5;
                    const double z = m.z + m.width * (2.0 * randomFloat() - 1.0);
                    const double xd = gauss(rng_) * 0.02;
                    const double yd = gauss(rng_) * 0.02;
                    const double zd = gauss(rng_) * 0.02;
                    particles_.spawn(type, x, y, z, xd, yd, zd);
                }
            };
            mobHost.breathPuff = [this](double x, double y, double z, double vx, double vy, double vz) {
                particles_.effect(x, y, z, vx, vy, vz, session::potionColor("dragon_breath"));
            };
            mobHost.particle = [this](const char* type, double x, double y, double z) { particles_.spawn(type, x, y, z, 0.0, 0.0, 0.0); };
            mobHost.effectOnPlayer = [this](const std::string& effect, int amplifier, int duration) {
                if (dead_ || info_.gameType == 1 || info_.gameType == 3) return;
                addEffect({effect, amplifier, duration, true});
                if (effect == "mining_fatigue") ghostTicks_ = 30;  // (ElderGuardian.customServerAiStep: its curse shows itself)
            };
            mobHost.trapBolt = [this](double x, double y, double z) { strikeLightning(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)), true); };
            mobHost.axolotlHelped = [this] {  // five seconds of regeneration more, to two minutes, and no mining fatigue
                int left = 0;
                for (const StatusEffect& e : effects_.all())
                    if (e.id == "regeneration") left = e.duration;
                if (left < 2400) addEffect({"regeneration", 0, std::min(2400, 100 + left), true});
                AdvancementContext c;
                c.is("source.entity_type", "axolotl");
                advancementEvent("effects_changed", std::move(c));
                (void)effects_.remove("mining_fatigue");
            };
            mobHost.cartOnRail = [this](int x, int y, int z) { detectorsHit_[{x, y, z}] = gameTime_; };
            mobHost.fireworkBurst = [this](const Projectile& rocket) { fireworkBurst(rocket); };
            mobHost.carryPlayer = [this](double dx, double dy, double dz) {
                const auto moved = collideAabb(renderer_.level(), player_.boundingBox(), dx, dy, dz);
                player_.x += moved[0], player_.y += moved[1], player_.z += moved[2];
            };
            mobHost.pushPlayer = [this](double dx, double dz) { player_.vx += dx, player_.vz += dz; };
            // EntitySelector.pushableBy: a team's collision rule. The two named ones do the opposite of what they say, in the game too (measured,
            // 26.4.1): pushOwnTeam keeps team mates from pushing each other, pushOtherTeams lets only them.
            mobHost.mayPush = [this](int a, int b) {
                if (scoreboard_.teams.empty() || !mobSim_) return true;
                const auto teamOf = [&](int id) -> const Team* {
                    if (id == -1) return scoreboard_.teamOf(services_.playerName);
                    const Mob* m = mobSim_->find(id);
                    return m != nullptr ? scoreboard_.teamOf(mobScoreHolder(*m)) : nullptr;
                };
                const Team* ta = teamOf(a);
                const Team* tb = teamOf(b);
                return teamsPush(ta ? ta->collisionRule : "always", tb ? tb->collisionRule : "always", ta != nullptr && ta == tb);
            };
            // ChannelingEnchantment (the enchantment's data): in a thunderstorm, a mob hit under the open sky, or a lightning rod hit with the
            // sky above it, is struck, with the trident's thunder.
            mobHost.channel = [this](double x, double y, double z, bool block) {
                if (dimension_ != 0 || weather_.thunder(1.0) <= 0.9f) return;
                const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
                if (block && registry_->type(renderer_.level().block(bx, by, bz)).name.find("lightning_rod") == std::string::npos) return;
                if ((block ? by + 1 : by) < precipitationHeight(bx, bz)) return;
                const std::vector<std::string> struck = strikeLightning(bx, block ? by + 1 : by, bz);
                if (advancementWaits("channeled_lightning")) {
                    AdvancementContext c;
                    for (const std::string& victim : struck) c.is("victims.entity_type", victim);
                    advancementEvent("channeled_lightning", std::move(c));
                }
                const std::array<double, 3> at = {x, y, z};
                playWorldSound("item.trident.thunder", SoundSource::Weather, 5.0f, 1.0f, &at);
            };
            mobHost.shotHitBlock = [this](Projectile::Kind kind, int bx, int by, int bz, const std::array<double, 3>& from, const std::array<double, 3>& to, bool fastTrident, bool byPlayer) {
                shotHitBlock(kind, bx, by, bz, from, to, fastTrident, byPlayer);
            };
            mobHost.splashPlayer = [this](const std::string& potion, double x, double y, double z, bool direct, bool lingering) {
                const int hit = seat_;
                eachPlayer([&] { splashPotion(potion, x, y, z, direct && seat_ == hit, lingering); });
            };
            mobHost.sit = [this](int seat) { if (joined_ && seat_ != seat) changeSeats(); };
            mobHost.potionOnPlayer = [this](const std::string& potion, float durationScale, float instantScale) { applyPotionScaled(potion, durationScale, instantScale, 0); };
            mobHost.surfaceY = [this](int x, int z) { return renderer_.surfaceHeight(x, z); };
            mobHost.light = [this](int x, int y, int z, int& sky, int& block) { renderer_.lightAt(x, y, z, sky, block); };
            randomSequences_.setWorldSeed(info_.seed);  // (before any stream is made: the death loot and the villagers' trades draw from them)
            mobSim_ = std::make_unique<Mobs>(std::move(mobHost), static_cast<std::uint64_t>(info_.seed));
        }
        {  // the ten crack pictures drawn on a block being dug
            std::vector<Image> stages;
            for (int i = 0; i < 10; ++i) {
                const auto bytes = resources.readBytes(ResourceLocation("minecraft", format("textures/block/destroy_stage_%d.png", i)));
                const auto image = bytes ? decodePng(*bytes) : std::nullopt;
                if (!image) {
                    stages.clear();
                    break;
                }
                stages.push_back(*image);
            }
            renderer_.setBreakImages(stages);
    steps.done("session: up to mobs and cracks");
        }
        if (!support_) falcon::log::line("plant rules: %s (plants will not pop off)\n", supportError.c_str());
        std::string bodyError;
        body_ = PlayerBodyRenderer::create(resources, resources.dataRoot(), bodyError, models_.cardReader());
    steps.done("session: body");
        if (!body_) falcon::log::line("player model: %s (F5 will not show the player)\n", bodyError.c_str());
        std::string mobError;
        mobs_ = MobRenderer::create(resources, resources.dataRoot(), mobError, models_.cardReader());
    steps.done("session: mob models");
        if (!mobs_) falcon::log::line("mobs: %s (they will not be drawn)\n", mobError.c_str());
    }
    worldgen::OverworldGenerator::ChunkMaker finished;
    if (pipeline_) finished = [pipeline = pipeline_](int x, int z, worldgen::ChunkExtras& extras) { return pipeline->generate(x, z, extras); };
    player_.canFly = info.gameType == 1 || info.gameType == 3;  // creative and spectator
    player_.spectator = info.gameType == 3;
    player_.flying = player_.spectator;
    // The world's own save: what the player changed comes back as the chunks are made, and the player stands where they left off.
    savePath_ = services.gameDir / "saves" / info.folder / "falcon_save.dat";
    // The spawn, found once for a world and kept with it, as the game's level.dat does (the search makes chunks: 20 s before a world left in the
    // Nether went on, on a New 3DS). `finished`: see startSpawnSearch.
    if (info.fromGame && info.spawn) {
        std::promise<TerrainGenerator::Spawn> known;
        known.set_value({(*info.spawn)[0], (*info.spawn)[1], (*info.spawn)[2]});
        spawnSearch_ = known.get_future();
        spawnKept_ = true;
    } else if (TerrainGenerator::Spawn kept{}; info.madeByFalcon && (std::ifstream(savePath_.parent_path() / "falcon_spawn.txt") >> kept.x >> kept.y >> kept.z)) {
        std::promise<TerrainGenerator::Spawn> known;
        known.set_value(kept);
        spawnSearch_ = known.get_future();
        spawnKept_ = true;
    } else {
        spawnSearch_ = renderer_.startSpawnSearch(std::move(finished));  // (placeAtSpawn() when found: update() waits for it, drawing)
    }
    renderer_.setEdits(edits_);
    lavaFluids_.setFizz([this](int fx, int fy, int fz) { fizzAt(fx, fy, fz); });
    if (!remote_) setUpDimensions();
    else for (int d = 1; d < 3; ++d) dims_[static_cast<std::size_t>(d)].rules = dimensionRules(dataRoot_, dimensionIds_[static_cast<std::size_t>(d)]);
    dims_[0].generator = overworld_;
    dims_[0].decorator = renderer_.decoratorPtr();
    dims_[0].pipeline = pipeline_;
    renderer_.setDraftPipeline(pipeline_);
    if (!remote_) dims_[0].game = gameChunksOf(0, biomes());
    if (!pipeline_ && dims_[0].game && !overworld_) {  // (a Superflat world of the game's)
        auto terrain = std::make_shared<const TerrainGenerator>(info.seed, info.style, &flatWorld_.settings, flatWorld_.grid);
        dims_[0].makeChunk = withLoot(0, [terrain](int x, int z, worldgen::ChunkExtras&) { return terrain->generate(x, z); });
        renderer_.setChunkMaker(dims_[0].makeChunk);
    }
    if (pipeline_) {
        dims_[0].makeChunk = withLoot(0, [pipeline = pipeline_](int x, int z, worldgen::ChunkExtras& extras) { return pipeline->generate(x, z, extras); });
        renderer_.setChunkMaker(dims_[0].makeChunk);
    }
    dims_[0].edits = edits_;
    dims_[0].visited = true;
    if (secondScreen.there()) ensureMapColors();  // (its map: read at the first tick it stood the game still for 0.9 s)
    steps.done("session: rest");
    hand_.mapTexture = [this](const ItemStack& stack) { return mapTexture(stack); };
    renderer_.setBlockExtras([this](int cx, int sy, int cz, std::vector<BlockExtra>& out) { blockExtras(cx, sy, cz, out); });
    bonusChestPending_ = info_.madeByFalcon && info_.bonusChest && !remote_ && !std::filesystem::exists(savePath_);  // (only before the first save)
    if (biomes() != nullptr && !remote_) edits_->nameBiomes(worldgen::biomeNamesOf(*biomes()));
    if (info_.fromGame) {
        loadSave();
        if (gameHasOpen(savePath_.parent_path())) addChatMessage("Minecraft has this world open: close it there first, or what you do here will not get into it");
    }
    if (info_.madeByFalcon) {
        if (!updateWorldVersion(savePath_.parent_path())) falcon::log::line("could not copy the older save or note this version in level.dat\n");
        for (const auto& [rule, value] : info_.gameRules) setGameRule(rule, value);  // (as the world was made; a save has them as they are now)
        makeSecondSeat();
        loadSave();
    }
    if (const char* start = std::getenv("FALCON_START_DIMENSION"); start != nullptr && !remote_) {  // (a test aid: begin in the Nether (1) or the End (2))
        const int d = std::atoi(start);
        double at[3] = {0, 0, 0};  // "2@x,y,z": there instead of the usual arrival point (for screenshots with --cam's yaw and pitch)
        const char* pos = std::strchr(start, '@');
        const bool placed = pos != nullptr && std::sscanf(pos + 1, "%lf,%lf,%lf", &at[0], &at[1], &at[2]) == 3;
        placeAtSpawn();  // (the way there starts from the spawn)
        if (d == 1) travelTo(1, placed ? at[0] : worldSpawn()[0] / 8.0, placed ? at[1] : 70.0, placed ? at[2] : worldSpawn()[2] / 8.0, false);
        else if (d == 2) travelTo(2, placed ? at[0] : 100.5, placed ? at[1] : 49.0, placed ? at[2] : 0.5, !placed);
    }
}

std::array<double, 3> GameSession::worldSpawn() const {
    if (!spawnGivesWay(border_, spawn_[0], spawn_[2])) return spawn_;
    // ponytail: the bare terrain's top at the centre (no trees, no water surface), where the game reads its MOTION_BLOCKING heightmap.
    const int cx = static_cast<int>(std::floor(border_.centerX)), cz = static_cast<int>(std::floor(border_.centerZ));
    return {cx + 0.5, renderer_.surfaceHeight(cx, cz) + 1.0, cz + 0.5};
}

void GameSession::placeAtSpawn() {
    if (!spawnSearch_.valid()) return;
    const TerrainGenerator::Spawn spawn = spawnSearch_.get();
    falcon::log::line("spawn found: %.1f %.1f %.1f (%s)\n", spawn.x, spawn.y, spawn.z, overworld_ ? "game generator" : "simple terrain");
    spawn_ = {spawn.x, spawn.y, spawn.z};
    if (!playerPlaced_) {
        const std::array<double, 3> at = worldSpawn();
        player_.setPosition(at[0], at[1], at[2]);
    }
}

std::string GameSession::packChat(const char* type, const std::string& sender, const std::string& content, const std::string& target) const {
    if (remote_ || !datapacks::active()) return {};
    const auto json = datapacks::read(datapacks::in(dataRoot_ / "data" / "minecraft" / "chat_type", type));
    if (!json) return {};
    return decorateChat(*json, [this](const std::string& key) { return services_.language.get(key); }, sender, content, target);
}

GameSession::~GameSession() {
    std::optional<SlowPart> waiting(std::in_place, "leaving: what was begun");
    if (trip_.ready.valid()) trip_.ready.wait();  // (its thread reads into this session)
    mapWorkStops_ = true;
    if (mapSearch_) mapSearch_->found.wait();  // ponytail: a search begun is ended first, seconds on a console
    for (const MapPreview& p : mapPreviews_)
        if (p.made.valid()) p.made.wait();
    for (const DimensionState& d : dims_)
        if (d.pipeline) d.pipeline->stopAhead();
    try {
        placeAtSpawn();  // (the search still running uses this session's renderer, and the save wants the spawn)
    } catch (const std::exception& e) {
        falcon::log::line("spawn search: %s\n", e.what());
    }
    waiting.reset();
    gItemCooldown = nullptr;
    for (const AmbientLoop& l : ambientLoops_) services_.sounds.stop(l.voice);  // (the world's ambience goes with it)
    if (remote_) net::setComponentTranslator(nullptr);
    if (ready_) addStat("custom/leave_game");
    const SlowPart saving("leaving: the save");
    std::vector<SavedPart> parts;
    if (save(false, info_.fromGame && !remote_ ? &parts : nullptr) && !parts.empty()) writeIntoGame(parts);
}

// What was changed goes into the game's own files. All that is kept for it is in falcon_save.dat by now: if this fails, or the console is switched off, it is
// written the next time the world is left.
void GameSession::writeIntoGame(std::vector<SavedPart>& parts) try {
    const auto began = std::chrono::steady_clock::now();
    GameWorldWrite job;
    job.world = savePath_.parent_path(), job.dataRoot = dataRoot_, job.info = &info_, job.registry = registry_.get(), job.account = services_.playerUuid;
    if (gameHasOpen(job.world)) return log::line("the game's world: Minecraft has it open, nothing is written into it\n");
    job.progress = onWritingBack;
    job.playerIn = dimensionId(dead_ ? 0 : dimension_);
    // The chunks that are in are done already; the rest of the memory goes back.
    std::map<ChunkPos, std::shared_ptr<const Chunk>, decltype([](ChunkPos a, ChunkPos b) { return a.x != b.x ? a.x < b.x : a.z < b.z; })> loaded;
    const auto keep = [&](ChunkPos at) {
        if (auto chunk = renderer_.level().chunkShared(at)) loaded.emplace(at, std::move(chunk));
    };
    for (const ChunkPos at : edits_->chunksChanged()) keep(at);
    for (const auto& [pos, storage] : storages_.all()) keep({chunkOf(pos[0]), chunkOf(pos[2])});
    storages_.clear();
    renderer_.leaveDimension();
    int awake = dimension_;
    for (SavedPart& p : parts) {
        const DimensionState& dim = dims_[static_cast<std::size_t>(p.dimension)];
        if (!dim.game) continue;
        job.parts.push_back({dimensionId(p.dimension), p.dimension, dim.game, &p.save, p.edits.get(), [this, &loaded, &awake, d = p.dimension](int x, int z, worldgen::ChunkExtras& extras) -> std::shared_ptr<const Chunk> {
            if (const auto it = loaded.find({x, z}); d == dimension_ && it != loaded.end()) return it->second;
            const DimensionState& in = dims_[static_cast<std::size_t>(d)];
            if (awake != d) {  // (one dimension's generator at a time, as on a trip: readForTrip)
                if (const auto& other = dims_[static_cast<std::size_t>(awake)].pipeline) other->park(), other->finishParking(), other->release();
                awake = d;
                std::string error;
                if (in.pipeline && !in.pipeline->wake(error)) return nullptr;
            }
            return in.bareChunk ? in.bareChunk(x, z, extras) : nullptr;
        }});
    }
    if (job.parts.empty() || job.parts.front().dimension != 0) return;
    const GameWorldWritten done = writeGameWorld(job);
    const int ms = static_cast<int>(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
    log::line("the game's world: %d chunks written (%d made for it), %d blocks changed, %d entities in %d chunks, %d ms%s%s\n", done.chunks, done.made, done.blocks, done.entities, done.entityChunks, ms,
              done.error.empty() ? "" : "; stopped: ", done.error.c_str());
} catch (const std::exception& e) {
    log::line("the game's world: not written: %s\n", e.what());
}

// What loadSave() puts back: the player (where they stood, what they carried and how they were), and the items lying about. The block edits are read into
// `edits_` and applied by the renderer to every chunk it makes.
void GameSession::loadSave() {
    WorldSave saved;
    std::string error;
    bool ours = readWorldSave(savePath_, saved, *edits_, *registry_, error);
    if (info_.fromGame) {
        const std::filesystem::path world = savePath_.parent_path();
        ExchangeNote note = readExchangeNote(world);
        if (ours && gamePlayedSince(world, note, saved.gameTime)) {  // (what Firecrest had is in the game's files, or is of before)
            log::line("the game's world: Minecraft has played it since: its files count\n");
            std::error_code ec;
            for (int d = 0; d < static_cast<int>(dims_.size()); ++d) {
                const std::filesystem::path file = d == 0 ? savePath_ : dimensionSavePath(d);
                if (std::filesystem::exists(file, ec)) replaceFile(file, std::filesystem::path(file).replace_extension(".before"), ec);
                std::filesystem::remove(file.parent_path() / (file.filename().string() + "_old"), ec);  // (readWorldSave falls back on it)
            }
            std::filesystem::remove(world / "falcon_exchange.dat", ec);
            edits_->clear();
            saved = WorldSave(), ours = false, note = readExchangeNote(world);
        }
        if (!note.there) note.there = true, (void)writeExchangeNote(world, note);  // (how it was found)
    }
    if (!ours) {
        if (!error.empty()) falcon::log::line("%s: starting from the %s\n", error.c_str(), info_.fromGame ? "game's own" : "spawn");
        if (!info_.fromGame) return;
        GameSave theirs = readGameSave(savePath_.parent_path(), info_, services_.playerUuid);  // (as the game left it)
        saved = std::move(theirs.save);
        for (int d = 0; saved.hasPlayer && d <= static_cast<int>(dims_.size()); ++d) {
            saved.dimension = d;  // (none of ours: one past the last)
            if (d < static_cast<int>(dims_.size()) && dimensionId(d) == theirs.dimension) break;
        }
        GameEntities along;  // (what they rode, what sat on their shoulder: beside them)
        for (NbtTag& e : theirs.along.items) {
            const auto dbl = [](double v) { NbtTag t; t.type = NbtTag::Type::Double, t.real = v; return t; };
            e.put("Pos", NbtTag::ofList({dbl(saved.player.x), dbl(saved.player.y), dbl(saved.player.z)}));
        }
        gameTime_ = saved.gameTime;
        takeOverEntities(theirs.along, entityContext(), along);
        if (!along.mobs.items.empty() && saved.dimension < static_cast<int>(dims_.size())) {
            NbtTag& in = saved.dimension == 0 ? saved.mobs : dims_[static_cast<std::size_t>(saved.dimension)].mobs;
            in = NbtTag::compound().put("mobs", std::move(along.mobs));
        }
    }
    if (dims_[0].game) dims_[0].game->takenFromNbt(saved.taken), dims_[0].game->entitiesTakenFromNbt(saved.takenMobs);
    falcon::log::line("loaded the save: %zu edited blocks in %zu chunks, %zu items lying about\n", edits_->size(), edits_->chunkCount(), saved.items.size());
    if (saved.hasPlayer) {
        spreadPending_ = false;
        playerPlaced_ = true;
        const SavedPlayer& p = saved.player;
        if (p.gameType >= 0 && p.gameType != info_.gameType) setGameType(p.gameType);
        playerTags_ = p.tags;
        recipes_ = {p.recipes.begin(), p.recipes.end()};
        recipeBook_ = p.recipeBook;
        player_.setPosition(p.x, p.y, p.z);
        player_.yaw = player_.yawO = p.yaw;
        player_.pitch = player_.pitchO = p.pitch;
        player_.flying = p.flying && player_.canFly;
        vitals_.health = std::clamp(p.health, 1.0f, vitals_.maxHealth);
        vitals_.food = p.food;
        vitals_.saturation = p.saturation;
        vitals_.level = p.level;
        vitals_.progress = p.progress;
        lastHealthShown_ = displayHealth_ = static_cast<int>(std::ceil(vitals_.health));
        for (const auto& [slot, stack] : p.inventory) {
            if (slot >= 0 && slot < Inventory::kSize) inventory_.item(slot) = stack;
        }
        inventory_.setSelected(p.selectedSlot);
    }
    for (const ItemEntity& e : saved.items) placeKept(e);
    storages_.fromNbt(saved.containers);
    wantHeadSkins();
    mapsFromNbt(saved.maps);
    frames_.clear(), paintings_.clear();
    framesFromNbt(saved.frames);
    paintingsFromNbt(saved.paintings);
    weather_.fromNbt(saved.weather);
    if (saved.weather.type == NbtTag::Type::Compound && saved.weather.get("WanderingTraderSpawnDelay") != nullptr) {  // (level.dat keeps them beside the weather)
        traderSpawnDelay_ = static_cast<int>(saved.weather.getInt("WanderingTraderSpawnDelay"));
        traderSpawnChance_ = static_cast<int>(saved.weather.getInt("WanderingTraderSpawnChance", 25));
        ticksSinceRest_ = static_cast<int>(saved.weather.getInt("TimeSinceRest", 0));
        warningLevel_ = std::clamp(static_cast<int>(saved.weather.getInt("WardenWarningLevel", 0)), 0, 4);
        warningCooldown_ = static_cast<int>(saved.weather.getInt("WardenCooldown", 0));
        warningDecay_ = static_cast<int>(saved.weather.getInt("WardenTicksSinceWarning", 0));
        patrolTimer_ = static_cast<int>(saved.weather.getInt("PatrolSpawnDelay", patrolTimer_));
        vaultsUsed_.clear();
        trialSpawners_.clear();
        if (const NbtTag* trials = saved.weather.get("TrialSpawners"); trials != nullptr) trialSpawnersFromNbt(*trials);
        if (const NbtTag* used = saved.weather.get("VaultsUsed"); used != nullptr) {
            for (std::size_t k = 0; k + 2 < used->items.size(); k += 3) {
                vaultsUsed_.insert({static_cast<int>(used->items[k].integer), static_cast<int>(used->items[k + 1].integer), static_cast<int>(used->items[k + 2].integer)});
            }
        }
        enchantmentSeed_ = static_cast<std::int32_t>(saved.weather.getInt("EnchantmentSeed"));
        if (saved.weather.get("BedX") != nullptr) {
            bedSpawn_ = std::array<int, 3>{static_cast<int>(saved.weather.getInt("BedX")), static_cast<int>(saved.weather.getInt("BedY")), static_cast<int>(saved.weather.getInt("BedZ"))};
            anchorSpawn_ = saved.weather.getInt("BedAnchor") != 0;
        }
        if (saved.weather.get("DeathX") != nullptr) {
            lastDeath_ = std::array<int, 3>{static_cast<int>(saved.weather.getInt("DeathX")), static_cast<int>(saved.weather.getInt("DeathY")), static_cast<int>(saved.weather.getInt("DeathZ"))};
            lastDeathDimension_ = static_cast<int>(saved.weather.getInt("DeathDimension"));
        }
    }
    travellersFromNbt(saved.weather.get("Travellers"));
    if (const NbtTag* second = saved.weather.get("Player2")) second_ = *second;
    if (const NbtTag* board = saved.weather.get("Scoreboard")) scoreboard_.fromNbt(*board);
    if (const NbtTag* sequences = saved.weather.get("RandomSequences")) randomSequences_.fromNbt(*sequences);
    if (const NbtTag* commands = saved.weather.get("Commands")) {
        cmd_.fromNbt(*commands);
        if (!cmd_.attributes.empty()) attributesChanged(0);
    }
    if (const NbtTag* bars = saved.weather.get("Bossbars")) {  // (CustomBossEvents: Falcon keeps them beside the scoreboard)
        bossbars_.clear();
        for (const NbtTag& t : bars->items) {
            CustomBossbar b;
            b.id = t.getString("id"), b.name = t.getString("Name"), b.color = t.getString("Color", "white"), b.style = t.getString("Overlay", "progress");
            b.value = static_cast<int>(t.getInt("Value")), b.max = static_cast<int>(t.getInt("Max", 100)), b.visible = t.getBool("Visible", true), b.player = t.getBool("Player");
            bossbars_.push_back(std::move(b));
        }
    }
    border_.fromNbt(saved.border);
    raidFromNbt(saved.raid);
    inhabited_.clear();
    for (std::size_t i = 0; i + 3 < saved.inhabited.numbers.size(); i += 4) {
        const auto& n = saved.inhabited.numbers;
        inhabited_[{static_cast<int>(n[i]), static_cast<int>(n[i + 1]), static_cast<int>(n[i + 2])}] = static_cast<int>(n[i + 3]);
    }
    if (saved.storage.type == NbtTag::Type::Compound) commandStorage_ = saved.storage;
    effects_.fromNbt(saved.effects);
    refreshMaxHealth();
    if (saved.hasPlayer) vitals_.health = std::clamp(saved.player.health, 1.0f, vitals_.maxHealth);  // (a health boost's extra hearts are there only now)
    for (const auto& [slot, stack] : saved.enderChest) enderChest_.item(slot) = stack;
    for (const auto& [rule, value] : saved.gameRules) {  // /gamerule settings come back and take effect again
        gameRules_[rule] = value;
        applyGameRule(rule, value);
    }
    if (saved.difficulty >= 0 && saved.difficulty <= 3) difficulty_ = saved.difficulty;
    stats_ = saved.stats;
    advancements_.insert(saved.advancements.begin(), saved.advancements.end());
    if (mobSim_ && saved.mobs.type == NbtTag::Type::Compound) mobSim_->fromNbt(saved.mobs);
    if (const NbtTag* o = saved.mobs.type == NbtTag::Type::Compound ? saved.mobs.get("XpOrbs") : nullptr; o != nullptr) orbs_.fromNbt(*o);
    redstoneFromNbt(&saved.mobs);
    catalystsFromNbt(saved.mobs);
    dayTime_ = saved.dayTime >= 0 ? saved.dayTime : daycycle::kNoon;  // (a world from before there was a clock was always noon)
    gameTime_ = saved.gameTime;
    lootInbox_->who = entityContext();
    dragonStarted_ = saved.dragonState >= 1;
    dragonDead_ = saved.dragonState >= 2;
    seenCredits_ = saved.seenCredits;
    dragonGatewaysUsed_ = saved.dragonGateways;
    pendingSpikes_ = static_cast<unsigned>(saved.dragonPillars);
    {
        const std::lock_guard<std::mutex> lock(gatewayExits_->mutex);
        for (const auto& g : saved.gatewayExits) gatewayExits_->byPos[{g[0], g[1], g[2]}] = {{g[3], g[4], g[5]}, false, true};
    }
    if (dragonDead_) {
        if (dragonGatewaysUsed_ == 0) dragonGatewaysUsed_ = 1;  // (a save from before gateways were counted: its dragon died, so one is due)
        pendingGatewayPos_ = endGatewayRingPos(info_.seed, dragonGatewaysUsed_);
        pendingGateway_ = true;  // (made again if it is broken or was never in; tickPendingGateway finds out)
    }
    if (saved.dimension >= 1 && saved.hasPlayer) {  // (back in the dimension the player was in)
        if (saved.dimension < static_cast<int>(dims_.size()) && dims_[static_cast<std::size_t>(saved.dimension)].present) {
            bookTrip(saved.dimension, saved.player.x, saved.player.y, saved.player.z, false);
        } else {
            playerPlaced_ = false;  // (its pack is off: to the world's spawn, and what was left there stays in its file)
            addChatMessage("The dimension you were in is not there any more: you are at the spawn");
        }
    }
}

bool GameSession::save(bool aside, std::vector<SavedPart>* kept) try {
    static const bool forced = std::getenv("FALCON_SAVE") != nullptr;  // (test runs do not save unless asked to)
    if (!ready_ || !info_.keepsSave() || (!forced && (!savingEnabled_ || pinnedPose_))) return true;
    const FramePart part(FramePart::kSave);
    if (savingAside_.valid()) savingAside_.wait(), savingAside_ = {};  // (two never write the same file. update() begins none while one is under way)
    std::optional<SlowPart> gathering(std::in_place, "save: gathering");
    std::vector<SavedPart> parts;
    const Seated first(*this, 0);
    WorldSave out;
    out.hasPlayer = true;
    SavedPlayer& p = out.player;
    // A player who is dead when the world is left starts again at the spawn with full health, as after Respawn.
    p.x = dead_ ? worldSpawn()[0] : player_.x;
    p.y = dead_ ? worldSpawn()[1] : player_.y;
    p.z = dead_ ? worldSpawn()[2] : player_.z;
    p.yaw = player_.yaw;
    p.pitch = player_.pitch;
    p.flying = player_.flying;
    p.health = dead_ ? vitals_.maxHealth : vitals_.health;
    p.food = dead_ ? 20 : vitals_.food;
    p.saturation = vitals_.saturation;
    p.level = vitals_.level;
    p.progress = vitals_.progress;
    p.selectedSlot = inventory_.selected;
    p.gameType = info_.gameType;
    p.tags = playerTags_;
    p.recipes.assign(recipes_.begin(), recipes_.end());
    p.recipeBook = recipeBook_;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        if (!inventory_.item(slot).isEmpty()) p.inventory.emplace_back(slot, inventory_.item(slot));
    }
    stashDimension();  // (what is lying about and walking now goes into its dimension's own part)
    // (Those of the dimension the player is in are made anew each time: moved, not copied, or they stay in memory from one save to the next.)
    const auto partOf = [this](int d, NbtTag DimensionState::*what) {
        DimensionState& dim = dims_[static_cast<std::size_t>(d)];
        return d == dimension_ && mobSim_ ? std::exchange(dim.*what, NbtTag()) : dim.*what;
    };
    out.items = dims_[0].items;
    out.containers = partOf(0, &DimensionState::containers);
    paintMapPreviews(std::numeric_limits<int>::max());  // (a preview half asked for is not saved)
    out.maps = mapsToNbt();
    out.frames = framesToNbt();
    out.paintings = paintingsToNbt();
    for (int slot = 0; slot < enderChest_.size(); ++slot) {
        if (!enderChest_.item(slot).isEmpty()) out.enderChest.emplace_back(slot, enderChest_.item(slot));
    }
    out.gameRules = gameRules_;
    out.difficulty = difficulty_;
    out.stats = stats_;
    out.advancements.assign(advancements_.begin(), advancements_.end());
    out.dayTime = dayTime_;
    out.weather = weather_.toNbt();
    if (out.weather.type == NbtTag::Type::Compound) {
        out.weather.put("RandomSequences", randomSequences_.toNbt());
        out.weather.put("WanderingTraderSpawnDelay", NbtTag::ofInteger(NbtTag::Type::Int, traderSpawnDelay_));
        out.weather.put("WanderingTraderSpawnChance", NbtTag::ofInteger(NbtTag::Type::Int, traderSpawnChance_));
        out.weather.put("EnchantmentSeed", NbtTag::ofInteger(NbtTag::Type::Int, enchantmentSeed_));  // (Falcon's place for it: the game keeps XpSeed in the player)
        out.weather.put("TimeSinceRest", NbtTag::ofInteger(NbtTag::Type::Int, ticksSinceRest_));
        out.weather.put("WardenWarningLevel", NbtTag::ofInteger(NbtTag::Type::Int, warningLevel_));
        out.weather.put("WardenCooldown", NbtTag::ofInteger(NbtTag::Type::Int, warningCooldown_));
        out.weather.put("WardenTicksSinceWarning", NbtTag::ofInteger(NbtTag::Type::Int, warningDecay_));
        out.weather.put("PatrolSpawnDelay", NbtTag::ofInteger(NbtTag::Type::Int, patrolTimer_));
        if (NbtTag trials = trialSpawnersToNbt(); !trials.items.empty()) out.weather.put("TrialSpawners", std::move(trials));
        if (!vaultsUsed_.empty()) {
            std::vector<NbtTag> used;
            for (const auto& v : vaultsUsed_) {
                for (const int c : v) used.push_back(NbtTag::ofInteger(NbtTag::Type::Int, c));
            }
            out.weather.put("VaultsUsed", NbtTag::ofList(std::move(used)));
        }
        if (bedSpawn_) {  // (Falcon's place for it: the game keeps the respawn point in the player)
            out.weather.put("BedX", NbtTag::ofInteger(NbtTag::Type::Int, (*bedSpawn_)[0]));
            out.weather.put("BedY", NbtTag::ofInteger(NbtTag::Type::Int, (*bedSpawn_)[1]));
            out.weather.put("BedZ", NbtTag::ofInteger(NbtTag::Type::Int, (*bedSpawn_)[2]));
            out.weather.put("BedAnchor", NbtTag::ofInteger(NbtTag::Type::Int, anchorSpawn_ ? 1 : 0));
        }
        if (lastDeath_) {  // (Falcon's place for it too: the game keeps LastDeathLocation in the player)
            out.weather.put("DeathX", NbtTag::ofInteger(NbtTag::Type::Int, (*lastDeath_)[0]));
            out.weather.put("DeathY", NbtTag::ofInteger(NbtTag::Type::Int, (*lastDeath_)[1]));
            out.weather.put("DeathZ", NbtTag::ofInteger(NbtTag::Type::Int, (*lastDeath_)[2]));
            out.weather.put("DeathDimension", NbtTag::ofInteger(NbtTag::Type::Int, lastDeathDimension_));
        }  // (Falcon's: the game keeps it in the player's stats)
        if (!travellers_.empty()) out.weather.put("Travellers", travellersToNbt());
        if (joined_) {
            const Seated second(*this, 1);
            second_ = secondToNbt();
        }
        if (second_.type == NbtTag::Type::Compound) out.weather.put("Player2", second_);
        out.weather.put("Scoreboard", scoreboard_.toNbt());
        (void)stopwatchClock();
        if (NbtTag commands = cmd_.toNbt(); !commands.fields.empty()) out.weather.put("Commands", std::move(commands));
        std::vector<NbtTag> bars;
        for (const CustomBossbar& b : bossbars_) {
            NbtTag t = NbtTag::compound();
            t.put("id", NbtTag::ofString(b.id)).put("Name", NbtTag::ofString(b.name)).put("Color", NbtTag::ofString(b.color)).put("Overlay", NbtTag::ofString(b.style));
            t.put("Value", NbtTag::ofInteger(NbtTag::Type::Int, b.value)).put("Max", NbtTag::ofInteger(NbtTag::Type::Int, b.max));
            t.put("Visible", NbtTag::ofBool(b.visible)).put("Player", NbtTag::ofBool(b.player));
            bars.push_back(std::move(t));
        }
        if (!bars.empty()) out.weather.put("Bossbars", NbtTag::ofList(std::move(bars)));  // (Falcon's place for it: the game has data/scoreboard.dat)
    }
    out.border = border_.toNbt();
    out.raid = raidToNbt();
    if (!inhabited_.empty()) out.inhabited.type = NbtTag::Type::IntArray;
    for (const auto& [at, ticks] : inhabited_) out.inhabited.numbers.append({at[0], at[1], at[2], ticks});
    const auto takenIn = [this](int d) {  // (a chest whose loot is still to be rolled is not ours yet)
        std::unordered_set<ChunkPos, ChunkPosHash> waiting;
        if (d == dimension_)
            for (const auto& [l, waited] : pendingLoot_) waiting.insert({chunkOf(l.x), chunkOf(l.z)});
        const auto& game = dims_[static_cast<std::size_t>(d)].game;
        return game ? game->takenToNbt(waiting) : NbtTag();
    };
    out.taken = takenIn(0);
    if (dims_[0].game) out.takenMobs = dims_[0].game->entitiesTakenToNbt();
    out.storage = commandStorage_;
    out.effects = effects_.toNbt();
    out.mobs = partOf(0, &DimensionState::mobs);
    out.dimension = dead_ ? 0 : dimension_;
    out.dragonState = dragonDead_ ? 2 : dragonStarted_ ? 1 : 0;
    out.seenCredits = seenCredits_;
    out.dragonGateways = dragonGatewaysUsed_;
    out.dragonPillars = static_cast<int>(pendingSpikes_);
    {
        const std::lock_guard<std::mutex> lock(gatewayExits_->mutex);
        for (const auto& [at, exit] : gatewayExits_->byPos)
            if (exit.made) out.gatewayExits.push_back({at[0], at[1], at[2], exit.exit[0], exit.exit[1], exit.exit[2]});
    }
    out.gameTime = gameTime_;
    if (!spawnKept_) spawnKept_ = static_cast<bool>(std::ofstream(savePath_.parent_path() / "falcon_spawn.txt") << format("%.3f %.3f %.3f\n", spawn_[0], spawn_[1], spawn_[2]) << std::flush);
    parts.push_back({"world", savePath_, std::move(out), dims_[0].edits, 0});
    for (int d = 1; d < static_cast<int>(dims_.size()); ++d) {  // the other dimensions, where the player has been
        const DimensionState& dim = dims_[static_cast<std::size_t>(d)];
        if (!dim.visited || !dim.edits) continue;
        WorldSave other;
        other.items = dim.items;
        other.containers = partOf(d, &DimensionState::containers);
        other.mobs = partOf(d, &DimensionState::mobs);
        other.taken = takenIn(d);
        if (dim.game) other.takenMobs = dim.game->entitiesTakenToNbt();
        if (std::error_code ec; d > 2) std::filesystem::create_directories(dimensionSavePath(d).parent_path(), ec);
        parts.push_back({d == 1 ? "Nether" : d == 2 ? "End" : "a pack's dimension", dimensionSavePath(d), std::move(other), dim.edits, d});
    }
    if (aside) {
        for (SavedPart& p : parts) p.edits = std::make_shared<WorldEdits>(*p.edits);  // (the player goes on building)
    }
    lastSaveTicks_ = playerAgeTicks_, saveNoteUntil_ = -1.0;
    const auto held = std::make_shared<std::vector<SavedPart>>(std::move(parts));
    auto write = [parts = std::shared_ptr<const std::vector<SavedPart>>(held), registry = registry_, edited = edits_->size(), chunks = edits_->chunkCount()] {
        bool all = true;
        for (const SavedPart& p : *parts) {
            std::string error;
            try {
                error = writeWorldSave(p.file, p.save, *p.edits, *registry);
            } catch (const std::exception& e) {  // (out of memory: the last save is still whole, as the new one is put in its place when done)
                error = e.what();
            }
            if (error.empty()) continue;
            falcon::log::line("could not save the %s: %s\n", p.name, error.c_str());
            all = false;
        }
        if (all) falcon::log::line("saved the world: %zu edited blocks in %zu chunks\n", edited, chunks);
        return all;
    };
    gathering.reset();
    if (aside) {
        try {
#ifdef __3DS__
            savingAside_ = saver_.ask(write);
#else
            savingAside_ = std::async(std::launch::async, write);
#endif
            return true;
        } catch (const std::system_error&) {  // (no thread to be had: here, then)
        }
    }
    const bool saved = write();
    const std::int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    if (info_.madeByFalcon && !noteWorldPlayed(savePath_.parent_path(), {now, info_.gameType, difficulty_, info_.allowCommands, gameRules_})) falcon::log::line("could not note in level.dat how the world was left\n");
    if (!saved) lastSaveTicks_ = playerAgeTicks_ - 5400.0;
    if (kept != nullptr) *kept = std::move(*held);
    return saved;
} catch (const std::bad_alloc&) {  // (the Wii: it ended the game. The last save is still whole, as the new one is put in its place when done)
    falcon::log::line("could not save the world: out of memory (tried again in 30 s)\n");
    lastSaveTicks_ = playerAgeTicks_ - 5400.0;
    return false;
}

double GameSession::saveEvery() {
    static const double every = [] { const char* e = std::getenv("FALCON_SAVE_EVERY"); return e != nullptr ? std::atof(e) : 6000.0; }();  // (for tests)
    return every;
}

// How far the world is drawn now: with the 3D slider up no further than the 3D Distance option, while the chunks beyond stay loaded.
int GameSession::shownDistance() const {
    const int whole = renderDistance(), in3d = services_.options.distanceIn3d;
    return frustumMargin > 0.0f && in3d > 0 ? std::min(whole, in3d) : whole;
}

int GameSession::renderDistance() const {
    return std::clamp(services_.options.renderDistance, kMinRenderDistance, GameOptions::maxRenderDistance());
}

std::string GameSession::describe() const {
    static const char* const kModes[] = {"survival", "creative", "adventure", "spectator"};
    const RenderStats rs = renderer_.stats();
    char buffer[480];
    std::snprintf(buffer, sizeof(buffer), "world '%s' (seed %lld), %s, game mode %s, %s at %.1f %.1f %.1f, render distance %d, %d chunks loaded, %d jobs waiting, %.0f fps", info_.name.c_str(),
                  static_cast<long long>(info_.seed), dimensionId(dimension_).c_str(), kModes[std::clamp(info_.gameType, 0, 3)], ready_ ? "playing" : "loading", player_.x, player_.y, player_.z,
                  renderDistance(), rs.chunksLoaded, rs.jobsWaiting, fps_);
    return buffer;
}

bool GameSession::isDown(const char* action) const {
    // FALCON_TEST_WALK=1: forward and jump are held once the world is ready (a test aid: new chunks keep coming, as when walking).
    static const bool testWalk = std::getenv("FALCON_TEST_WALK") != nullptr;
    if (testWalk && ready_ && (std::strcmp(action, "key.forward") == 0 || std::strcmp(action, "key.jump") == 0)) return true;
    // FALCON_TEST_PRESS=key.use@100;key.attack@140: that action is held for four ticks from that tick of the player's age (a test aid: clicks in a script).
    static const char* const testPress = std::getenv("FALCON_TEST_PRESS");
    for (const char* at = testPress; at != nullptr && *at != 0;) {
        const std::size_t n = std::strlen(action);
        const double since = std::strncmp(at, action, n) == 0 && at[n] == '@' ? playerAgeTicks_ - std::atof(at + n + 1) : -1.0;
        if (since >= 0.0 && since < 4.0) return true;
        const char* next = std::strchr(at, ';');
        at = next != nullptr ? next + 1 : nullptr;
    }
    const std::size_t index = keyMappingIndex(action);
    if (index >= kKeyMappingCount) return false;
    const KeyId key = services_.options.keyBindings.key(index);
    if (key.isUnbound()) return false;
    if (seat_ != 0) {
        const auto code = static_cast<std::size_t>(std::max(0, key.code));
        return key.type == KeyId::Type::Keyboard ? code < secondPad.keys.size() && secondPad.keys[code] : code < secondPad.buttons.size() && secondPad.buttons[code];
    }
    return key.type == KeyId::Type::Keyboard ? window_.keyDown(key.code) : window_.mouseDown(key.code);
}

Camera GameSession::camera() const {
    Camera c;
    // Between two ticks the camera is between the player's last two positions, and its eye height eases when crouching.
    const auto eye = player_.cameraPosition(partialTick_);
    c.x = eye[0];
    c.y = eye[1];
    c.z = eye[2];
    // The mouse moves the view at once, between ticks too; a rider's view also turns with a boat, eased between two ticks (LocalPlayer.getViewYRot).
    const float yaw = mount_ != 0 || riding() ? player_.yawO + (player_.yaw - player_.yawO) * static_cast<float>(partialTick_) : player_.yaw;
    c.look = {yaw, player_.pitch};
    const auto bed = sleepTicks_ >= 0 ? bedFacing(registry_->get(renderer_.level().block(sleepBed_[0], sleepBed_[1], sleepBed_[2]), "facing")) : std::nullopt;
    if (sleepTicks_ >= 0) {  // (Camera.setup for a sleeper: the low eyes of the sleeping pose, 0.3 up, looking level toward the foot of the bed)
        c.y = player_.y + kSleepCameraUp;  // ponytail: the eye height jumps rather than easing down
        if (bed && perspective_ == 0) c.look = {bed->cameraYaw, 0.0f};
    }
    c.fov = static_cast<float>(services_.options.fov) * (fovModifierO_ + (fovModifier_ - fovModifierO_) * static_cast<float>(partialTick_));
    if (services_.options.bobView && !pinnedPose_ && sleepTicks_ < 0) {
        const ViewBob bob = player_.viewBob(partialTick_);
        c.bobX = bob.x;
        c.bobY = bob.y;
        c.bobRollDegrees = bob.rollDegrees;
        c.bobPitchDegrees = bob.pitchDegrees;
    }
    // GameRenderer.renderLevel: nausea and a portal squeeze the view along an axis that turns.
    const float sway = std::max(static_cast<float>(nausea_) / 150.0f, portalOverlay(static_cast<float>(partialTick_)));
    if (const float f = sway * static_cast<float>(services_.options.screenEffectScale * services_.options.screenEffectScale); f > 0.0f && !pinnedPose_) {
        const float g = 5.0f / (f * f + 5.0f) - f * 0.04f;
        c.swayStretch = 1.0f / (g * g);
        c.swayDegrees = static_cast<float>(std::fmod((playerAgeTicks_ + partialTick_) * (nausea_ > 0 ? 7.0 : 20.0), 360.0));
    }
    // GameRenderer.bobHurt: a hit tips the view to one side and back over half a second.
    if (hurtTime_ > 0) {
        const float left = std::max(0.0f, static_cast<float>(hurtTime_) - static_cast<float>(partialTick_)) / 10.0f;
        const float tilt = std::sin(left * left * left * left * 3.1415927f) * 14.0f * static_cast<float>(services_.options.damageTiltStrength);
        c.bobRollDegrees += hurtDirection_ == 0.0f ? -tilt : tilt;
    }
    // F5 (Camera.setup): from behind or in front, four blocks away along the view, brought closer where a block would be in the way (the nearest
    // hit of eight rays from the corners of a small box round the eye); in front the camera looks back at the player.
    if (perspective_ != 0 && ready_) {
        const bool front = perspective_ == 2;
        const Look look{front ? yaw + 180.0f : yaw, front ? -player_.pitch : player_.pitch};
        const auto forward = look.forward();
        // (the attributes camera_distance and scale; a server sends its own)
        const auto sent = remote_ ? serverAttributes_.find("camera_distance") : serverAttributes_.end();
        double distance = std::clamp(!remote_ ? equipment_.apply(Attribute::CameraDistance, 4.0) : sent != serverAttributes_.end() ? sent->second : 4.0, 0.0, 32.0) * player_.attributes.scale;
        for (int i = 0; i < 8; ++i) {
            const std::array<double, 3> from = {c.x + ((i & 1) * 2 - 1) * 0.1, c.y + (((i >> 1) & 1) * 2 - 1) * 0.1, c.z + (((i >> 2) & 1) * 2 - 1) * 0.1};
            if (const auto hit = raycastBlocks(renderer_.level(), from, {-forward[0], -forward[1], -forward[2]}, distance)) distance = std::min(distance, hit->distance);
        }
        c.x -= forward[0] * distance;
        c.y -= forward[1] * distance;
        c.z -= forward[2] * distance;
        c.look = look;
    }
    return c;
}

// Online the crosshair stays in the middle, where the server expects the aim, unless the server is Falcon's own.
bool GameSession::aimsFree() const {
    return freeAim && perspective_ == 0 && sleepTicks_ < 0 && (!remote_ || remote_->serverBrand().starts_with("falcon"));
}

Look GameSession::aimLook() const {
    const Look look{player_.yaw, player_.pitch};
    if (!aimsFree()) return look;
    const auto [width, height] = viewSize(framebufferWidth_, framebufferHeight_);
    const float aspect = static_cast<float>(width) / static_cast<float>(std::max(1, height));
    Look aim = lookThrough(look, aimX, aimY, camera().fov, aspect);
    aim.pitch = std::clamp(aim.pitch, -90.0f, 90.0f);
    return aim;
}

void GameSession::teleport(double x, double y, double z, float yaw, float pitch) {
    playerPlaced_ = true;
    spreadPending_ = false;  // (nor does the spread round the spawn)
    player_.setPosition(x, y, z);
    player_.yaw = player_.yawO = yaw;
    player_.pitch = player_.pitchO = pitch;
    player_.canFly = true;
    player_.flying = true;
    pinnedPose_ = true;
}

void GameSession::startBenchmark(double seconds) {
    benchmark_ = {};
    benchmark_.running = true;
    benchmark_.seconds = seconds;
    // (room for 60 a second now: growing at frame 16385 asked the Wii's full heap for 128 KB, and no frame was updated from there on)
    benchmark_.frame.reserve(static_cast<std::size_t>(seconds * 61.0));
    benchmark_.gpu.reserve(static_cast<std::size_t>(seconds * 61.0));
    benchmark_.cpu.reserve(static_cast<std::size_t>(seconds * 61.0));
    profiler::registerThread("main");  // the frame thread; the worker threads registered themselves when they started (only with FALCON_SAMPLE set)
    profiler::start();
    pinnedPose_ = true;
    player_.canFly = true;
    player_.flying = true;
}

void GameSession::applyLook(bool active) {
    if (!active) return;
    double dx = 0.0;
    double dy = 0.0;
    if (seat_ == 0) window_.takeCursorDelta(dx, dy);
    else dx = std::exchange(secondPad.lookX, 0.0), dy = std::exchange(secondPad.lookY, 0.0);
    static const bool still = std::getenv("FALCON_TEST_STILL") != nullptr;  // (a test aid: whoever is using the computer's mouse does not turn the player)
    if (pinnedPose_ || still) return;
    // The game's sensitivity curve (MouseHandler.handleAccumulatedMovement): f = s * 0.6 + 0.2, the turn is f^3 * 8 times the
    // mouse movement, and Player::turn applies the 0.15 degrees: 0.5 ("Sensitivity: 100%") is 0.15 degrees per pixel.
    const double f = services_.options.mouseSensitivity * 0.6000000238418579 + 0.20000000298023224;
    const double f3x8 = f * f * f * 8.0;
    const double lookScale = usingSpyglass_ ? static_cast<double>(fovModifier_) : 1.0;
    player_.turn(dx * f3x8 * lookScale * (services_.options.invertXMouse ? -1.0 : 1.0), dy * f3x8 * lookScale * (services_.options.invertYMouse ? -1.0 : 1.0));
    if (boat_ && riding()) clampRiderYaw(boat_->yaw);
    if (mount_ != 0 && mobSim_) {  // (a boat of this world)
        if (const Mob* m = mobSim_->find(mount_); m != nullptr && m->boat) clampRiderYaw(m->boat->yaw);
    }  // (Entity.turn: the vehicle is told, and a boat holds the rider's head within 105 degrees)
}

PlayerInput GameSession::sampleInput() const {
    PlayerInput input;
    input.forward = isDown("key.forward");
    input.backward = isDown("key.back");
    input.left = isDown("key.left");
    input.right = isDown("key.right");
    input.jump = isDown("key.jump");
    sneakOnlyHeld = player_.flying || (player_.inWater && !player_.onGround) || riding() || mount_ != 0;
    input.shift = services_.options.toggleCrouch ? sneakLatched_ : isDown("key.sneak");
    input.sprint = services_.options.toggleSprint ? sprintLatched_ : isDown("key.sprint");
    return input;
}

// SpongeBlock.removeWaterBreadthFirstSearch: the water within 6 steps of the sponge (up to 65 blocks looked at) goes, a source or a waterlogged
// block, and the sponge turns wet if any did. Run when the sponge is placed, and by tickFluids when water flows up to it. ponytail: kelp and seagrass stay.
void GameSession::absorbWater(int x, int y, int z) {
    static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    struct Cell {
        std::array<int, 3> at;
        int depth;
    };
    std::vector<Cell> queue{{{x, y, z}, 0}};
    std::set<std::array<int, 3>> seen{{x, y, z}};
    bool took = false;
    for (std::size_t head = 0; head < queue.size() && head < 65; ++head) {
        const Cell c = queue[head];
        if (c.at != std::array<int, 3>{x, y, z}) {
            const Block b = renderer_.level().block(c.at[0], c.at[1], c.at[2]);
            if (registry_->type(b).name == "water") {
                setBlock(c.at[0], c.at[1], c.at[2], Block::Air);
            } else if (registry_->get(b, "waterlogged") == "true") {
                setBlock(c.at[0], c.at[1], c.at[2], registry_->with(b, "waterlogged", "false"));
            } else {
                continue;  // not water: the search stops here
            }
            took = true;
        }
        if (c.depth == 6) continue;
        for (const auto& d : kDir) {
            const std::array<int, 3> next{c.at[0] + d[0], c.at[1] + d[1], c.at[2] + d[2]};
            if (next[1] < kMinY || next[1] >= kMaxY || !seen.insert(next).second) continue;
            queue.push_back({next, c.depth + 1});
        }
    }
    if (!took) return;
    setBlock(x, y, z, registry_->parse("wet_sponge").value_or(Block::Air));
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.sponge.absorb", SoundSource::Blocks, 1.0f, 1.0f, &at);
}

bool GameSession::setBlock(int x, int y, int z, Block block) {
    const Block old = renderer_.level().block(x, y, z);
    // One change can run through a whole circuit: its light and its meshes are made once, at the end.
    struct Batch {
        WorldRenderer& renderer;
        explicit Batch(WorldRenderer& r) : renderer(r) { renderer.beginBatch(); }
        ~Batch() { renderer.endBatch(); }
    } const batch(renderer_);
    if (remote_) predictBlock(x, y, z);
    if (!remote_ && redstone_ && redstone_->onlyPower(old, block)) {  // (dust, a lamp, a repeater ... going on or off: nothing below cares)
        if (!renderer_.setBlock(x, y, z, block)) return false;
        redstone_->changed(x, y, z, old);
        return true;
    }
    if (support_ && !remote_) block = support_->withConnections(block, x, y, z, [this](int bx, int by, int bz) { return renderer_.level().block(bx, by, bz); });  // (a pane or fence joins what is beside it: getStateForPlacement)
    if (!renderer_.setBlock(x, y, z, block)) return false;
    if (remote_) return true;
    if (isPoiBlock(old) || isPoiBlock(block)) poiIndex_.erase({chunkOf(x), chunkOf(z)});  // (the villagers' index of beds, bells and job sites)
    storageBlockReplaced(old, block, x, y, z);  // (a chest that goes spills what it held)
    blockEntityReplaced(old, block, x, y, z);   // (a sign's text, a banner's patterns)
    updateJukeboxPlaylist(x, y, z), updateJukeboxPlaylist(x, y - 1, z);
    if (registry_->type(block).name == "hopper") (void)storages_.ensure({x, y, z}, StorageKind::Hopper);
    if (registry_->type(block).name == "beacon") (void)storages_.ensure({x, y, z}, StorageKind::Beacon);  // (its beam shows without its window being opened)
    if (registry_->type(block).name == "conduit") (void)storages_.ensure({x, y, z}, StorageKind::Conduit);  // (found again every 40 ticks by tickConduits)
    if (registry_->type(block).name == "potent_sulfur") (void)storages_.ensure({x, y, z}, StorageKind::PotentSulfur), nearBlocksAt_ = 0;  // (tickGeyser)
    if (registry_->type(block).name.ends_with("_banner")) (void)storages_.ensure({x, y, z}, StorageKind::Banner);  // (every banner is a block entity: it waves)  // on a server what happens to the neighbours is the server's to say (it sends the changes)
    fluids_.blockChanged(renderer_.level(), x, y, z);  // water next to it looks round again (flows into a hole, or loses its source)
    lavaFluids_.blockChanged(renderer_.level(), x, y, z);
    if (registry_->type(block).name == "sponge") absorbWater(x, y, z);  // (SpongeBlock.onPlace)
    if (rules().waterEvaporates && !remote_ && registry_->type(block).name == "wet_sponge") {  // WetSpongeBlock.onPlace: the Nether's heat dries it (LevelEvent 2009)
        const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
        playWorldSound("block.wet_sponge.dries", SoundSource::Blocks, 1.0f, (1.0f + randomFloat() * 0.2f) * 0.7f, &at);
        for (int i = 0; i < 8; ++i) {
            const double px = x + randomFloat(), pz = z + randomFloat();
            particles_.spawn("cloud", px, y + 1.2, pz, 0.0, 0.0, 0.0);
        }
        return setBlock(x, y, z, registry_->parse("sponge").value_or(Block::Air));
    }
    if (isBlockNamed(block, "blue_ice") || isBlockNamed(block, "soul_soil")) {  // (lava that is already there may set to basalt)
        for (const auto& d : {std::array{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, -1, 0}, {0, 1, 0}}) fluidReact(x + d[0], y + d[1], z + d[2]);
    }
    if (registry_->state(block).has(kStateLiquid)) fluidReact(x, y, z);  // (water in the Nether boils, lava next to water sets)
    if (physics_) physics_->blockPlaced(x, y, z);  // sand may fall, fire starts to burn
    if (!portalEdit_) {  // fire in a frame of obsidian lights a portal; a frame or a portal that is broken puts the portal out
        if (isBlockNamed(block, "fire") || isBlockNamed(block, "soul_fire")) tryLightPortal(x, y, z);
        else if (isBlockNamed(old, "obsidian") || isBlockNamed(old, "nether_portal")) checkPortalsAround(x, y, z);
    }
    ++editDepth_;
    supportPending_.push_back({x, y, z});
    if (redstone_) redstone_->changed(x, y, z, old);  // power runs through what is near
    --editDepth_;
    if (editDepth_ == 0) settleSupport();
    return true;
}

Block GameSession::waterLeftBy(Block b) const {  // FluidState.createLegacyBlock: a waterlogged block (kelp, seagrass) leaves its water
    const StateInfo& info = registry_->state(b);
    return info.has(kStateWater) && !info.has(kStateLiquid) ? registry_->find("water").value_or(Block::Air) : Block::Air;
}

void GameSession::popOff(int x, int y, int z, Block b) {
    // The other half of a door, a tall flower or a bed that was broken: its loot is the game's only in survival (preventDropFromBottomPart).
    bool halfGone = false;
    const auto otherIs = [&](int ox, int oy, int oz) { return registry_->state(renderer_.level().block(ox, oy, oz)).block == registry_->state(b).block; };
    if (const std::string_view half = registry_->get(b, "half"); half == "lower" || half == "upper") halfGone = !otherIs(x, half == "lower" ? y + 1 : y - 1, z);
    else if (const std::string_view part = registry_->get(b, "part"); part == "head" || part == "foot") halfGone = true;
    const std::string& name = registry_->type(b).name;
    const bool drops = gameRuleOn("block_drops") && !(halfGone && creative());
    // (Level.destroyBlock: the loot is rolled while the block still stands: a tall grass's looks for its other half)
    if (drops && loot_ && (name == "tall_grass" || name == "large_fern")) collectDrop(b, x, y, z, ItemStack(), true);
    setBlock(x, y, z, waterLeftBy(b));
    particles_.blockBroken(b, x, y, z, services_.options.particles);
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    playBlockSound(b, "break", breakOrPlaceMix(registry_->type(b).soundVolume, registry_->type(b).soundPitch), SoundSource::Blocks, &where);
    if (drops && name != "tall_grass" && name != "large_fern") collectDrop(b, x, y, z, ItemStack(), true);
}

void GameSession::settleSupport() {
    if (settling_ || (!support_ && !physics_)) return;
    settling_ = true;
    {
        const BlockSupport::Reader at = [this](int bx, int by, int bz) {
            const Block b = renderer_.level().block(bx, by, bz);
            return redstone_ ? redstone_->supportState(bx, by, bz, b) : b;
        };
        for (int guard = 0; !supportPending_.empty() && guard < 65536; ++guard) {
            const std::array<int, 3> c = supportPending_.back();
            supportPending_.pop_back();
            static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            for (const auto& d : kDir) {
                const int nx = c[0] + d[0], ny = c[1] + d[1], nz = c[2] + d[2];
                if (ny < kMinY || ny >= kMaxY || !renderer_.level().isLoaded(nx, nz)) continue;
                const Block neighbour = renderer_.level().block(nx, ny, nz);
                if (registry_->isAir(neighbour)) continue;
                Block now = support_ ? support_->afterNeighborChange(neighbour, nx, ny, nz, at) : neighbour;
                if (now != neighbour && registry_->isAir(now)) {
                    popOff(nx, ny, nz, neighbour);
                    continue;
                }
                if (physics_ && now == neighbour) now = physics_->afterNeighborChange(neighbour, nx, ny, nz, at);  // (a block over a hole falls, fire follows what burns)
                if (now == neighbour) continue;
                if (registry_->state(now).block != registry_->state(neighbour).block) {
                    setBlock(nx, ny, nz, now);
                } else if (renderer_.setBlock(nx, ny, nz, now)) {  // (a fence that joins, a vine that lost a side)
                    fluids_.blockChanged(renderer_.level(), nx, ny, nz);
                    lavaFluids_.blockChanged(renderer_.level(), nx, ny, nz);
                    supportPending_.push_back({nx, ny, nz});
                    if (redstone_) redstone_->changed(nx, ny, nz, neighbour);
                }
            }
        }
    }
    supportPending_.clear();
    settling_ = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Sounds of the world

// ---------------------------------------------------------------------------------------------------------------
// Health

void GameSession::update(double dt, bool active, int framebufferWidth, int framebufferHeight, bool keepTicking) {
    if (active && !std::exchange(secondOpening_, false)) {  // (the second player's window has closed)
        if (seat_ != 0) changeSeats();
        secondPad.menu = false;
    }
    if (!active) secondOpening_ = false;
    const Seated first(*this, 0);
    framebufferWidth_ = framebufferWidth;
    framebufferHeight_ = framebufferHeight;
    takeOverGameBlocks();
    const double frameSeconds = dt;  // what the game ticks are made from (the catch-up limit is in ticks, not seconds)
    dt = std::min(dt, 0.25);
    systemMemoryAge_ += dt;
    if (showDebug_ && systemMemoryAge_ >= 1.0) {  // the PC's memory for the debug screen: once a second is plenty
        systemMemory_ = systemMemory();
        systemMemoryAge_ = 0.0;
    }
    fpsAccumulated_ += dt;
    ++fpsFrames_;
    renderLogAge_ += frameSeconds;  // (real seconds: a slow machine still logs every ten)
    if (ready_ && renderLogAge_ >= 10.0) {  // how the world draws, every ten seconds: what a log of a slow or a crashed run is read for
        const double interval = renderLogAge_;
        renderLogAge_ = 0.0;
        const RenderStats rs = renderer_.stats();
        const auto perJob = [](const RenderStats::StageTime& t) { return t.jobs > 0 ? t.milliseconds / static_cast<double>(t.jobs) : 0.0; };
        falcon::log::info("render", "%.0f fps (%.1f ms); chunks %d, sections %d of %d drawn, %zu of %zu quads, %d draw calls, meshes %.1f MB, block data %.1f MB, textures %.2f MB, sounds %.1f MB, process %.0f MB, heap %.1f MB (peak %.1f)",
                          fps_, frameMillis_, rs.chunksLoaded, rs.sectionsDrawn, rs.sectionsLoaded, rs.quadsDrawn, rs.quadsTotal, rs.drawCalls, static_cast<double>(rs.meshBytes) / 1048576.0,
                          static_cast<double>(rs.levelBytes) / 1048576.0, static_cast<double>(rs.textureBytes) / 1048576.0, static_cast<double>(services_.sounds.cacheBytes()) / 1048576.0,
                          static_cast<double>(processWorkingSetBytes()) / 1048576.0,
                          static_cast<double>(heapBytes()) / 1048576.0, static_cast<double>(heapPeakBytes()) / 1048576.0);
        falcon::log::info("ticks", "%d in %.1f s, %.1f ms each", loggedTicks_, interval, loggedTicks_ > 0 ? loggedTickMillis_ / loggedTicks_ : 0.0);
        loggedTicks_ = 0;
        loggedTickMillis_ = 0.0;
        falcon::log::info("chunks", "%d jobs waiting, %d in flight; holes in %ld of %ld frames; per job: terrain %.1f ms, decoration %.1f ms, light %.1f ms, mesh %.1f ms; %zu cached chunks (%.1f MB); %ld drawn bare first, %.1f in reach with nothing drawn", rs.jobsWaiting, rs.jobsInFlight, rs.holeFrames, rs.framesSeen,
                          perJob(rs.terrainTime), perJob(rs.decorateTime), perJob(rs.lightTime), perJob(rs.meshTime), rs.cachedChunks, static_cast<double>(rs.cacheBytes) / 1048576.0,
                          rs.draftsMade, (rs.missingChunks - missingTold_) / static_cast<double>(std::max(1L, rs.missingLooks - missingLooksTold_)));
        missingTold_ = rs.missingChunks, missingLooksTold_ = rs.missingLooks;
        if (static long editsTold = 0; rs.editsShown != editsTold) {
            static double millisTold = 0.0;
            falcon::log::info("edits", "%ld sections drawn anew after an edit, %.0f ms each, the slowest since the start %.0f", rs.editsShown - editsTold,
                              (rs.editMillis - millisTold) / static_cast<double>(std::max(1L, rs.editsShown - editsTold)), rs.editWorst);
            editsTold = rs.editsShown, millisTold = rs.editMillis;
        }
        if (const auto& pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline; pipeline && std::getenv("FALCON_LOW_MEM") != nullptr)
            falcon::log::info("spill", "%s", pipeline->spillReport().c_str());
    }
    if (fpsAccumulated_ >= 0.5) {
        fps_ = fpsFrames_ / fpsAccumulated_;
        frameMillis_ = 1000.0 * fpsAccumulated_ / fpsFrames_;
        fpsAccumulated_ = 0.0;
        fpsFrames_ = 0;
    }

    if (spawnSearch_.valid()) {  // the spawn is still being looked for: the loading screen draws on, and no chunk is asked for before it is known
        if (spawnSearch_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            loadElapsed_ += dt;
            return;
        }
        placeAtSpawn();
    }
    if (tripUnderWay()) return;  // (on the way to another dimension: only the loading screen)
    pumpRemote();  // what a server sent since the last frame
    pumpSkins();
    openTestContainer();
    wearTestItem();
    const int distance = renderDistance();
    renderer_.setBrightness(static_cast<float>(services_.options.gamma));
    renderer_.setMipmapLevels(services_.options.mipmapLevels);
    renderer_.setTextureFiltering(static_cast<int>(services_.options.textureFiltering), 1 << services_.options.maxAnisotropyBit);
    renderer_.setBiomeBlend(services_.options.biomeBlendRadius);
    renderer_.setSectionFade(services_.options.chunkSectionFadeInTime);
    renderer_.setImprovedFog(services_.options.improvedFog);
    renderer_.setImprovedTransparency(services_.options.improvedTransparency);
    renderer_.setGpuTiming(showDebug_ || benchmark_.running);
    renderer_.setSmoothLighting(services_.options.ambientOcclusion);
    renderer_.setCutoutLeaves(services_.options.cutoutLeaves);
    renderer_.setPlainDistance(services_.options.plainDistance);
    renderer_.setShownDistance(shownDistance());
    renderer_.setGroundFirst(services_.options.groundFirst);
    {   // A spyglass looks far: the chunks it looks at are made and drawn as real chunks while it is up (out to 10 times the render distance, at most 56
        // chunks), in a cone as wide as the zoomed view.
        constexpr float pi = 3.14159265358979f;
        // (Test aids: FALCON_TEST_ZOOM holds a spyglass to the eye of a pinned camera, where no tick would zoom it; FALCON_NO_ZOOM_CHUNKS leaves the cone out, to compare.)
        static const bool testZoom = std::getenv("FALCON_TEST_ZOOM") != nullptr, noZoomChunks = std::getenv("FALCON_NO_ZOOM_CHUNKS") != nullptr;
        if (testZoom && pinnedPose_) {
            usingSpyglass_ = true;
            fovModifier_ = fovModifierO_ = 0.1f;
        }
        const bool zoom = usingSpyglass_ && ready_ && perspective_ == 0 && info_.gameType != 3 && !remote_ && !noZoomChunks && !lowMemory();  // (FALCON_LOW_MEM: no far chunks, the grid is too small)
        const float yaw = static_cast<float>(player_.yaw) * pi / 180.0f;
        const float verticalFov = static_cast<float>(services_.options.fov) * fovModifier_ * pi / 180.0f;
        const float horizontalHalf = std::atan(std::tan(verticalFov * 0.5f) * lastAspect_);
        const float halfAngle = std::max(horizontalHalf, verticalFov * 0.5f) * 180.0f / pi + 5.0f;
        const int reach = std::min(60, static_cast<int>(std::lround(static_cast<double>(distance) / std::max(0.1, static_cast<double>(fovModifier_)))));
        // (FALCON_TEST_CONE=<degrees> draws a cone of real chunks of that half-width with the normal view, to look at the chunks a zoom makes.)
        static const char* const testCone = std::getenv("FALCON_TEST_CONE");
        float coneHalf = 0.0f, coneTurn = 0.0f;  // ("16" or "16,25": half-width, and how many degrees the cone is turned from where the camera looks)
        if (testCone != nullptr && pinnedPose_ && ready_ && std::sscanf(testCone, "%f,%f", &coneHalf, &coneTurn) >= 1) {
            const float turned = yaw + coneTurn * pi / 180.0f;
            renderer_.setZoom(player_.x, player_.z, -std::sin(turned), std::cos(turned), coneHalf, 40);
        } else renderer_.setZoom(player_.x, player_.z, -std::sin(yaw), std::cos(yaw), halfAngle, zoom ? reach : 0);
    }
    moveSecondCamera();
    { const SlowPart slow("renderer update"); renderer_.update(player_.x, player_.z, distance, !ready_ ? 6.0 : joined_ ? 3.0 : 1.5); }  // (two cameras' meshes, in half as many frames)
    // (The old idle call to trimWorkingSet() was removed: SetProcessWorkingSetSize(-1,-1) empties every page out of RAM, so the
    // next frame faults them all back in - a ~0.7 s stall that showed up as a stutter whenever the world went quiet. The memory it
    // saved is not worth the hitch; the working set is only trimmed once, after the initial load, from the client loop.)
    if (!ready_) {
        // The game's LevelLoadTracker: wait for the chunks around the spawn, then for the section the player is in to be on the GPU
        // (nobody should open their eyes in empty space), and give up waiting after 30 seconds so this can never stay for good.
        loadElapsed_ += dt;
        // (On a server, as in the game, only the player's chunk: the server sends its view distance and little more, and a chunk is ready only
        // when the ring round it is in, so a ring of kLoadRadius might never be at a small render distance.)
        // (FALCON_LOW_MEM: the player's chunk and those beside it, what is further shows its bare ground first: WorldRenderer's drafts)
#ifdef __3DS__
        constexpr bool kSmallLoad = true;  // (the Nether and the End have no drafts: a New 3DS stood there for 186 s, 2026-12-25)
#else
        constexpr bool kSmallLoad = false;
#endif
        const float chunks = renderer_.loadProgress(remote_ ? 0 : std::min(distance, renderer_.draftsOn() || kSmallLoad ? 1 : kLoadRadius));
        const auto eye = player_.eye();
        const bool playerSection =
            player_.spectator || renderer_.sectionReady(static_cast<int>(std::floor(eye[0])), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(eye[2])));
        progress_ = chunks >= 1.0f ? (playerSection ? 1.0f : 0.97f) : chunks * 0.97f;
        // The bar eases towards the real progress: 0.2 of the gap each game tick (LevelLoadingScreen.tick).
        smoothedProgress_ += (progress_ - smoothedProgress_) * static_cast<float>(1.0 - std::pow(0.8, dt / kTickSeconds));
        // (Someone who left a server while dead comes back dead, and gets no chunks before they respawn: straight to the death screen.)
        const bool loaded = ((chunks >= 1.0f && playerSection) || (remote_ && dead_)) && loadElapsed_ >= minLoadSeconds_;
        const bool timedOut = loadElapsed_ >= (remote_ ? 30.0 : kLoadTimeoutSeconds);  // (a server's chunks come from the network: the game's 30 s there, the Wii too)
        if (loaded || timedOut) {
            ready_ = true;
            if (spreadPending_ && !remote_) spreadFromSpawn();
            spreadPending_ = false;
            { const SlowPart slow("completeArrival"); completeArrival(); }
            renderer_.setActiveWorkers(workerCount());  // playing: about half of the PC (it all made the spawn area)
            if (const auto& pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline) pipeline->settle();
            progress_ = smoothedProgress_ = 1.0f;
            opening_ = false;
            if (timedOut && !loaded) falcon::log::line("the spawn area did not finish loading in %.0f s: starting anyway\n", loadElapsed_);
            falcon::log::line("spawn area loaded in %.2f s\n", loadElapsed_);
        }
        return;
    }

    if (benchmark_.running) {
        // A fixed flight over the terrain: along +X at 24 blocks a second (FALCON_BENCH_SPEED: 4.3 is walking), turning slowly, 25 blocks above the ground.
        static const double speed = std::getenv("FALCON_BENCH_SPEED") ? std::atof(std::getenv("FALCON_BENCH_SPEED")) : 24.0;
        benchmark_.elapsed += dt;
        if (benchmark_.frame.empty()) {
            benchmark_.startRss = processWorkingSetBytes();
            const RenderStats s = renderer_.stats();
        }
        benchmark_.frame.push_back(static_cast<float>(dt * 1000.0));
        benchmark_.gpu.push_back(static_cast<float>(renderer_.gpuMillis()));
        benchmark_.peakRss = std::max(benchmark_.peakRss, processWorkingSetBytes());
        player_.yaw = player_.yawO = static_cast<float>(std::fmod(benchmark_.elapsed / benchmark_.seconds * 360.0, 360.0));
        player_.pitch = player_.pitchO = 20.0f;
        const double groundHeight = renderer_.surfaceHeight(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)));
        player_.setPosition(player_.x + speed * dt, std::max(groundHeight, 63.0) + 25.0, player_.z);
        if (benchmark_.elapsed >= benchmark_.seconds) {
            benchmark_.running = false;
            benchmark_.done = true;
            profiler::finish();
            benchmark_.endRss = processWorkingSetBytes();
            const RenderStats s = renderer_.stats();
            benchmark_.finalStats = format("%d chunks, %d sections drawn of %d, %zu quads drawn of %zu, blocks %.1f MB, meshes %.1f MB; %d draw calls for %d runs (%s, %s)",
                                           s.chunksLoaded, s.sectionsDrawn, s.sectionsLoaded, s.quadsDrawn, s.quadsTotal, megabytes(s.levelBytes),
                                           megabytes(s.meshBytes), s.drawCalls, s.drawCommands, s.multiDraw ? "multi-draw" : "one call per run",
                                           s.occlusionCulling ? "occlusion culling" : "frustum culling only");
            const auto stage = [](const char* name, const RenderStats::StageTime& t) {
                return t.jobs > 0 ? format("%s %ld x %.2f ms = %.0f ms", name, t.jobs, t.milliseconds / static_cast<double>(t.jobs), t.milliseconds) : std::string(name) + " none";
            };
            benchmark_.workerStats = stage("terrain", s.terrainTime) + "; " + stage("decorate", s.decorateTime) + "; " + stage("light", s.lightTime) + "; " + stage("mesh", s.meshTime) + "; " +
                                     stage("pack", s.packTime);
        }
    }

    pumpSecond(dt, active);
    applyLook(active);
    // The game's clock runs while the player steers and while the inventory is open; the pause menu and the others stop it.
    if (active || keepTicking) {  // (a pinned camera, for screenshots, freezes the player, not the world)
        const auto tickStart = std::chrono::steady_clock::now();
        const FramePart part(FramePart::kTick);
        tickPlayer(frameSeconds, active);
        loggedTickMillis_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tickStart).count();
    }
    if (active || keepTicking) { const SlowPart slow("tickHud"); tickHud(frameSeconds); }
    if (savingAside_.valid() && savingAside_.wait_for(std::chrono::seconds(0)) == std::future_status::ready && !savingAside_.get()) lastSaveTicks_ = playerAgeTicks_ - 5400.0;  // (tried again in 30 s)
    if (playerAgeTicks_ - lastSaveTicks_ >= saveEvery() && !savingAside_.valid()) save(true);  // every five minutes of play, as the game does
    {
        const Aimed aimed(player_, aimLook());  // (the Wii Remote's crosshair: the block it is on is the target)
        const SlowPart slow("interact");
        interact(dt, active);
    }
    interactSecond(dt, active);
}

bool GameSession::keyIs(const char* action, int key) const {
    const std::size_t index = keyMappingIndex(action);
    return index < kKeyMappingCount && services_.options.keyBindings.key(index) == KeyId::keyboard(key);
}

void GameSession::onKey(int key, int mods) {
    for (int slot = 0; slot < 9; ++slot) {
        if (!keyIs(format("key.hotbar.%d", slot + 1).c_str(), key)) continue;
        if (info_.gameType == 3) useSpectatorSlot(slot);
        else if (creative() && (isDown("key.saveToolbarActivator") || isDown("key.loadToolbarActivator"))) useSavedHotbar(slot, isDown("key.saveToolbarActivator"));
        else inventory_.setSelected(slot);
    }
    if (info_.gameType == 3 && keyIs("key.spectatorHotbar", key)) useSpectatorSlot(spectatorMenu_.selected);
    // The debug key (F3): the debug screen is shown or hidden when it is let go, unless a chord (F3 + H, F3 + F4 ...) was used while it was
    // down (KeyboardHandler: handledDebugKey).
    if (keyIs("key.debug.overlay", key) || keyIs("key.debug.modifier", key)) {
        if (!debugHeld_) {  // (a held key repeats: only the first press starts a new chord)
            debugHeld_ = true;
            debugCombo_ = false;
        }
    } else if (debugHeld_) {
        // F3 + H: advanced tooltips (the item id and its durability under the name).
        if (keyIs("key.debug.showAdvancedTooltips", key)) {
            debugCombo_ = true;
            advancedTooltips_ = !advancedTooltips_;
            addChatMessage("§e§l" + services_.language.get("debug.prefix") + "§r " + services_.language.get(advancedTooltips_ ? "debug.advanced_tooltips.on" : "debug.advanced_tooltips.off"));
        }
        // F3 + F4: the game mode switcher (the in-game screen opens it); without cheats the game says why not.
        if (keyIs("key.debug.switchGameMode", key)) {
            debugCombo_ = true;
            if (canSwitchGameMode()) {
                switcherRequested_ = true;
            } else if (ready_) {
                addChatMessage("§e§l" + services_.language.get("debug.prefix") + "§r " + services_.language.get("debug.gamemodes.error"));
            }
        }
        if (debugChord(key)) return;
        // F3 + N: spectator mode, and back to the mode before it.
        if (keyIs("key.debug.spectate", key)) {
            debugCombo_ = true;
            if (canSwitchGameMode()) {
                if (info_.gameType != 3) {
                    setGameType(3);
                } else {
                    setGameType(previousGameType_ >= 0 && previousGameType_ != 3 ? previousGameType_ : 1);
                }
            } else if (ready_) {
                addChatMessage("§e§l" + services_.language.get("debug.prefix") + "§r " + services_.language.get("debug.creative_spectator.error"));
            }
        }
    }
    if (services_.options.toggleCrouch && keyIs("key.sneak", key)) sneakLatched_ = !sneakLatched_;
    if (services_.options.toggleSprint && keyIs("key.sprint", key)) sprintLatched_ = !sprintLatched_;
    if (keyIs("key.pickItem", key) && target_) pickBlock(renderer_.level().block(target_->x, target_->y, target_->z));
    // Q throws the held item (Ctrl + Q the whole stack) out in front of the player.
    if (keyIs("key.drop", key) && ready_ && info_.gameType != 3 && !dead_ && remote_) {  // on a server it takes the item (DROP_ITEM, DROP_ALL_ITEMS)
        if (!inventory_.selectedItem().isEmpty()) {
            remote_->sendAction((mods & GLFW_MOD_CONTROL) != 0 ? net::kDropAll : net::kDropItem);
            swingArm();
        }
    } else if (keyIs("key.drop", key) && ready_ && info_.gameType != 3 && !dead_) {
        const ItemStack thrown = inventory_.removeFromSelected((mods & GLFW_MOD_CONTROL) != 0);
        if (!thrown.isEmpty()) {
            countDropped(thrown);
            dropFromPlayer(thrown);
            hand_.swing();
        }
    }
    // F5: first person, from behind, from the front, and round again.
    if (keyIs("key.togglePerspective", key) && ready_) perspective_ = (perspective_ + 1) % 3;
    // F swaps the held item with the offhand one.
    if (keyIs("key.swapOffhand", key) && ready_ && info_.gameType != 3) {
        if (remote_) remote_->sendAction(net::kSwapHands);  // SWAP_ITEM_WITH_OFFHAND: the server swaps and sends the slots
        else std::swap(inventory_.selectedItem(), inventory_.offhand());
    }
}

void GameSession::drawMountPreview(GuiGraphics& g, int x0, int y0, int x1, int y1, float mouseX, float mouseY, const ItemStack& saddle, const ItemStack& bodyItem) {
    const Mob* m = mobSim_ && openCartId_ != 0 ? mobSim_->find(openCartId_) : nullptr;
    Mob told;
    if (remote_ && (told.species = mobSpecies(serverMount_.first)) != nullptr) {  // ponytail: a horse's coat is not read from the server: it is the first one, as in the world
        told.fitSize();
        told.chested = serverMount_.second;
        told.saddled = !saddle.isEmpty();
        told.body = bodyItem;
        m = &told;
    }
    if (m == nullptr) return;
    // The models and pictures it is drawn from, read the first time (a missing one is remembered as missing).
    static std::map<std::string, std::optional<EntityPart>> models;
    static std::map<std::string, std::optional<Image>> pictures;
    const auto model = [&](const std::string& key) -> const EntityPart* {
        auto it = models.find(key);
        if (it == models.end()) {
            std::string error;
            it = models.emplace(key, loadEntityModel(dataRoot_, "minecraft:" + key, error)).first;
        }
        return it->second ? &*it->second : nullptr;
    };
    const auto picture = [&](const std::string& name) -> const Image* {
        auto it = pictures.find(name);
        if (it == pictures.end()) {
            const auto bytes = resources_.readBytes(ResourceLocation("minecraft", "textures/entity/" + name + ".png"));
            it = pictures.emplace(name, bytes ? decodePng(*bytes) : std::nullopt).first;
        }
        return it->second && !it->second->empty() ? &*it->second : nullptr;
    };
    const std::string kind = m->species->id;
    static const char* const kCoats[7] = {"white", "creamy", "chestnut", "brown", "black", "gray", "darkbrown"};
    static const char* const kMarks[5] = {"", "white", "whitefield", "whitedots", "blackdots"};
    static const char* const kLlamas[4] = {"creamy", "white", "brown", "gray"};
    const bool nautilus = kind.ends_with("nautilus");
    const std::string modelName = isLlama(kind) ? "llama" : kind == "zombie_nautilus" && m->variant == "warm" ? "zombie_nautilus_coral" : kind;
    const EntityPart* body = model(modelName + "#main");
    if (body == nullptr) return;
    EntityPart shown = *body;
    if (!m->chested) {  // (no chest on its sides)
        std::function<void(EntityPart&)> drop = [&](EntityPart& p) {
            std::erase_if(p.children, [](const EntityPart& c) { return c.name == "left_chest" || c.name == "right_chest"; });
            for (EntityPart& c : p.children) drop(c);
        };
        drop(shown);
    }
    std::vector<PlayerPreview::Layer> layers;
    const std::string coat = kind == "horse" ? std::string("horse/horse_") + kCoats[std::clamp(m->coat & 0xFF, 0, 6)]
                             : isLlama(kind) ? std::string("llama/llama_") + kLlamas[std::clamp(m->coat, 0, 3)]
                             : (kind == "camel" || kind == "camel_husk") ? "camel/" + kind
                             : nautilus ? "nautilus/" + modelName : "horse/" + kind;
    layers.push_back({&shown, picture(coat)});
    if (kind == "horse") {
        if (const int marks = std::clamp(m->coat >> 8, 0, 4); marks > 0) layers.push_back({&shown, picture(std::string("horse/horse_markings_") + kMarks[marks])});
    }
    if (m->saddled && !isLlama(kind)) layers.push_back({model((nautilus ? "nautilus" : modelName) + "#saddle"), picture("equipment/" + (nautilus ? "nautilus" : kind) + "_saddle/saddle")});
    const std::string worn = !m->body.isEmpty() ? m->body.type().name : kind == "trader_llama" ? std::string("trader_llama_carpet") : std::string();
    if (!worn.empty()) {  // horse armour (leather dyed) or a llama's carpet / the trader's decor
        const bool horse = kind == "horse";
        std::string material = worn.substr(0, worn.size() - (nautilus ? 15 : horse ? 12 : 7));
        if (material == "golden") material = "gold";
        const std::uint32_t tint = horse && material == "leather" ? static_cast<std::uint32_t>(m->body.tintColor >= 0 ? m->body.tintColor : 0xA06540) : 0xFFFFFFu;
        layers.push_back({model(nautilus ? "nautilus_armor#main" : horse ? "horse_armor#main" : "llama#decor"), picture(std::string("equipment/") + (nautilus ? "nautilus_body/" : horse ? "horse_body/" : "llama_body/") + material), tint});
        if (horse && material == "leather") layers.push_back({model("horse_armor#main"), picture("equipment/horse_body/leather_overlay")});
    }
    PlayerPreview::View view;
    view.x0 = x0, view.y0 = y0, view.x1 = x1, view.y1 = y1;
    view.guiScale = std::max(g.guiScale(), 1);
    view.scale = 17.0f;
    view.offsetY = 0.25f;
    view.mouseX = mouseX, view.mouseY = mouseY;
    const Image image = PlayerPreview::renderModel(layers, view, m->height, 1.0f);
    g.textures().add("falcon:mount_preview", image);
    g.blit(g.textures().get("falcon:mount_preview"), x0, y0, 0.0f, 0.0f, x1 - x0, y1 - y0, x1 - x0, y1 - y0);
}

void GameSession::onKeyReleased(int key) {
    if ((keyIs("key.debug.overlay", key) || keyIs("key.debug.modifier", key)) && debugHeld_) {
        debugHeld_ = false;
        if (!debugCombo_) showDebug_ = !showDebug_;
        debugCombo_ = false;
    }
}

void GameSession::requestGameType(int gameType) {
    if (canSwitchGameMode()) setGameType(gameType);
}

// The server's change of game mode as the player sees it: what a mode gives (infinite materials and flight in creative, flight and
// no clipping in spectator), what it takes (a survival or adventure player stops flying) and what it forbids (building).
void GameSession::setGameType(int gameType) {
    gameType = std::clamp(gameType, 0, 3);
    if (gameType == info_.gameType) return;
    static constexpr const char* kModeNames[4] = {"survival", "creative", "adventure", "spectator"};
    falcon::log::line("game mode: %s -> %s\n", kModeNames[info_.gameType], kModeNames[gameType]);
    previousGameType_ = info_.gameType;
    info_.gameType = gameType;
    inventory_.infiniteMaterials = gameType == 1;
    inventoryMenu_->player().infiniteMaterials = gameType == 1;
    player_.canFly = gameType == 1 || gameType == 3;
    player_.spectator = gameType == 3;
    if (gameType == 3) {
        player_.flying = true;
    } else if (gameType != 1) {
        player_.flying = false;
    }
    if (gameType != 3) player_.flySpeed = 0.05f, spectatorMenu_.shown = false;
    sneakLatched_ = sprintLatched_ = false;
}

void GameSession::onMouseButton(int button) {
    if (ready_ && info_.gameType == 3) {
        if (const KeyId menu = services_.options.keyBindings.key(keyMappingIndex("key.spectatorHotbar")); menu.type == KeyId::Type::Mouse && menu.code == button) useSpectatorSlot(spectatorMenu_.selected);
        return;
    }
    const std::size_t index = keyMappingIndex("key.pickItem");
    if (index >= kKeyMappingCount || !ready_) return;
    const KeyId bound = services_.options.keyBindings.key(index);
    if (bound.type == KeyId::Type::Mouse && bound.code == button && target_) pickBlock(renderer_.level().block(target_->x, target_->y, target_->z));
}

// ServerGamePacketListenerImpl.tryPickItem: if the inventory has the block's item, that slot is selected (a hotbar one) or
// swapped into the hotbar; with infinite materials (creative) a missing item is put into the hotbar instead.
void GameSession::pickBlock(Block block) {
    const int blockIndex = registry_->state(block).block;
    const Item item = itemRegistry().itemOfBlock(blockIndex);
    if (item == Item::Air) return;
    const ItemStack wanted(item, 1);
    const int slot = inventory_.findSlotMatching(wanted);
    if (slot != -1) {
        if (Inventory::isHotbarSlot(slot)) {
            inventory_.setSelected(slot);
        } else {
            inventory_.pickSlot(slot);
        }
    } else if (creative()) {
        inventory_.addAndPick(wanted);
    }
}

void GameSession::onScroll(double dy) {
    if (dy == 0.0) return;
    if (info_.gameType == 3) {  // (over the menu's slots; without it, how fast a spectator flies)
        if (spectatorMenu_.shown) spectatorMenu_.scroll(dy > 0 ? -1 : 1, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count());
        else player_.flySpeed = std::clamp(player_.flySpeed + (dy > 0 ? 0.005f : -0.005f), 0.0f, 0.2f);
        return;
    }
    // ScrollWheelHandler.onMouseScroll: the notches (all of them one, with the discrete wheel) times the sensitivity add up, and a hotbar slot is moved for each whole one.
    const double step = (services_.options.discreteMouseScroll ? (dy > 0 ? 1.0 : -1.0) : dy) * services_.options.mouseWheelSensitivity;
    if (scrollAccumulator_ != 0.0 && (step > 0) != (scrollAccumulator_ > 0)) scrollAccumulator_ = 0.0;
    scrollAccumulator_ += step;
    const int whole = static_cast<int>(scrollAccumulator_);
    if (whole == 0) return;
    scrollAccumulator_ -= whole;
    inventory_.setSelected(inventory_.selected - (whole > 0 ? 1 : -1));
}

void GameSession::addChatMessage(const std::string& text) { addChatMessage(parseLegacyFormatting(text)); }

void GameSession::addChatMessage(StyledText text, bool fromPlayer) {
    // FALCON_TEST_COMMANDS: what the test commands answer goes to the log as well (the chat is over the middle of the picture).
    static const bool testLog = std::getenv("FALCON_TEST_COMMANDS") != nullptr;
    if (testLog) log::line("[chat] %s", plainText(text).c_str());
    if (chatFont_ == nullptr || (fromPlayer && services_.options.chatVisibility != ChatVisibility::Full)) return;  // ("Commands Only": nothing that players say)
    if (!chat_.queueText) chat_.queueText = [this](std::size_t n) { return formatLanguageString(services_.language.get("chat.queue"), {std::to_string(n)}); };
    if (fromPlayer) chat_.addPlayerMessage(std::move(text), *chatFont_, services_.options);
    else chat_.addMessage(std::move(text), *chatFont_, services_.options);
}

// ChatListener: what a server's message goes through before it is shown.
void GameSession::remoteChat(const StyledText& text, const net::ChatSource& from) {
    if (from.kind == net::ChatSource::Kind::Overlay) return setActionBar(toLegacyText(text));
    const GameOptions& o = services_.options;
    const bool player = from.kind == net::ChatSource::Kind::Player;
    const bool own = player && from.sender == remote_->selfId();
    if (player && !own && o.onlyShowSecureChat && !from.secure) return;
    if (player && hiddenPlayers_.count(from.sender) != 0) return;
    StyledText shown = player && o.onlyShowSecureChat && !from.asSigned.empty() ? from.asSigned : text;
    if (!player && o.hideMatchedNames && !hiddenPlayers_.empty()) {  // (guessChatUUID: a server that says it as its own words, "<name> ...")
        const std::string plain = plainText(shown);
        const std::size_t open = plain.find('<'), close = plain.find('>', open == std::string::npos ? 0 : open);
        if (open != std::string::npos && close != std::string::npos) {
            const auto who = hiddenPlayers_.begin();
            for (auto it = who; it != hiddenPlayers_.end(); ++it) {
                if (it->second == plain.substr(open + 1, close - open - 1)) return;
            }
        }
    }
    if (!o.chatColors) {  // ponytail: every colour a server sends goes, not only the ones written as codes in the text
        for (TextSpan& span : shown) span.hasColor = span.bold = span.italic = span.underlined = span.strikethrough = false;
    }
    addChatMessage(std::move(shown), player);
}

void GameSession::chatInput(const std::string& text) {
    if (text.empty()) return;
    chat_.remember(text);
    if (remote_) {  // on a server it is the server that answers
        if (text[0] == '/') remote_->sendCommand(text.substr(1));
        else remote_->sendChat(text);
        return;
    }
    if (text[0] == '/') {
        runCommand(text.substr(1));
    } else {
        if (services_.options.chatVisibility == ChatVisibility::Hidden) return addChatMessage("\xC2\xA7" "c" + services_.language.get("chat.disabled.options"));
        if (const std::string own = packChat("chat", services_.playerName, text); !own.empty()) addChatMessage(own);
        else addChatMessage({TextSpan{"<" + services_.playerName + "> " + text}}, true);
    }
}

void GameSession::startUsingSpyglass() {
    if (usingSpyglass_) return;
    usingSpyglass_ = true;
    playWorldSound("item.spyglass.use", SoundSource::Players, 1.0f, 1.0f);
    addStat("used/spyglass");
}

void GameSession::stopUsingSpyglass() {
    if (!usingSpyglass_) return;
    usingSpyglass_ = false;
    playWorldSound("item.spyglass.stop_using", SoundSource::Players, 1.0f, 1.0f);
}

std::vector<std::string> GameSession::benchmarkReport() const {
    const Benchmark& b = benchmark_;
    std::vector<std::string> lines;
    if (b.frame.empty()) {
        lines.push_back("benchmark: no frames were measured");
        return lines;
    }
    const float avgFrame = average(b.frame);
    lines.push_back(format("benchmark: %zu frames over %.1f s of flying at render distance %d", b.frame.size(), b.elapsed, renderDistance()));
    lines.push_back(format("  frame time (wall clock, includes the pacing sleep): avg %.2f ms, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f", static_cast<double>(avgFrame),
                           static_cast<double>(percentile(b.frame, 0.5)), static_cast<double>(percentile(b.frame, 0.95)),
                           static_cast<double>(percentile(b.frame, 0.99)), static_cast<double>(percentile(b.frame, 1.0))));
    lines.push_back(format("  CPU work per frame: avg %.2f ms, p50 %.2f, p95 %.2f, p99 %.2f, max %.2f", static_cast<double>(average(b.cpu)), static_cast<double>(percentile(b.cpu, 0.5)),
                           static_cast<double>(percentile(b.cpu, 0.95)), static_cast<double>(percentile(b.cpu, 0.99)), static_cast<double>(percentile(b.cpu, 1.0))));
    lines.push_back(format("  GPU time of the world pass: avg %.2f ms, p50 %.2f, p95 %.2f, max %.2f", static_cast<double>(average(b.gpu)), static_cast<double>(percentile(b.gpu, 0.5)),
                           static_cast<double>(percentile(b.gpu, 0.95)), static_cast<double>(percentile(b.gpu, 1.0))));
    const double busy = std::max(static_cast<double>(average(b.cpu)), static_cast<double>(average(b.gpu)));
    if (busy > 0.0) lines.push_back(format("  headroom: the slower of CPU and GPU averages %.2f ms, so roughly %.0f fps if nothing else limited it", busy, 1000.0 / busy));
    lines.push_back(format("  RAM (working set): start %.0f MB, end %.0f MB, peak %.0f MB", megabytes(b.startRss), megabytes(b.endRss), megabytes(b.peakRss)));
    lines.push_back("  " + b.finalStats);
    if (!b.workerStats.empty()) lines.push_back("  worker time (jobs x average = total, summed over the threads): " + b.workerStats);
    return lines;
}

}  // namespace falcon
