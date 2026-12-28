// GameSession: trial spawners (TrialSpawner, TrialSpawnerConfig) in the trial chambers.
#include "falcon/assets/data_packs.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/vault.hpp"
#include "game_session_internal.hpp"

#include <sstream>
#include <cmath>
#include <fstream>
#include <cstdio>

namespace falcon {

namespace {
// TrialSpawnerConfig with its defaults.
struct TrialConfig {
    float totalMobs = 6.0f, simultaneous = 2.0f;
    int ticksBetween = 40, spawnRange = 4;
    struct Choice {
        std::string id;
        int weight = 1;
        bool baby = false;
        std::string equipment;  // a loot table of what it wears and holds
    };
    std::vector<Choice> potentials;
    std::vector<std::pair<std::string, int>> eject = {{"spawners/trial_chamber/consumables", 1}, {"spawners/trial_chamber/key", 1}};  // loot table, weight
};

std::string plainId(std::string id) {
    if (id.rfind("minecraft:", 0) == 0) id.erase(0, 10);
    return id;
}

// A choice of a list by weight.
template <class T, class Weight>
const T* weighted(const std::vector<T>& list, std::uint32_t roll, Weight weight) {
    int sum = 0;
    for (const T& e : list) sum += std::max(1, weight(e));
    int at = sum > 0 ? static_cast<int>(roll % static_cast<unsigned>(sum)) : 0;
    for (const T& e : list) {
        if ((at -= std::max(1, weight(e))) < 0) return &e;
    }
    return nullptr;
}

const TrialConfig& readTrialConfig(const std::filesystem::path& dataRoot, const std::string& name) {
    static std::map<std::string, TrialConfig> known;  // (asked for every tick of a trial)
    if (const auto it = known.find(name); it != known.end()) return it->second;
    TrialConfig& c = known[name];
    std::istringstream in = datapacks::open(dataRoot / "data" / "minecraft" / "trial_spawner" / (name + ".json"));
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object()) return c;
    c.totalMobs = doc.value("total_mobs", c.totalMobs);
    c.simultaneous = doc.value("simultaneous_mobs", c.simultaneous);
    c.ticksBetween = doc.value("ticks_between_spawn", c.ticksBetween);
    c.spawnRange = doc.value("spawn_range", c.spawnRange);
    if (doc.contains("spawn_potentials") && doc["spawn_potentials"].is_array()) {
        for (const nlohmann::json& p : doc["spawn_potentials"]) {
            if (!p.contains("data") || !p["data"].contains("entity")) continue;
            const nlohmann::json& entity = p["data"]["entity"];
            TrialConfig::Choice choice;
            choice.id = plainId(entity.value("id", std::string()));
            choice.weight = p.value("weight", 1);
            if (const auto baby = entity.find("IsBaby"); baby != entity.end()) choice.baby = baby->is_boolean() ? baby->get<bool>() : baby->is_number() && baby->get<int>() != 0;
            if (const auto gear = p["data"].find("equipment"); gear != p["data"].end() && gear->is_object()) choice.equipment = plainId(gear->value("loot_table", std::string()));
            c.potentials.push_back(std::move(choice));
        }
    }
    if (doc.contains("loot_tables_to_eject") && doc["loot_tables_to_eject"].is_array()) {
        c.eject.clear();
        for (const nlohmann::json& e : doc["loot_tables_to_eject"]) c.eject.emplace_back(plainId(e.value("data", std::string())), e.value("weight", 1));
    }
    return c;
}
}  // namespace

// TrialSpawnerState.spinningMobSpeed: how fast the mob in the cage turns; 0: there is none to see.
double trialSpinSpeed(std::string_view state) { return state == "waiting_for_players" ? 200.0 : state == "active" ? 1000.0 : 0.0; }

// A trial spawner's block was made by a structure (its config from the template's normal_config).
void GameSession::addTrialSpawner(int x, int y, int z, const std::string& config) {
    TrialSpawnerState& t = trialSpawners_[{x, y, z}];
    t.config = config;
}

// TrialSpawner.tickServer for one player: waiting until a survival player is within 14 and in sight; then active: the config's mobs, at
// most `simultaneous_mobs` at a time, `ticks_between_spawn` apart, within `spawn_range` of it, until `total_mobs` have come; when the last
// is dead it ejects a reward (one of the config's tables) and cools down for 30 minutes. A player with bad omen (which turns to trial omen)
// or trial omen makes it ominous: the mobs there are go, and stronger ones come from the ominous config, in lent armour, while items fall
// from the air every eight seconds. The omen also wakes a spawner that is cooling down.
// The per-player additions are for the second player on, so there are none here. ponytail: only the cooldown is saved; a trial under way
// when the world is left starts again.
void GameSession::tickTrialSpawners() {
    if (ready_) {  // (TrialSpawner.tickClient: its flames and smoke every tick, near the player)
        for (const auto& [pos, t] : trialSpawners_) {
            const double dx = player_.x - pos[0], dy = player_.y - pos[1], dz = player_.z - pos[2];
            if (dx * dx + dy * dy + dz * dz >= 48.0 * 48.0) continue;
            particles_.animateTick(renderer_, pos[0], pos[1], pos[2]);
            const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
            if (registry_->type(b).name != "trial_spawner") continue;
            const std::string_view state = registry_->get(b, "trial_spawner_state");
            if ((state != "waiting_for_players" && state != "active") || randomFloat() > 0.02f) continue;  // (it hums while it may still call something)
            const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            const float volume = randomFloat() * 0.25f + 0.75f, pitch = randomFloat() + 0.5f;
            playWorldSound(registry_->get(b, "ominous") == "true" ? "block.trial_spawner.ambient_ominous" : "block.trial_spawner.ambient", SoundSource::Blocks, volume, pitch, &at);
        }
        for (auto& [pos, t] : trialSpawners_) {  // (and the mob in its cage turns, faster the sooner the next one comes)
            t.spinO = t.spin;
            const double speed = trialSpinSpeed(registry_->get(renderer_.level().block(pos[0], pos[1], pos[2]), "trial_spawner_state"));
            if (speed <= 0.0) continue;
            if (!remote_ && t.cagedMob.empty() && !t.config.empty()) {
                if (const TrialConfig& c = readTrialConfig(dataRoot_, t.config); !c.potentials.empty()) t.cagedMob = c.potentials.front().id, t.cagedBaby = c.potentials.front().baby;
            }
            const long long wait = remote_ ? std::max(0LL, t.nextAt - static_cast<long long>(gameTime_)) : t.phase == 1 ? std::max(0, t.nextSpawn) : 0;
            t.spin += speed / (static_cast<double>(wait) + 200.0);
            if (t.spin >= 360.0) t.spin -= 360.0, t.spinO -= 360.0;
        }
    }
    if (remote_ || !mobSim_ || trialSpawners_.empty()) return;
    const Level& level = renderer_.level();
    for (auto& [pos, t] : trialSpawners_) {
        const double cx = pos[0] + 0.5, cy = pos[1] + 0.5, cz = pos[2] + 0.5;
        const double ddx = player_.x - cx, ddz = player_.z - cz;
        if (ddx * ddx + ddz * ddz > 48.0 * 48.0) continue;
        const Block b = level.block(pos[0], pos[1], pos[2]);
        if (registry_->type(b).name != "trial_spawner") continue;
        const auto setState = [&](const char* state) {
            const Block now = level.block(pos[0], pos[1], pos[2]);
            if (registry_->get(now, "trial_spawner_state") != state) setBlock(pos[0], pos[1], pos[2], registry_->with(now, "trial_spawner_state", state));
        };
        const std::array<double, 3> at = {cx, cy, cz};
        const bool ominous = registry_->get(b, "ominous") == "true";
        const auto setOminous = [&](bool on) {
            const Block now = level.block(pos[0], pos[1], pos[2]);
            setBlock(pos[0], pos[1], pos[2], registry_->with(now, "ominous", on ? "true" : "false"));
        };
        std::string configName = t.config;
        if (ominous && configName.ends_with("/normal")) configName.replace(configName.size() - 6, 6, "ominous");
        const auto seesPlayer = [&] {
            const double d = std::sqrt(ddx * ddx + (player_.y - cy) * (player_.y - cy) + ddz * ddz);
            if (t.config.empty() || dead_ || (info_.gameType != 0 && info_.gameType != 2) || d > 14.0) return false;
            bool clear = true;  // (in sight: no full block on the line)
            for (int i = 1; i < static_cast<int>(d * 2.0) && clear; ++i) {
                const double f = i / (d * 2.0);
                const int sx = static_cast<int>(std::floor(cx + (player_.x - cx) * f)), sy = static_cast<int>(std::floor(cy + (player_.eyeY() - cy) * f)),
                          sz = static_cast<int>(std::floor(cz + (player_.z - cz) * f));
                if (sx == pos[0] && sy == pos[1] && sz == pos[2]) continue;  // (its own block)
                clear = !registry_->state(level.block(sx, sy, sz)).has(kStateFullCollision);
            }
            return clear;
        };
        const auto detected = [&](const char* particle) {  // (LevelEvents 3013, 3019 and 3020: a ring of flames round the spawner)
            for (int i = 0; i < 35; ++i) {
                const double px = cx + static_cast<double>(randomFloat() - 0.5f) * 1.3, pz = cz + static_cast<double>(randomFloat() - 0.5f) * 1.3;
                particles_.spawn(particle, px, pos[1] + 0.1 + static_cast<double>(randomFloat()) * 1.2, pz, 0.0, 0.0, 0.0);
            }
        };
        const auto looksNow = [&] { return (gameTime_ + pos[0] * 7 + pos[1] * 3 + pos[2]) % 20 == 0; };  // (once a second, not all in one tick)
        // PlayerDetector and TrialSpawnerStateData.tryDetectPlayers: does the omen of a player in sight make it ominous now?
        const auto takesOmen = [&] {
            if (ominous) return false;
            const int bad = effects_.level("bad_omen");
            if ((bad < 0 && effects_.level("trial_omen") < 0) || !seesPlayer()) return false;
            if (bad >= 0) {
                (void)effects_.remove("bad_omen");
                addEffect({"trial_omen", 0, 18000 * (bad + 1), true});
            }
            for (const int id : t.mobs) {
                if (const Mob* m = mobSim_->find(id); m != nullptr && !m->dead()) {
                    for (int i = 0; i < 12; ++i) particles_.spawn("poof", m->x, m->y + static_cast<double>(randomFloat() * m->height), m->z, 0.0, 0.02, 0.0);
                }
            }
            (void)mobSim_->remove([&](const Mob& m) { return std::find(t.mobs.begin(), t.mobs.end(), m.id) != t.mobs.end(); });
            t.mobs.clear();
            t.phase = 1;
            t.spawned = 0;
            t.nextSpawn = 40;
            t.itemAt = gameTime_ + 160;
            t.dispensing.clear();
            setOminous(true);
            setState("active");
            playWorldSound("block.trial_spawner.ominous_activate", SoundSource::Blocks, 1.0f, 1.0f, &at);
            detected("trial_spawner_detection_ominous");
            return true;
        };
        if (t.phase != 2 && looksNow() && takesOmen()) continue;
        if (t.phase == 0) {
            if (!looksNow() || !seesPlayer()) continue;
            t.phase = 1;
            t.spawned = 0;
            t.nextSpawn = 40;
            t.itemAt = gameTime_ + 160;
            t.mobs.clear();
            setState("active");
            playWorldSound("block.trial_spawner.detect_player", SoundSource::Blocks, 1.0f, 1.0f, &at);
            detected(ominous ? "trial_spawner_detection_ominous" : "trial_spawner_detection");
        } else if (t.phase == 1) {
            const TrialConfig& config = readTrialConfig(dataRoot_, configName);
            if (ominous && gameTime_ >= t.itemAt && loot_) {  // TrialSpawnerState.spawnOminousOminousItemSpawner
                if (t.dispensing.empty()) t.dispensing = loot_->rollTable("spawners/trial_chamber/items_to_drop_when_ominous", rng_, false);
                std::erase_if(t.dispensing, [](const ItemStack& s) { return s.isEmpty(); });
                std::vector<std::array<double, 3>> over;  // the tops of those it may fall on: the trial's mobs, or the player, half and half
                const auto within = [&](double x, double y, double z) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) + (z - cz) * (z - cz) <= 14.0 * 14.0; };
                if ((rng_() & 1u) != 0) {
                    for (const int id : t.mobs) {
                        if (const Mob* m = mobSim_->find(id); m != nullptr && !m->dead() && within(m->x, m->y, m->z)) over.push_back({m->x, m->y + static_cast<double>(m->height), m->z});
                    }
                } else if (!dead_ && (info_.gameType == 0 || info_.gameType == 2) && within(player_.x, player_.y, player_.z)) {
                    over.push_back({player_.x, player_.y + 1.8, player_.z});
                }
                const ItemStack* pick = weighted(t.dispensing, rng_(), [](const ItemStack& s) { return s.count; });
                if (!over.empty() && pick != nullptr) {
                    const std::array<double, 3> top = over[rng_() % over.size()];
                    const int bx = static_cast<int>(std::floor(top[0])), bz = static_cast<int>(std::floor(top[2]));
                    int by = static_cast<int>(std::floor(top[1]));
                    const int highest = static_cast<int>(std::floor(top[1] + 2.0 + static_cast<double>(rng_() % 4u)));
                    while (by < highest && collisionShapes().boxes(level.block(bx, by + 1, bz)).empty()) ++by;  // (up to a ceiling)
                    if (collisionShapes().boxes(level.block(bx, by, bz)).empty()) {
                        OminousItem item;
                        item.at = {bx + 0.5, by + 0.5, bz + 0.5};
                        item.stack = pick->copyWithCount(1);
                        item.life = 60 + static_cast<int>(rng_() % 61u);
                        playWorldSound("block.trial_spawner.spawn_item_begin", SoundSource::Blocks, 1.0f, 1.0f, &item.at);
                        ominousItems_.push_back(std::move(item));
                        t.itemAt = gameTime_ + 160;
                    }
                }
            }
            std::erase_if(t.mobs, [&](int id) {
                const Mob* m = mobSim_->find(id);
                return m == nullptr || m->dead();
            });
            const int total = std::max(1, static_cast<int>(config.totalMobs)), simultaneous = std::max(1, static_cast<int>(config.simultaneous));
            if (t.spawned >= total && t.mobs.empty()) {
                t.phase = 2;
                t.nextSpawn = 40;
                setState("ejecting_reward");
                continue;
            }
            if (t.spawned >= total || static_cast<int>(t.mobs.size()) >= simultaneous || --t.nextSpawn > 0 || config.potentials.empty()) continue;
            const TrialConfig::Choice& choice = *weighted(config.potentials, rng_(), [](const TrialConfig::Choice& c) { return c.weight; });
            for (int tries = 0; tries < 10; ++tries) {  // TrialSpawner.spawnMob: a free place within spawn_range, on something to stand on
                const int r = config.spawnRange;
                const int sx = pos[0] + static_cast<int>(rng_() % static_cast<unsigned>(2 * r + 1)) - r, sz = pos[2] + static_cast<int>(rng_() % static_cast<unsigned>(2 * r + 1)) - r;
                const int sy = pos[1] + static_cast<int>(rng_() % 3u) - 1;
                if (!registry_->isAir(level.block(sx, sy, sz)) || !registry_->isAir(level.block(sx, sy + 1, sz)) || !registry_->state(level.block(sx, sy - 1, sz)).has(kStateFullCollision)) continue;
                if (Mob* m = mobSim_->spawn(choice.id, sx + 0.5, sy, sz + 0.5, true)) {
                    if (!choice.equipment.empty() && loot_) Mobs::lendGear(*m, loot_->rollTable(choice.equipment, rng_, false));
                    if (choice.baby) {
                        m->growth = -24000;
                        m->fitSize();
                    }
                    t.mobs.push_back(m->id);
                    ++t.spawned;
                    t.nextSpawn = config.ticksBetween;
                    const std::array<double, 3> where = {sx + 0.5, static_cast<double>(sy), sz + 0.5};
                    playWorldSound("block.trial_spawner.spawn_mob", SoundSource::Blocks, 1.0f, 1.0f, &where);
                }
                break;
            }
        } else if (t.phase == 2) {
            if (--t.nextSpawn > 0) continue;
            const TrialConfig& config = readTrialConfig(dataRoot_, configName);
            const auto* table = weighted(config.eject, rng_(), [](const std::pair<std::string, int>& e) { return e.second; });
            if (loot_ && table != nullptr) {  // (one roll of the reward for the one player)
                for (const ItemStack& item : loot_->rollTable(table->first, rng_, false)) {
                    if (!item.isEmpty()) itemEntities_.spawn(item, cx, pos[1] + 1.3, cz, 0.0, 0.25, 0.0, 10, randomFloat() * 6.2831855f);
                }
                playWorldSound("block.trial_spawner.eject_item", SoundSource::Blocks, 1.0f, 1.0f, &at);
            }
            t.phase = 3;
            t.cooldownUntil = gameTime_ + 36000;
            setState("cooldown");
        } else if (gameTime_ >= t.cooldownUntil) {
            t.phase = 0;
            setState("waiting_for_players");
            if (ominous) setOminous(false);
        }
    }
}

// OminousItemSpawner: three to six seconds in the air, then the item falls: shot down when it is a thing that is thrown or shot.
void GameSession::tickOminousItems() {
    std::erase_if(ominousItems_, [this](OminousItem& o) {
        ++o.age;
        if (gameTime_ % 5 == 0) {
            for (int i = 0; i < 2; ++i) {
                const auto off = [this] { return static_cast<double>(randomFloat() + randomFloat() - 1.0f) * 0.8; };
                const double dx = off(), dy = off(), dz = off();
                particles_.spawn("ominous_spawning", o.at[0] + dx, o.at[1] + dy, o.at[2] + dz, -dx * 0.05, -dy * 0.05, -dz * 0.05);
            }
        }
        if (o.age == o.life - 36) playWorldSound("block.trial_spawner.about_to_spawn_item", SoundSource::Neutral, 1.0f, 1.0f, &o.at);
        if (o.age < o.life) return false;
        const int x = static_cast<int>(std::floor(o.at[0])), y = static_cast<int>(std::floor(o.at[1])), z = static_cast<int>(std::floor(o.at[2]));
        if (dispenseSpecial(x, y, z, 0, o.stack) == 0) itemEntities_.spawn(o.stack, o.at[0], o.at[1], o.at[2], 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
        playWorldSound("block.trial_spawner.spawn_item", SoundSource::Blocks, 1.0f, 1.0f, &o.at);
        for (int i = 0; i < 10; ++i) {
            particles_.spawn("soul_fire_flame", o.at[0] + static_cast<double>(randomFloat() - 0.5f), o.at[1] + static_cast<double>(randomFloat() - 0.5f), o.at[2] + static_cast<double>(randomFloat() - 0.5f), 0.0, 0.0, 0.0);
        }
        return true;
    });
}

NbtTag GameSession::trialSpawnersToNbt() const {
    std::vector<NbtTag> list;
    for (const auto& [pos, t] : trialSpawners_) {
        if (t.phase != 3 || t.cooldownUntil <= gameTime_) continue;
        NbtTag e = NbtTag::compound();
        e.put("x", NbtTag::ofInteger(NbtTag::Type::Int, pos[0]));
        e.put("y", NbtTag::ofInteger(NbtTag::Type::Int, pos[1]));
        e.put("z", NbtTag::ofInteger(NbtTag::Type::Int, pos[2]));
        e.put("until", NbtTag::ofInteger(NbtTag::Type::Long, t.cooldownUntil));
        list.push_back(std::move(e));
    }
    return NbtTag::ofList(std::move(list));
}

void GameSession::trialSpawnersFromNbt(const NbtTag& list) {
    for (const NbtTag& e : list.items) {  // (its config comes with its chunk: addTrialSpawner)
        TrialSpawnerState& t = trialSpawners_[{static_cast<int>(e.getInt("x")), static_cast<int>(e.getInt("y")), static_cast<int>(e.getInt("z"))}];
        t.phase = 3;
        t.cooldownUntil = e.getInt("until");
    }
}

// VaultRenderer and OminousItemSpawnerRenderer: an item turning ten degrees a tick, in the middle of a vault or in the air.
void GameSession::renderShownItems(const std::array<double, 3>& camPos) {
    std::vector<ItemEntity> shown;
    const double turned = (static_cast<double>(gameTime_ % 36) + partialTick_) * 10.0 * 3.14159265358979 / 180.0;
    const auto show = [&](const ItemStack& stack, double x, double y, double z, double turn) {
        ItemEntity e;
        e.stack = stack;
        e.id = 1 + static_cast<int>(shown.size());
        e.bobOffset = static_cast<float>(turn - partialTick_ / 20.0);  // (the drawing turns an item by age / 20 and bobs it: only the turn is wanted)
        e.x = e.xo = x;
        e.z = e.zo = z;
        e.y = e.yo = y - (std::sin(partialTick_ / 10.0 + static_cast<double>(e.bobOffset)) * 0.1 + 0.1);
        shown.push_back(std::move(e));
    };
    for (const auto& [pos, v] : vaults_) {
        if (!v.shown.isEmpty()) show(v.shown, pos[0] + 0.5, pos[1] + 0.3, pos[2] + 0.5, turned);
    }
    // (OminousItemSpawnerRenderer: forty degrees a tick, and it grows over its first fifty)
    const auto ominous = [&](const ItemStack& stack, double x, double y, double z, int age) {
        const double at = static_cast<double>(age) + partialTick_;
        show(stack, x, y - 0.1, z, std::fmod(at * 40.0, 360.0) * 3.14159265358979 / 180.0);
        shown.back().grown = static_cast<float>(std::min(1.0, at / 50.0));
    };
    for (const OminousItem& o : ominousItems_) ominous(o.stack, o.at[0], o.at[1], o.at[2], o.age);
    if (remote_) {
        for (const auto& [id, p] : remote_->players()) {
            if (const std::string* kind = remote_->mobName(p.type); kind != nullptr && *kind == "ominous_item_spawner" && !p.stack.isEmpty()) ominous(p.stack, p.x, p.y, p.z, p.motion.age);
        }
    }
    if (!shown.empty()) hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, shown, partialTick_);
}

// VaultConfig: the vault's own (its template's or /setblock's `config`), and what it leaves out by the block's `ominous` state.
GameSession::VaultRules GameSession::vaultRules(const std::array<int, 3>& pos, bool ominous) {
    VaultRules r;
    r.loot = ominous ? "chests/trial_chambers/reward_ominous" : "chests/trial_chambers/reward";
    r.key = ominous ? "ominous_trial_key" : "trial_key";
    const BlockStorage* s = storages_.find(pos);
    if (const NbtTag* c = s != nullptr && s->kind == StorageKind::Vault ? s->data.get("config") : nullptr; c != nullptr) {
        if (const std::string t = c->getString("loot_table"); !t.empty()) r.loot = plainId(t);
        if (const NbtTag* k = c->get("key_item")) {
            if (const std::string id = k->getString("id"); !id.empty()) r.key = plainId(id);
        }
        r.shown = plainId(c->getString("override_loot_table_to_display"));
        r.near = c->getDouble("activation_range", r.near);
        r.far = std::max(r.near, c->getDouble("deactivation_range", r.far));
    }
    if (r.shown.empty()) r.shown = r.loot;
    return r;
}

// VaultBlockEntity.tryInsertKey: the key is taken, the reward rolled, and the vault remembers the player.
bool GameSession::useVault(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "vault" || !loot_) return false;
    const std::string_view state = registry_->get(b, "vault_state");
    const bool ominous = registry_->get(b, "ominous") == "true";
    ItemStack& held = inventory_.selectedItem();
    const std::array<int, 3> pos = {x, y, z};
    const VaultRules rules = vaultRules(pos, ominous);
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    const VaultUse use = vaultUse(held.isEmpty() ? std::string_view() : std::string_view(held.type().name), ominous, vaultsUsed_.contains(pos), rules.key);
    if (use == VaultUse::Pass || state == "unlocking" || state == "ejecting") return use != VaultUse::Pass;
    if (use == VaultUse::WrongKey) {
        playWorldSound("block.vault.insert_item_fail", SoundSource::Blocks, 1.0f, 1.0f, &at);
    } else if (use == VaultUse::Rewarded) {
        playWorldSound("block.vault.reject_rewarded_player", SoundSource::Blocks, 1.0f, 1.0f, &at);
    } else {
        std::vector<ItemStack> items = loot_->rollTable(rules.loot, rng_, false);
        std::erase_if(items, [](const ItemStack& s) { return s.isEmpty(); });
        if (items.empty()) return true;  // (no table to roll: the key is kept)
        if (!creative()) {
            held.shrink(1);
            if (held.isEmpty()) held = ItemStack();
        }
        vaultsUsed_.insert(pos);
        ItemStack first = items.back();
        vaults_[pos] = {14, std::move(items), std::move(first)};
        setBlock(x, y, z, registry_->with(b, "vault_state", "unlocking"));
        playWorldSound("block.vault.insert_item", SoundSource::Blocks, 1.0f, 1.0f, &at);
    }
    return true;
}

// VaultState: a vault opens its eyes to a player within 4 who has not had its reward, and shuts again past 4.5; after the key, the
// shutter opens and the reward comes out an item every second.
void GameSession::tickVaults() {
    if (remote_ || !ready_) return;
    const Level& level = renderer_.level();
    const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
    const auto near = [this](const std::array<int, 3>& p, double range) {
        const double dx = player_.x - p[0] - 0.5, dy = player_.y - p[1] - 0.5, dz = player_.z - p[2] - 0.5;
        return !dead_ && dx * dx + dy * dy + dz * dz <= range * range;
    };
    if (--vaultScan_ <= 0) {  // ponytail: the blocks round the player are looked through once a second (no list of vaults is kept)
        vaultScan_ = 20;
        for (int y = py - 4; y <= py + 4; ++y) {
            for (int z = pz - 4; z <= pz + 4; ++z) {
                for (int x = px - 4; x <= px + 4; ++x) {
                    const std::array<int, 3> pos = {x, y, z};
                    const Block b = level.block(x, y, z);
                    if (registry_->type(b).name != "vault" || vaults_.contains(pos)) continue;
                    if (registry_->get(b, "vault_state") != "inactive") {  // (left open, unlocking or giving out when the world was left)
                        vaults_[pos] = {};
                    } else if (!vaultsUsed_.contains(pos) && near(pos, vaultRules(pos, registry_->get(b, "ominous") == "true").near)) {
                        vaults_[pos] = {};
                        setBlock(x, y, z, registry_->with(b, "vault_state", "active"));
                        const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
                        playWorldSound("block.vault.activate", SoundSource::Blocks, 1.0f, 1.0f, &at);
                    }
                }
            }
        }
    }
    std::erase_if(vaults_, [&](auto& entry) {
        const auto& pos = entry.first;
        OpenVault& v = entry.second;
        if (!level.isLoaded(pos[0], pos[2])) return false;
        const Block b = level.block(pos[0], pos[1], pos[2]);
        if (registry_->type(b).name != "vault") return true;
        const std::string_view state = registry_->get(b, "vault_state");
        const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
        const auto setState = [&](const char* to, const char* sound) {
            setBlock(pos[0], pos[1], pos[2], registry_->with(b, "vault_state", to));
            playWorldSound(sound, SoundSource::Blocks, 1.0f, 1.0f, &at);
        };
        if (state == "active") {
            const VaultRules rules = vaultRules(pos, registry_->get(b, "ominous") == "true");
            if (near(pos, rules.far) && !vaultsUsed_.contains(pos)) {
                if (loot_ && (gameTime_ % 20 == 0 || v.shown.isEmpty())) {  // (cycleDisplayItemFromLootTable: one of a roll of its rewards)
                    std::vector<ItemStack> roll = loot_->rollTable(rules.shown, rng_, false);
                    std::erase_if(roll, [](const ItemStack& s) { return s.isEmpty(); });
                    if (!roll.empty()) v.shown = roll[rng_() % roll.size()];
                }
                return false;
            }
            setState("inactive", "block.vault.deactivate");
            return true;
        }
        if (state == "inactive") return true;
        if (v.timer > 0 && --v.timer > 0) return false;
        if (state == "unlocking") {
            setState("ejecting", "block.vault.open_shutter");
            v.timer = 20;
            return false;
        }
        if (v.items.empty()) {
            setState("inactive", "block.vault.close_shutter");
            return true;
        }
        itemEntities_.spawn(v.items.back(), at[0], pos[1] + 1.3, at[2], 0.0, 0.25, 0.0, 10, randomFloat() * 6.2831855f);
        v.items.pop_back();
        v.shown = v.items.empty() ? ItemStack() : v.items.back();
        playWorldSound("block.vault.eject_item", SoundSource::Blocks, 1.0f, 1.0f, &at);
        v.timer = 20;
        return false;
    });
}

}  // namespace falcon
