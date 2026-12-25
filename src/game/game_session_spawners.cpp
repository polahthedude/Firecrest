// GameSession: monster spawners (BaseSpawner) and campfires cooking (CampfireBlockEntity), and what blocks and the cold do to the player:
// cactus, berry bushes, campfires, wither roses, walls (suffocation), powder snow, and the totem of undying.
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/hazards.hpp"
#include "game_session_internal.hpp"

#include <cmath>

namespace falcon {

namespace {
bool isCampfire(const std::string& name) { return name == "campfire" || name == "soul_campfire"; }
}  // namespace

// The spawners and campfires within 64 blocks: found again once a second, as walking every storage of the world each tick would cost.
// Blocks that tick or sway need a block entity here, and those a structure or an older version put down have none (a sulfur pool saved before
// 2026-12-22, a banner before 2026-12-03): each chunk near the player is looked through once for them.
void GameSession::findBlockEntities() {
    if (lookedThrough_.size() > 512) lookedThrough_.clear();  // (far more than are near: looking again costs a moment and changes nothing)
    const int px = chunkOf(static_cast<int>(std::floor(player_.x))), pz = chunkOf(static_cast<int>(std::floor(player_.z)));
    int budget = 6;  // chunks a second
    for (int r = 0; r <= 4 && budget > 0; ++r) {
        for (int dz = -r; dz <= r && budget > 0; ++dz) {
            for (int dx = -r; dx <= r && budget > 0; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != r || !renderer_.level().isLoaded((px + dx) * 16, (pz + dz) * 16)) continue;
                if (!lookedThrough_.insert({dimension_, px + dx, pz + dz}).second) continue;
                --budget;
                eachBlockIn(px + dx, pz + dz, [this](Block b) {
                    const std::string& n = registry_->type(b).name;
                    return n == "potent_sulfur" || n.ends_with("_banner") || (dimension_ != 1 && (n == "magma_block" || n == "soul_sand"));
                }, [this](int x, int y, int z, Block b) {
                    if (const std::string& n = registry_->type(b).name; n == "magma_block" || n == "soul_sand") {  // (saved before bubble columns were there)
                        if (physics_ && isBlockNamed(renderer_.level().block(x, y + 1, z), "water")) physics_->blockPlaced(x, y, z);
                        return;
                    }
                    const bool banner = registry_->type(b).name != "potent_sulfur";
                    if (storages_.find({x, y, z}) != nullptr) return;
                    (void)storages_.ensure({x, y, z}, banner ? StorageKind::Banner : StorageKind::PotentSulfur);
                    if (banner) renderer_.remeshBlock(x, y, z);  // (out of the still mesh: it is drawn each frame now)
                });
            }
        }
    }
}

// Every block of a loaded chunk that `wanted` picks. A section is skipped by its palette alone, so a search for something rare is cheap.
void GameSession::eachBlockIn(int cx, int cz, const std::function<bool(Block)>& wanted, const std::function<void(int, int, int, Block)>& found) const {
    const auto chunk = renderer_.level().chunk(ChunkPos{cx, cz});
    if (!chunk) return;
    std::vector<std::pair<std::array<int, 3>, Block>> hits;  // (`found` may change blocks)
    for (std::size_t s = 0; s < chunk->sections.size(); ++s) {
        const SectionPtr& section = chunk->sections[s];
        if (!section || section->isUniform()) continue;
        if (section->packing != Packing::Wide && std::none_of(section->palette.begin(), section->palette.end(), wanted)) continue;
        for (int i = 0; i < kSectionVolume; ++i) {
            const Block b = section->atIndex(i);
            if (wanted(b)) hits.push_back({{cx * 16 + (i & 15), kMinY + static_cast<int>(s) * 16 + (i >> 8), cz * 16 + ((i >> 4) & 15)}, b});
        }
    }
    for (const auto& [p, b] : hits) found(p[0], p[1], p[2], b);
}

void GameSession::tickSpawners() {
    if (gameTime_ >= nearBlocksAt_) {
        nearBlocksAt_ = gameTime_ + 20;
        if (!remote_) findBlockEntities();
        nearSpawners_.clear();
        nearCampfires_.clear();
        nearGeysers_.clear();
        for (const auto& [pos, storage] : storages_.all()) {
            if (storage->kind != StorageKind::Spawner && storage->kind != StorageKind::Campfire && storage->kind != StorageKind::PotentSulfur) continue;
            const double dx = player_.x - pos[0], dy = player_.y - pos[1], dz = player_.z - pos[2];
            if (dx * dx + dy * dy + dz * dz > 64.0 * 64.0 || !renderer_.level().isLoaded(pos[0], pos[2])) continue;
            (storage->kind == StorageKind::Spawner ? nearSpawners_ : storage->kind == StorageKind::Campfire ? nearCampfires_ : nearGeysers_).push_back(pos);
        }
    }
    if (!remote_) for (const auto& pos : nearCampfires_) tickCampfire(pos);
    for (const auto& pos : nearSpawners_) tickSpawner(pos);
    for (const auto& pos : nearGeysers_) tickGeyser(pos);
}

// PotentSulfurBlockEntity's tickers. The block's state follows the water above and the magma or lava below (looked at every 10 ticks, not on
// the neighbour's change). Wet or dormant it lets off gas where its water ends, and whoever breathes that within three blocks gets nausea;
// dormant and erupting take turns on a countdown by the depth of the water; erupting or continuous it throws up what is in its column, six
// blocks of it to a block of water.
// ponytail: the player alone gets the nausea (a mob does nothing with it); no line-of-sight clip through walls beyond five samples; the
// countdown's random is not the game's seeded one; TNT and projectiles are not thrown. On a server: the gas, the plume, the roar and
// the player's own push (its state comes as block changes).
void GameSession::tickGeyser(const std::array<int, 3>& pos) {
    BlockStorage* s = storages_.find(pos);
    if (s == nullptr) return;
    const Level& level = renderer_.level();
    const auto [x, y, z] = pos;
    const Block block = level.block(x, y, z);
    if (registry_->type(block).name != "potent_sulfur") return;
    const auto at = [&](int bx, int by, int bz) { return level.block(bx, by, bz); };
    const auto passable = [&](int bx, int by, int bz) {
        const Block b = at(bx, by, bz);
        return registry_->state(b).has(kStateAir) || registry_->type(b).name == "water" || collisionShapes().boxes(b).empty();
    };
    const auto waterSource = [&](int bx, int by, int bz) {
        const Block b = at(bx, by, bz);
        return registry_->state(b).has(kStateWater) && (!registry_->state(b).has(kStateLiquid) || registry_->get(b, "level") == "0");
    };
    std::string state{registry_->get(block, "potent_sulfur_state")};
    if (gameTime_ % 10 == 0 && !remote_) {
        const Block below = at(x, y - 1, z);
        const bool flowing = registry_->state(below).has(kStateLiquid) && registry_->get(below, "level") != "0";
        const std::string next{geyserState(state, registry_->state(at(x, y + 1, z)).has(kStateWater), registry_->type(below).name, flowing)};
        if (next != state) {
            setBlock(x, y, z, registry_->with(block, "potent_sulfur_state", next));
            const std::array<double, 3> here = {x + 0.5, y + 0.5, z + 0.5};
            if (next == "continuous") playWorldSound("block.potent_sulfur.geyser_continuous_eruption", SoundSource::Blocks, 1.0f, 1.0f, &here);
            if (next == "dormant") s->timer[0] = 0;
            state = next;
        }
    }
    if (state == "dry") return;
    const int up = geyserSource([&](int dy) { return waterSource(x, y + dy, z); }, [&](int dy) { return passable(x, y + dy, z); });
    if (up == 0) return;
    const int water = up - 1, sy = y + up;
    const double cx = x + 0.5, cz = z + 0.5;
    const std::array<double, 3> mouth = {cx, sy + 0.5, cz};

    if (!remote_ && (state == "dormant" || state == "erupting") && gameTime_ % 20 == 0) {
        const bool dormant = state == "dormant";
        if (s->timer[0] <= 0) s->timer[0] = dormant ? 10 * (water - 1) + std::uniform_int_distribution<int>(15, 30)(rng_) : water - 1 + std::uniform_int_distribution<int>(1, 2)(rng_);
        if (--s->timer[0] <= 0) {
            state = dormant ? "erupting" : "dormant";
            setBlock(x, y, z, registry_->with(at(x, y, z), "potent_sulfur_state", state));
            if (dormant) playWorldSound("block.potent_sulfur.geyser_eruption", SoundSource::Blocks, 1.0f, 1.0f, &mouth);
        }
    }

    if (state == "wet" || state == "dormant") {
        if (gameTime_ % 20 == 0) {
            for (int i = 0; i < 8; ++i) {
                const double dx = (static_cast<double>(randomFloat()) - 0.5) * 3.0;
                const double dz = (static_cast<double>(randomFloat()) - 0.5) * 3.0;
                particles_.spawn("noxious_gas", cx + dx, mouth[1], cz + dz, 0.0, 0.0, 0.0);
            }
        }
        if (remote_ || gameTime_ % 10 != 0) return;  // (the nausea is the server's to give)
        const auto gassed = [&](double ex, double ey, double ez) {
            const int bx = static_cast<int>(std::floor(ex)), by = static_cast<int>(std::floor(ey)), bz = static_cast<int>(std::floor(ez));
            const double d2 = (ex - cx) * (ex - cx) + (ey - mouth[1]) * (ey - mouth[1]) + (ez - cz) * (ez - cz);
            // (in a block gas gets into, within three of the source, over water the source's can be seen from)
            if (d2 > 9.0 || !passable(bx, by, bz) || !waterSource(bx, static_cast<int>(std::floor(ey - 1.0)), bz)) return false;
            for (int i = 1; i < 6; ++i) {
                const double t = i / 6.0;
                if (!passable(static_cast<int>(std::floor(cx + (ex - cx) * t)), static_cast<int>(std::floor(sy - 0.5 + (ey - 1.0 - (sy - 0.5)) * t)),
                              static_cast<int>(std::floor(cz + (ez - cz) * t))))
                    return false;
            }
            return true;
        };
        if (!dead_ && info_.gameType != 3 && gassed(player_.x, player_.y + player_.eyeHeight(), player_.z)) addEffect({"nausea", 0, 80});
        if (mobSim_) {
            for (const Mob& m : mobSim_->mobs()) {
                if (!m.dead() && gassed(m.x, m.y + static_cast<double>(m.height) * 0.85, m.z)) (void)mobSim_->addEffect(m.id, {"nausea", 0, 80});
            }
        }
        return;
    }

    // erupting or continuous
    int height = 0;
    while (height < 6 * water && passable(x, y + 1 + height, z)) ++height;
    if (gameTime_ % 20 == 0) {
        for (int i = 0; i < 6 * water; ++i) {
            const double dx = (static_cast<double>(randomFloat()) - 0.5) * 0.6;
            const double dz = (static_cast<double>(randomFloat()) - 0.5) * 0.6;
            const double rise = 0.2 + static_cast<double>(randomFloat()) * 0.15 * water;
            particles_.spawn("geyser_plume", cx + dx, sy, cz + dz, 0.0, rise, 0.0);
        }
    }
    if (gameTime_ % 40 == 0)
        playWorldSound(state == "erupting" ? "block.potent_sulfur.geyser_eruption_active" : "block.potent_sulfur.geyser_continuous_eruption_active", SoundSource::Blocks, 1.0f, 1.0f, &mouth);
    const double limit = 0.3 + 0.1 * water, top = y + 1 + std::max(height, 1);
    const auto inColumn = [&](double px, double py, double pz, double half, double tall) {
        return px + half > x && px - half < x + 1 && pz + half > z && pz - half < z + 1 && py < top && py + tall > y + 1;
    };
    if (!dead_ && info_.gameType != 3 && mount_ == 0 && inColumn(player_.x, player_.y, player_.z, 0.3, 1.8)) {
        if (player_.vy > -0.5) player_.fallDistance = std::min(player_.fallDistance, 1.0);
        if (!player_.flying && player_.vy < limit) player_.vy += 0.2;
    }
    if (mobSim_) {
        for (Mob& m : mobSim_->mobs()) {
            if (m.dead() || (m.species->traits & kMobDragon) != 0 || !inColumn(m.x, m.y, m.z, m.width * 0.5, m.height)) continue;
            if (m.vy > -0.5) m.fallDistance = std::min(m.fallDistance, 1.0);
            if (m.vehicle == 0 && m.vy < limit) m.vy += 0.2;
        }
        for (Projectile& p : mobSim_->projectiles()) {
            if (p.stuck == 0 && p.vy < limit && inColumn(p.x, p.y, p.z, 0.25, 0.5)) p.vy += 0.2;
        }
    }
    if (physics_) {
        for (PrimedTnt& t : physics_->primedTnt()) {
            if (t.vy < limit && inColumn(t.x, t.y, t.z, 0.49, 0.98)) t.vy += 0.2, t.onGround = false;
        }
        for (FallingBlock& f : physics_->fallingBlocks()) {
            if (f.vy > -0.5) f.fallDistance = std::min(f.fallDistance, 1.0);
            if (f.vy < limit && inColumn(f.x, f.y, f.z, 0.49, 0.98)) f.vy += 0.2, f.onGround = false;
        }
    }
    for (ItemEntity& e : itemEntities_.items()) {
        if (e.vy < limit && inColumn(e.x, e.y, e.z, 0.125, 0.25)) e.vy += 0.2, e.onGround = false;
    }
}

// BaseSpawner.serverTick and clientTick with the defaults every generated spawner has: a player within 16, 200 to 800 ticks between goes, four
// tries a go within 4 blocks, and none while six of its kind are about.
// ponytail: a spawner's own settings (/setblock with NBT: another range, delay or custom_spawn_rules) are not read.
void GameSession::tickSpawner(const std::array<int, 3>& pos) {
    BlockStorage* s = storages_.find(pos);
    if (s == nullptr || !mobSim_) return;
    s->spinO = s->spin;
    const std::string id = spawnerMob(s->data);
    const MobSpecies* species = mobSpecies(id);
    const double cx = pos[0] + 0.5, cy = pos[1] + 0.5, cz = pos[2] + 0.5;
    const double dx = player_.x - cx, dy = player_.y - cy, dz = player_.z - cz;
    const SpawnerRules rules = spawnerRules(s->data);
    if (species == nullptr || dead_ || info_.gameType == 3 || dx * dx + dy * dy + dz * dz >= static_cast<double>(rules.playerRange) * rules.playerRange || !gameRuleOn("spawner_blocks_work")) return;
    const double px = pos[0] + randomFloat(), py = pos[1] + randomFloat(), pz = pos[2] + randomFloat();
    particles_.spawn("smoke", px, py, pz, 0.0, 0.0, 0.0);
    particles_.spawn("flame", px, py, pz, 0.0, 0.0, 0.0);
    int& delay = s->timer[0];
    s->spin += 1000.0f / (static_cast<float>(delay) + 200.0f);
    if (s->spin >= 360.0f) s->spin -= 360.0f, s->spinO -= 360.0f;
    if (delay > 0) {
        --delay;
        return;
    }
    if (remote_) return;
    const auto again = [&] {
        delay = rules.maxDelay <= rules.minDelay ? rules.minDelay : rules.minDelay + static_cast<int>(rng_() % static_cast<unsigned>(rules.maxDelay - rules.minDelay));
        nextSpawnerMob(s->data, randomFloat());
    };
    const bool monster = species->kind == MobKind::Hostile;
    if (monster && difficulty_ == 0) return;
    // (SpawnPlacements has no rule for these: any light, any ground)
    const bool anywhere = id == "villager" || id == "wandering_trader" || id == "allay" || id.ends_with("_golem");
    const bool anyLight = id == "blaze" || id == "magma_cube" || id == "silverfish";
    const float dark = dimension_ != 0 ? 0.0f : (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
    const Level& level = renderer_.level();
    float w = 0.6f, h = 1.8f;
    (void)MobRenderer::sizeOf(id, w, h);
    bool any = false;
    for (int i = 0; i < rules.count; ++i) {
        const float x1 = randomFloat(), x2 = randomFloat(), z1 = randomFloat(), z2 = randomFloat();
        const double x = cx + static_cast<double>(x1 - x2) * rules.range, z = cz + static_cast<double>(z1 - z2) * rules.range;
        const double y = pos[1] + static_cast<int>(rng_() % 3u) - 1;
        const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(y), bz = static_cast<int>(std::floor(z));
        const Aabb box{x - w / 2.0, y, z - w / 2.0, x + w / 2.0, y + h, z + w / 2.0};
        bool room = level.isLoaded(bx, bz);
        for (int ax = static_cast<int>(std::floor(box.minX)); ax <= static_cast<int>(std::floor(box.maxX)) && room; ++ax) {
            for (int az = static_cast<int>(std::floor(box.minZ)); az <= static_cast<int>(std::floor(box.maxZ)) && room; ++az) {
                for (int ay = by - 1; ay <= static_cast<int>(std::floor(box.maxY)) && room; ++ay) {  // (from one below: a fence stands taller than its block)
                    const Block b = level.block(ax, ay, az);
                    room = !collisionShapes().shape(b).intersects(box, ax, ay, az) && (ay < by || !registry_->state(b).has(kStateLiquid));
                }
            }
        }
        if (!room) continue;
        int sky = 0, block = 0;
        renderer_.lightAt(bx, by, bz, sky, block);
        if (const auto allowed = spawnerLightAllows(s->data, sky, block)) {
            if (!*allowed) continue;
        } else if (monster && !anyLight) {  // Monster.isDarkEnoughToSpawn
            if (dimension_ == 0 && (block > 0 || sky > static_cast<int>(rng_() % 32u))) continue;
            if (std::max(static_cast<float>(sky) - dark, static_cast<float>(block)) > (dimension_ == 0 ? static_cast<float>(rng_() % 8u) : 7.0f)) continue;
        } else if (species->kind == MobKind::Passive && !anywhere && (std::max(sky, block) <= 8 || registry_->type(level.block(bx, by - 1, bz)).name != "grass_block")) {
            continue;  // Animal.checkAnimalSpawnRules
        }
        int about = 0;
        for (const Mob& m : mobSim_->mobs()) {
            const double reach = rules.range + 0.5;
            if (!m.dead() && m.species == species && std::abs(m.x - cx) <= reach && std::abs(m.y - cy) <= reach && std::abs(m.z - cz) <= reach) ++about;
        }
        if (about >= rules.maxNearby) {
            again();
            return;
        }
        if (mobSim_->occupied(box) || (!dead_ && player_.boundingBox().intersects(box))) continue;
        Mob* m = mobSim_->spawn(id, x, y, z, false);
        if (m == nullptr) continue;
        m->yaw = m->yawo = randomFloat() * 360.0f;
        any = true;
        for (int k = 0; k < 20; ++k) {  // (LevelEvent 2004 round the cage, spawnAnim round the mob)
            const auto off = [this] { return (static_cast<double>(randomFloat()) - 0.5) * 2.0; };
            particles_.spawn(k % 2 == 0 ? "smoke" : "flame", cx + off(), cy + off(), cz + off(), 0.0, 0.0, 0.0);
            if (k % 2 == 0) particles_.spawn("poof", x + off() * w, y + randomFloat() * h, z + off() * w, off() * 0.02, off() * 0.02, off() * 0.02);
        }
    }
    if (any) again();
}

// SpawnEggItem.useOn on a spawner: its mob is the egg's from now on.
bool GameSession::setSpawnerMob(int x, int y, int z, const std::string& id) {
    if (registry_->type(renderer_.level().block(x, y, z)).name != "spawner") return false;
    BlockStorage& s = storages_.ensure({x, y, z}, StorageKind::Spawner);
    falcon::setSpawnerMob(s.data, id);
    s.timer[0] = 20;
    nearBlocksAt_ = 0;
    return true;
}

// CampfireBlock.useItemOn: one of a food that a campfire cooks goes on the first free of its four places, lit or not.
bool GameSession::useCampfire(int x, int y, int z) {
    if (!isCampfire(registry_->type(renderer_.level().block(x, y, z)).name)) return false;
    ItemStack& held = inventory_.selectedItem();
    const auto recipes = currentRecipeManager();
    const CookingRecipe* recipe = held.isEmpty() || !recipes ? nullptr : recipes->findCooking(CookingKind::Campfire, held);
    if (recipe == nullptr) return false;
    BlockStorage& s = storages_.ensure({x, y, z}, StorageKind::Campfire);
    for (int i = 0; i < 4; ++i) {
        if (!s.items.item(i).isEmpty()) continue;
        s.items.item(i) = held.copyWithCount(1);
        s.timer[static_cast<std::size_t>(i)] = 0;
        s.timerTotal[static_cast<std::size_t>(i)] = recipe->cookingTime;
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        ++stats_["custom/interact_with_campfire"];
        nearBlocksAt_ = 0;
        swingArm();
        return true;
    }
    return true;  // (full: the click does nothing more)
}

// CampfireBlockEntity.cookTick / cooldownTick: lit, each food cooks and falls off done; out, it cools two ticks a tick.
void GameSession::tickCampfire(const std::array<int, 3>& pos) {
    BlockStorage* s = storages_.find(pos);
    if (s == nullptr) return;
    const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
    if (!isCampfire(registry_->type(b).name)) return;
    const bool lit = registry_->get(b, "lit") == "true";
    for (int i = 0; i < 4; ++i) {
        ItemStack& food = s->items.item(i);
        if (food.isEmpty()) continue;
        int& cooked = s->timer[static_cast<std::size_t>(i)];
        if (!lit) {
            cooked = std::max(0, cooked - 2);
            continue;
        }
        if (randomFloat() < 0.04f) {  // (CampfireBlockEntity.particleTick: smoke over each food)
            const auto at = campfirePlace(b, i);
            for (int k = 0; k < 4; ++k) particles_.spawn("smoke", pos[0] + at[0], pos[1] + 0.5, pos[2] + at[1], 0.0, 5.0e-4, 0.0);
        }
        if (++cooked < s->timerTotal[static_cast<std::size_t>(i)]) continue;
        const auto recipes = currentRecipeManager();
        const CookingRecipe* recipe = recipes ? recipes->findCooking(CookingKind::Campfire, food) : nullptr;
        const ItemStack done = recipe != nullptr ? recipe->result : food;
        food = ItemStack();
        itemEntities_.spawn(done, pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5, (randomFloat() - 0.5) * 0.1, 0.2, (randomFloat() - 0.5) * 0.1, 10, randomFloat() * 6.2831855f);
    }
}

// Where food `i` lies on a campfire, from the block's corner: the four corners, turned with the block.
std::array<double, 2> GameSession::campfirePlace(Block campfire, int i) const {
    const std::string_view facing = registry_->get(campfire, "facing");
    const int base = facing == "west" ? 1 : facing == "north" ? 2 : facing == "east" ? 3 : 0;
    const double yaw = ((i + base) & 3) * 1.5707963267948966, c = std::cos(yaw), s = std::sin(yaw);
    return {0.5 + (-0.3125 * c + 0.3125 * s), 0.5 + (-0.3125 * s - 0.3125 * c)};
}

// SpawnerRenderer (the mob turning in its cage) and CampfireRenderer (the food lying on the fire).
void GameSession::renderSpawners(const std::array<double, 3>& camPos) {
    const auto caged = [&](const std::array<int, 3>& pos, const std::string& id, bool baby, float turned) {
        float w = 0.6f, h = 1.8f;
        if (!mobs_ || !MobRenderer::supports(id) || !MobRenderer::sizeOf(id, w, h)) return;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(pos[0], pos[1], pos[2], sky, block);
        MobPose pose;
        pose.baby = baby;
        pose.sizeScale = 0.53125f / std::max(1.0f, std::max(w, h));
        pose.position = {pos[0] + 0.5, pos[1] + 0.2, pos[2] + 0.5};
        pose.bodyYaw = turned * -10.0f;
        pose.lean = 30.0f;  // (SpawnerRenderer: tipped 30 degrees)
        pose.ageTicks = playerAgeTicks_ + partialTick_;
        pose.onGround = false;  // (it hangs there: a bee beats its wings)
        pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        mobs_->render(renderer_.viewProjection(), camPos, id, pose);
    };
    for (const auto& pos : nearSpawners_) {
        if (const BlockStorage* s = storages_.find(pos)) caged(pos, spawnerMob(s->data), false, s->spinO + (s->spin - s->spinO) * static_cast<float>(partialTick_));
    }
    for (const auto& [pos, t] : trialSpawners_) {  // TrialSpawnerRenderer: the same cage, while it waits or fights
        const double dx = pos[0] - camPos[0], dy = pos[1] - camPos[1], dz = pos[2] - camPos[2];
        if (t.cagedMob.empty() || dx * dx + dy * dy + dz * dz > 64.0 * 64.0 || !renderer_.level().isLoaded(pos[0], pos[2])) continue;
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(b).name != "trial_spawner" || trialSpinSpeed(registry_->get(b, "trial_spawner_state")) <= 0.0) continue;
        caged(pos, t.cagedMob, t.cagedBaby, static_cast<float>(t.spinO + (t.spin - t.spinO) * partialTick_));
    }
    for (const auto& pos : nearCampfires_) {
        BlockStorage* s = storages_.find(pos);
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (s == nullptr || !isCampfire(registry_->type(b).name)) continue;
        const std::string_view facing = registry_->get(b, "facing");
        const int base = facing == "west" ? 1 : facing == "north" ? 2 : facing == "east" ? 3 : 0;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(pos[0], pos[1], pos[2], sky, block);
        for (int i = 0; i < 4; ++i) {
            if (s->items.item(i).isEmpty()) continue;
            const auto at = campfirePlace(b, i);
            hand_.renderLying(renderer_, renderer_.viewProjection(), s->items.item(i), {pos[0] + at[0] - camPos[0], pos[1] + 0.44921875 - camPos[1], pos[2] + at[1] - camPos[2]},
                              static_cast<float>(((i + base) & 3) * 90), sky, block);
        }
    }
}

// What the blocks the player stands in do (Block.entityInside), suffocation in a wall (LivingEntity.baseTick) and freezing (aiStep).
void GameSession::tickHazards() {
    if (remote_ || !ready_) return;  // (on a server the frost is what it says)
    if (!survivalBars() || dead_) {
        frozenTicks_ = 0;
        return;
    }
    const Level& level = renderer_.level();
    const Aabb box = player_.boundingBox();
    const double moved = std::max(std::abs(player_.x - player_.xo), std::abs(player_.z - player_.zo));
    const bool fireproof = effects_.level("fire_resistance") >= 0 || !gameRuleOn("fire_damage");
    const ItemStack& boots = inventory_.item(Inventory::kFeet);
    bool inPowderSnow = false;
    constexpr double kEdge = 1.0e-5;
    for (int y = static_cast<int>(std::floor(box.minY + kEdge)); y <= static_cast<int>(std::floor(box.maxY - kEdge)) && !dead_; ++y) {
        for (int x = static_cast<int>(std::floor(box.minX + kEdge)); x <= static_cast<int>(std::floor(box.maxX - kEdge)) && !dead_; ++x) {
            for (int z = static_cast<int>(std::floor(box.minZ + kEdge)); z <= static_cast<int>(std::floor(box.maxZ - kEdge)) && !dead_; ++z) {
                const Block b = level.block(x, y, z);
                if (registry_->isAir(b)) continue;
                const std::string& name = registry_->type(b).name;
                if (name == "cactus") {
                    hurt(1.0f, false, false, DamageKind::Generic, "cactus");
                } else if (name == "sweet_berry_bush") {
                    if (moved >= 0.003 && registry_->get(b, "age") != "0") hurt(1.0f, false, false, DamageKind::Generic, "sweetBerryBush");
                } else if (name == "wither_rose") {
                    if (difficulty_ != 0) addEffect({"wither", 0, 40, true});
                } else if (burnTicks_ > 0 && (name == "water_cauldron" || name == "powder_snow_cauldron") && box.minY < y + 0.9375) {
                    burnTicks_ = 0;  // LayeredCauldronBlock.entityInside
                    setBlock(x, y, z, drainedCauldron(b));
                    playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
                } else if (name == "lava_cauldron" && box.minY < y + 0.9375) {  // LavaCauldronBlock.entityInside: as in lava
                    ignitePlayer(300);
                    if (!fireproof) hurt(4.0f, false, false, DamageKind::Fire, "lava");
                } else if (name == "powder_snow") {
                    inPowderSnow = true;
                } else if (isCampfire(name)) {
                    if (!fireproof && registry_->get(b, "lit") == "true" && (boots.isEmpty() || enchantmentLevel(boots, "frost_walker") == 0))
                        hurt(name == "soul_campfire" ? 2.0f : 1.0f, false, false, DamageKind::Fire, "campfire");
                }
            }
        }
    }
    if (dead_) return;
    // Entity.isInWall: a sliver at eye height, 0.8 of the width, inside a block that suffocates.
    if (sleepTicks_ < 0) {
        const double eye = player_.eyeY(), r = 0.24;
        const Aabb sliver{player_.x - r, eye - 5.0e-7, player_.z - r, player_.x + r, eye + 5.0e-7, player_.z + r};
        const int ey = static_cast<int>(std::floor(eye));
        bool inWall = false;
        for (int x = static_cast<int>(std::floor(sliver.minX)); x <= static_cast<int>(std::floor(sliver.maxX)); ++x) {
            for (int z = static_cast<int>(std::floor(sliver.minZ)); z <= static_cast<int>(std::floor(sliver.maxZ)); ++z) {
                if (!level.isLoaded(x, z)) continue;
                const Block b = level.block(x, ey, z);
                inWall = inWall || (registry_->state(b).has(kStateFullCollision) && suffocates(registry_->type(b).name));
            }
        }
        if (inWall) hurt(1.0f, false, true, DamageKind::Generic, "inWall");
    }
    if (dead_) return;
    // Freezing: 140 ticks in powder snow or under the Freezing effect (both: half that) without a piece of leather and not on fire, then a
    // point every 40 (a half more under the effect); out of it, it thaws twice as fast.
    bool leather = false;
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        const ItemStack& worn = inventory_.item(slot);
        leather = leather || (!worn.isEmpty() && worn.type().name.starts_with("leather_"));
    }
    const bool freezing = effects_.level("freezing") >= 0, canFreeze = !leather && (inPowderSnow || burnTicks_ <= 0);
    frozenTicks_ = (inPowderSnow || freezing) && canFreeze ? std::min(kFrozenFully, frozenTicks_ + (inPowderSnow ? 1 : 0) + (freezing ? 1 : 0)) : std::max(0, frozenTicks_ - 2);
    if (inPowderSnow && burnTicks_ > 0) {
        burnTicks_ = 0;
        playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
    }
    if (frozenTicks_ >= kFrozenFully && gameTime_ % 40 == 0 && canFreeze && gameRuleOn("freeze_damage")) hurt(freezing ? 1.5f : 1.0f, false, true, DamageKind::Generic, "freeze");
}

// LivingEntity.checkTotemDeathProtection: a totem in either hand is used up instead of its holder (not for the void or /kill).
bool GameSession::useTotem() {
    ItemStack* totem = nullptr;
    for (ItemStack* hand : {&inventory_.selectedItem(), &inventory_.offhand()}) {
        if (totem == nullptr && !hand->isEmpty() && hand->type().name == "totem_of_undying") totem = hand;
    }
    if (totem == nullptr) return false;
    totemShown_ = *totem;
    totemShown_.count = 1;
    totemTicks_ = kTotemTicks;
    totem->shrink(1);
    if (totem->isEmpty()) *totem = ItemStack();
    ++stats_["used/totem_of_undying"];
    advancementEvent("used_totem", "totem_of_undying");
    effects_.clear();
    vitals_.maxHealth = 20.0f;
    vitals_.health = 1.0f;
    absorption_ = 0.0f;
    addEffect({"regeneration", 1, 900, true});
    addEffect({"absorption", 1, 100, true});
    addEffect({"fire_resistance", 0, 800, true});
    playWorldSound("item.totem.use", SoundSource::Players, 1.0f, 1.0f);
    return true;  // (its burst: totemBurst, for thirty ticks)
}

// GameRenderer.renderItemActivationAnimation: the used totem swells up in the middle of the screen, holds, and shrinks away, for two seconds.
void GameSession::drawTotem(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (totemTicks_ <= 0) return;
    const double t = std::clamp((kTotemTicks - totemTicks_ + partialTick_) / kTotemTicks, 0.0, 1.0);
    const float size = static_cast<float>(guiHeight * (0.12 + 0.42 * std::sin(t * 3.14159265358979))) / 16.0f;
    g.pushPose();
    g.pose().translate(static_cast<float>(guiWidth) * 0.5f, static_cast<float>(guiHeight) * 0.5f);
    g.pose().scale(size);
    drawItem(g, itemIcons_, totemShown_, -8, -8);
    g.popPose();
}

// WeavingMobEffect.onMobRemoved: two or three cobwebs in the open cells just round it that have a full block below.
void GameSession::weaveCobwebs(double x, double y, double z) {
    const auto web = registry_->find("cobweb");
    if (!web) return;
    int left = 2 + static_cast<int>(rng_() % 2u);
    for (int tries = 0; tries < 15 && left > 0; ++tries) {
        const int bx = static_cast<int>(std::floor(x)) + static_cast<int>(rng_() % 3u) - 1, by = static_cast<int>(std::floor(y)) + static_cast<int>(rng_() % 3u) - 1,
                  bz = static_cast<int>(std::floor(z)) + static_cast<int>(rng_() % 3u) - 1;
        const Level& level = renderer_.level();
        if (!registry_->state(level.block(bx, by, bz)).has(kStateReplaceable) || !registry_->state(level.block(bx, by - 1, bz)).has(kStateFullCollision)) continue;
        setBlock(bx, by, bz, *web);
        --left;
    }
}

}  // namespace falcon
