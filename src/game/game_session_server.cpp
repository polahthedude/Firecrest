// GameSession: what a server tells of its world past blocks and players (net/play_extras.hpp), put into the systems a world played here has:
// the clock and the weather, the effects and attributes of the player, particles, explosions and world events, what blocks hold and do,
// the scoreboard, the boss bars and the border.
#include "game_session_internal.hpp"

#include "falcon/util/slow_part.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/console.hpp"
#include "falcon/util/log.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/world/recipe_book.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <climits>
#include <cmath>

namespace falcon {
std::string legacyText(const StyledText& styled);  // (game_commands.cpp)

namespace {

constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};  // Direction.get3DDataValue: down, up, north, south, west, east

std::string bare(const std::string& id) { return id.starts_with("minecraft:") ? id.substr(10) : id; }

// The world events that are one sound at their block, with its volume and pitch: `spread` is what a random part adds to the pitch.
struct EventSound {
    int type;
    const char* sound;
    float volume, pitch, spread;
    SoundSource source;
};
constexpr EventSound kEventSounds[] = {
    {1000, "block.dispenser.dispense", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {1001, "block.dispenser.fail", 1.0f, 1.2f, 0.0f, SoundSource::Blocks},
    {1002, "block.dispenser.launch", 1.0f, 1.2f, 0.0f, SoundSource::Blocks},
    {1004, "entity.firework_rocket.shoot", 1.0f, 1.2f, 0.0f, SoundSource::Neutral},
    {1009, "block.fire.extinguish", 0.5f, 1.8f, 1.6f, SoundSource::Blocks},
    {1015, "entity.ghast.warn", 10.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1016, "entity.ghast.shoot", 10.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1017, "entity.ender_dragon.shoot", 10.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1018, "entity.blaze.shoot", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1019, "entity.zombie.attack_wooden_door", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1020, "entity.zombie.attack_iron_door", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1021, "entity.zombie.break_wooden_door", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1022, "entity.wither.break_block", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1024, "entity.wither.shoot", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1025, "entity.bat.takeoff", 0.05f, 0.8f, 0.4f, SoundSource::Neutral},
    {1026, "entity.zombie.infect", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1027, "entity.zombie_villager.converted", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1029, "block.anvil.destroy", 1.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1030, "block.anvil.use", 1.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1031, "block.anvil.land", 0.3f, 0.9f, 0.1f, SoundSource::Blocks},
    {1033, "block.chorus_flower.grow", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {1034, "block.chorus_flower.death", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {1035, "block.brewing_stand.brew", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {1039, "entity.phantom.bite", 0.3f, 0.9f, 0.1f, SoundSource::Hostile},
    {1040, "entity.zombie.converted_to_drowned", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1041, "entity.husk.converted_to_zombie", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1042, "block.grindstone.use", 1.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1043, "item.book.page_turn", 1.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1044, "block.smithing_table.use", 1.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1045, "block.pointed_dripstone.land", 2.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1046, "block.pointed_dripstone.drip_lava_into_cauldron", 2.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1047, "block.pointed_dripstone.drip_water_into_cauldron", 2.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1048, "entity.skeleton.converted_to_stray", 2.0f, 0.8f, 0.4f, SoundSource::Hostile},
    {1049, "block.crafter.craft", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {1050, "block.crafter.fail", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {1051, "entity.wind_charge.throw", 0.5f, 0.33f, 0.17f, SoundSource::Blocks},
    {1052, "block.sulfur_spike.land", 2.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1055, "block.icicle.land", 2.0f, 0.9f, 0.1f, SoundSource::Blocks},
    {1056, "entity.zombie.converted_to_frostbite", 2.0f, 0.9f, 0.1f, SoundSource::Hostile},
    {1057, "entity.frostbite.converted_to_zombie", 2.0f, 0.9f, 0.1f, SoundSource::Hostile},
    {1053, "entity.splash_potion.break", 1.0f, 0.9f, 0.1f, SoundSource::Neutral},
    {1054, "entity.splash_potion.break", 1.0f, 0.9f, 0.1f, SoundSource::Neutral},
    {1501, "block.lava.extinguish", 0.5f, 1.8f, 1.6f, SoundSource::Blocks},
    {1502, "block.redstone_torch.burnout", 0.5f, 1.8f, 1.6f, SoundSource::Blocks},
    {1503, "block.end_portal_frame.fill", 1.0f, 1.0f, 0.0f, SoundSource::Blocks},
    {3012, "block.trial_spawner.spawn_mob", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3013, "block.trial_spawner.detect_player", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3014, "block.trial_spawner.eject_item", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3015, "block.vault.activate", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3016, "block.vault.deactivate", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3018, "block.cobweb.place", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3019, "block.trial_spawner.detect_player", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
    {3021, "block.trial_spawner.spawn_item", 1.0f, 0.8f, 0.4f, SoundSource::Blocks},
};

// BlockUtil.unpackDifferenceInPosition: a way of at most `flat` blocks along x and z and `up` along y, in the three low bytes.
std::array<int, 3> unpackWay(int data, int flat, int up) { return {(data >> 16 & 0xFF) - flat, (data >> 8 & 0xFF) - up, (data & 0xFF) - flat}; }

StorageKind storageOf(const std::string& blockEntity) {
    if (blockEntity == "sign" || blockEntity == "hanging_sign") return StorageKind::Sign;
    if (blockEntity == "banner") return StorageKind::Banner;
    if (blockEntity == "decorated_pot") return StorageKind::Pot;
    if (blockEntity == "shelf") return StorageKind::Shelf;
    if (blockEntity == "campfire") return StorageKind::Campfire;
    if (blockEntity == "mob_spawner") return StorageKind::Spawner;
    if (blockEntity == "potent_sulfur") return StorageKind::PotentSulfur;
    if (blockEntity == "skull") return StorageKind::Skull;
    return StorageKind::None;
}

std::string numberFormat(const net::NumberFormat& f) {  // (as Scoreboard keeps them)
    if (f.kind == 0) return "blank";
    if (f.kind == 1) return "styled:" + legacyText(f.text);
    return f.kind == 2 ? "fixed:" + legacyText(f.text) : std::string();
}

}  // namespace

worldgen::BiomeId GameSession::madeBiomeAt(int x, int y, int z) const {
    const worldgen::OverworldGenerator* generator = activeGenerator();
    if (generator == nullptr) return !remote_ && dimension_ > 2 ? dims_[static_cast<std::size_t>(dimension_)].flatBiome : flatWorld_.biome;
    // A chunk that is there holds its cells' biomes: working one out from the noises took natural spawning tens of ms a tick on a console.
    const worldgen::BiomeSource::QuartPos cell = generator->biomeSource().zoom(x, y, z);
    if (const Chunk* c = remote_ ? nullptr : renderer_.level().chunk({cell.x >> 2, cell.z >> 2}); c != nullptr && c->biomes) {
        return static_cast<worldgen::BiomeId>(c->biomes->at((cell.x & 3) * 4, cell.y * 4, (cell.z & 3) * 4));
    }
    return generator->biomeAt(x, y, z);
}

const worldgen::BiomeInfo* GameSession::biomeAt(int x, int y, int z) const {
    const worldgen::BiomeRegistry* all = biomes();
    if (all == nullptr) return nullptr;
    if (!remote_) {
        const auto& edits = dims_[static_cast<std::size_t>(dimension_)].edits;
        const int changed = edits ? edits->biome(x >> 2, y >> 2, z >> 2) : -1;  // (/fillbiome)
        return &all->info(changed >= 0 ? static_cast<worldgen::BiomeId>(changed) : madeBiomeAt(x, y, z));
    }
    const Chunk* c = renderer_.level().chunk({chunkOf(x), chunkOf(z)});
    return c != nullptr && c->biomes ? &all->info(c->biomes->at(x & 15, y, z & 15)) : nullptr;
}

std::string_view GameSession::biomeNameAt(int x, int y, int z) const {
    const worldgen::BiomeInfo* b = biomeAt(x, y, z);
    return b != nullptr ? std::string_view(b->name) : std::string_view();
}

// LivingEntity.tickEffects on a client: the effects count down and show; what they do to the body is in the attributes the server sends.
void GameSession::tickServerEffects() {
    (void)effects_.tick();
    const auto value = [this](const char* name, double otherwise) {
        const auto it = serverAttributes_.find(name);
        return it != serverAttributes_.end() ? it->second : otherwise;
    };
    const PlayerAttributes base;
    PlayerAttributes& at = player_.attributes;
    const int jump = effects_.level("jump_boost");
    at.movementSpeed = std::max(0.0, value("movement_speed", base.movementSpeed));
    at.sneakingSpeed = value("sneaking_speed", base.sneakingSpeed);
    at.stepHeight = value("step_height", base.stepHeight);
    at.jumpStrength = value("jump_strength", base.jumpStrength) + (jump >= 0 ? 0.1 * (jump + 1) : 0.0);
    at.safeFallDistance = value("safe_fall_distance", base.safeFallDistance);
    at.fallDamageMultiplier = value("fall_damage_multiplier", base.fallDamageMultiplier);
    at.movementEfficiency = value("movement_efficiency", base.movementEfficiency);
    at.waterMovementEfficiency = value("water_movement_efficiency", base.waterMovementEfficiency);
    at.airDragModifier = value("air_drag_modifier", base.airDragModifier);
    at.frictionModifier = value("friction_modifier", base.frictionModifier);
    at.bounciness = value("bounciness", base.bounciness);
    at.scale = std::clamp(value("scale", base.scale), 0.0625, 16.0);
    const double gravity = value("gravity", base.gravity);
    const bool slow = effects_.level("slow_falling") >= 0;
    at.gravity = slow && player_.vy <= 0.0 ? std::min(0.01, gravity) : gravity;
    player_.jumpBoostLevel = jump;
    player_.levitationLevel = effects_.level("levitation");
    if (slow || player_.levitationLevel >= 0) player_.fallDistance = 0.0;
    vitals_.maxHealth = static_cast<float>(std::clamp(value("max_health", 20.0), 1.0, 1024.0));
    const StatusEffect* sick = effects_.find("nausea");
    nausea_ = sick != nullptr && (sick->infinite() || sick->duration > 20) ? std::min(150, nausea_ + 1) : std::max(0, nausea_ - 8);
}

// ClientLevel.addParticle by what the packet says of it: the kinds that carry something (a block, an item, a colour, a place to go to) each their
// own way, the others by name.
void GameSession::serverParticle(const net::ParticleSpec& p, double x, double y, double z, double vx, double vy, double vz) {
    const std::string& n = p.name;
    if (n == "block" || n == "block_marker" || n == "dust_pillar" || n == "falling_dust" || n == "block_crumble") {
        const Block b = static_cast<Block>(p.number);
        if (p.number <= 0 || static_cast<std::size_t>(p.number) >= registry_->stateCount()) return;
        return particles_.blockBit(b, x, y, z, vx, vy, vz);
    }
    if (n.starts_with("item")) {
        const std::string item = n == "item_slime" ? "slime_ball" : n == "item_cobweb" ? "cobweb" : p.item.isEmpty() ? std::string() : p.item.type().name;
        if (item.empty()) return;
        const auto type = itemRegistry().find(item);
        if (const auto block = type && itemRegistry().item(*type).isBlockItem() ? registry_->find(item) : std::nullopt) return particles_.blockBit(*block, x, y, z, vx, vy, vz);
        return particles_.itemBit("item/" + item, x, y, z, vx, vy, vz);
    }
    if (n == "entity_effect" || n == "effect" || n == "instant_effect") return particles_.effect(x, y, z, vx, vy, vz, p.rgb);
    if (n == "vibration" || n == "trail") {  // (goes to its place in the ticks it carries)
        const double life = std::max(1, p.number);
        (void)particles_.generic(n == "trail" ? "trail" : "vibration", x, y, z, (p.tx - x) / life, (p.ty - y) / life, (p.tz - z) / life, p.rgb, 1.0f);
        return;
    }
    if (n == "note") {  // NoteParticle: the note turns the colour once round, green at 0
        const auto part = [vx](double shift) { return static_cast<std::uint32_t>(std::max(0.0, std::sin((vx + shift) * 6.2831853) * 0.65 + 0.35) * 255.0); };
        (void)particles_.generic(n, x, y, z, 0.0, 0.2, 0.0, part(0.0) << 16 | part(1.0 / 3.0) << 8 | part(2.0 / 3.0), 1.0f);
        return;
    }
    if (n.starts_with("dust") || p.rgb != 0xFFFFFF) {
        (void)particles_.generic(n, x, y, z, vx, vy, vz, p.rgb, n.starts_with("dust") ? p.scale : 1.0f);
        return;
    }
    (void)particles_.spawn(n, x, y, z, vx, vy, vz);
}

// LevelEventHandler.levelEvent and globalLevelEvent: a sound, particles, or both, at a block. 2001 (a block is broken) is handled where the event comes in.
void GameSession::serverLevelEvent(int type, int x, int y, int z, int data) {
    const std::array<double, 3> middle = {x + 0.5, y + 0.5, z + 0.5};
    const auto r = [this] { return static_cast<double>(randomFloat()); };
    const auto g = [this] { return std::normal_distribution<double>(0.0, 1.0)(rng_); };
    const auto spawn = [&](const char* name, double px, double py, double pz, double vx = 0.0, double vy = 0.0, double vz = 0.0) { (void)particles_.spawn(name, px, py, pz, vx, vy, vz); };
    const auto inBlock = [&](const char* name, int count, double top = 1.0) {  // (anywhere in the block, drifting a little)
        for (int i = 0; i < count; ++i) {
            const double px = x + r(), py = y + r() * top, pz = z + r();
            const double vx = g() * 0.02, vy = g() * 0.02, vz = g() * 0.02;
            spawn(name, px, py, pz, vx, vy, vz);
        }
    };
    const auto onFaces = [&](const char* name, int from, int to) {  // ParticleUtils.spawnParticlesOnBlockFaces
        for (const auto& d : kStep) {
            const int count = from + static_cast<int>(r() * (to - from + 1));
            for (int i = 0; i < count; ++i) {
                const double px = middle[0] + (d[0] != 0 ? d[0] * 0.55 : r() - 0.5), py = middle[1] + (d[1] != 0 ? d[1] * 0.55 : r() - 0.5), pz = middle[2] + (d[2] != 0 ? d[2] * 0.55 : r() - 0.5);
                spawn(name, px, py, pz);
            }
        }
    };
    const auto flames = [&](const char* flame, int count) {  // (smoke and flame round a spawner)
        for (int i = 0; i < count; ++i) {
            const double px = middle[0] + (r() - 0.5) * 2.0, py = middle[1] + (r() - 0.5) * 2.0, pz = middle[2] + (r() - 0.5) * 2.0;
            spawn("smoke", px, py, pz);
            spawn(flame, px, py, pz);
        }
    };
    for (const EventSound& s : kEventSounds) {
        if (s.type == type) playWorldSound(s.sound, s.source, s.volume, s.pitch + randomFloat() * s.spread, &middle);
    }
    switch (type) {
        case 1010: {
            const std::string song = bare(remote_->jukeboxSong(data));
            if (!song.empty()) playSong({x, y, z}, song);
            break;
        }
        case 1011: stopJukebox({x, y, z}); break;
        case 1023: globalSound("entity.wither.spawn", SoundSource::Hostile, 1.0f, middle); break;
        case 1028: globalSound("entity.ender_dragon.death", SoundSource::Hostile, 5.0f, middle); break;
        case 1038: globalSound("block.end_portal.spawn", SoundSource::Hostile, 1.0f, middle); break;
        case 1032: services_.sounds.play("block.portal.travel", SoundSource::Ambient, 0.25f, randomFloat() * 0.4f + 0.8f); break;
        case 1501:
            for (int i = 0; i < 8; ++i) {
                const double px = x + r(), pz = z + r();
                spawn("large_smoke", px, y + 1.2, pz);
            }
            break;
        case 1502: inBlock("smoke", 5); break;
        case 1503:
            for (int i = 0; i < 16; ++i) {
                const double px = x + (5.0 + r() * 6.0) / 16.0, pz = z + (5.0 + r() * 6.0) / 16.0;
                spawn("smoke", px, y + 0.8125, pz);
            }
            break;
        case 1504: spawn("dripping_dripstone_water", middle[0], y - 0.05, middle[2]); break;
        case 1505: {  // BoneMealItem.addGrowthParticles: over the ground round grass, else in the block
            const Block b = renderer_.level().block(x, y, z);
            const std::string& name = registry_->type(b).name;
            const bool spreads = name == "grass_block" || name.ends_with("nylium") || name == "moss_block" || name == "pale_moss_block" || name == "water";
            playWorldSound("item.bone_meal.use", SoundSource::Blocks, 1.0f, 1.0f, &middle);
            for (int i = 0; i < (spreads ? data * 3 : data) && i < 256; ++i) {
                const double wide = spreads ? 3.0 : 0.5;
                const double px = middle[0] + (r() * 2.0 - 1.0) * wide, py = y + (spreads ? 1.0 : 0.0) + r(), pz = middle[2] + (r() * 2.0 - 1.0) * wide;
                spawn("happy_villager", px, py, pz);
            }
            break;
        }
        case 2000:
        case 2010: {  // a dispenser's puff out of its mouth
            const auto& d = kStep[static_cast<std::size_t>(std::clamp(data, 0, 5))];
            for (int i = 0; i < 10; ++i) {
                const double push = r() * 0.2 + 0.01;
                const double px = middle[0] + d[0] * 0.6 + (r() - 0.5) * 0.3, py = middle[1] + d[1] * 0.6 + (r() - 0.5) * 0.3, pz = middle[2] + d[2] * 0.6 + (r() - 0.5) * 0.3;
                const double vx = d[0] * push + g() * 0.01, vy = d[1] * push + g() * 0.01, vz = d[2] * push + g() * 0.01;
                spawn(type == 2000 ? "smoke" : "white_smoke", px, py, pz, vx, vy, vz);
            }
            break;
        }
        case 2002:
        case 2007: {  // a splash potion breaks: its glass, and the swirls of its colour
            for (int i = 0; i < 8; ++i) {
                const double vx = g() * 0.15, vy = r() * 0.2, vz = g() * 0.15;
                particles_.itemBit("item/potion_overlay", middle[0], y, middle[2], vx, vy, vz);
            }
            for (int i = 0; i < 100; ++i) {
                const double a = r() * 6.2831853, speed = r() * 0.2, up = 0.01 + r() * 0.1;
                particles_.effect(middle[0] + std::cos(a) * speed, y + 0.3, middle[2] + std::sin(a) * speed, std::cos(a) * speed, up, std::sin(a) * speed, static_cast<std::uint32_t>(data) & 0xFFFFFF);
            }
            break;
        }
        case 2003:  // an eye of ender breaks
            for (int i = 0; i < 8; ++i) {
                const double vx = g() * 0.15, vy = r() * 0.2, vz = g() * 0.15;
                particles_.itemBit("item/ender_eye", middle[0], y, middle[2], vx, vy, vz);
            }
            for (int i = 0; i < 40; ++i) {
                const double a = i / 40.0 * 6.2831853;
                spawn("portal", middle[0] + std::cos(a) * 5.0, y - 0.4, middle[2] + std::sin(a) * 5.0, std::cos(a) * -5.0, 0.0, std::sin(a) * -5.0);
            }
            break;
        case 2004: flames("flame", 20); break;
        case 2006:  // the dragon's fireball
            for (int i = 0; i < 200; ++i) {
                const double a = r() * 6.2831853, speed = r() * 0.2;
                spawn("dragon_breath", x + std::cos(a) * speed * 4.0, y + 0.3, z + std::sin(a) * speed * 4.0, std::cos(a) * speed, 0.01, std::sin(a) * speed);
            }
            if (data == 1) playWorldSound("entity.dragon_fireball.explode", SoundSource::Hostile, 1.0f, randomFloat() * 0.1f + 0.9f, &middle);
            break;
        case 2008: particles_.explosion(middle[0], middle[1], middle[2], false); break;
        case 2009:
            for (int i = 0; i < 8; ++i) {
                const double px = x + r(), pz = z + r();
                spawn("cloud", px, y + 1.2, pz);
            }
            break;
        case 2011:
        case 2012: inBlock("happy_villager", std::clamp(data, 0, 64)); break;
        case 2014:
            if (data > 0 && static_cast<std::size_t>(data) < registry_->stateCount()) particles_.blockBroken(static_cast<Block>(data), x, y, z, services_.options.particles);
            break;
        case 3000:
            particles_.explosion(middle[0], middle[1], middle[2], true);
            playWorldSound("block.end_gateway.spawn", SoundSource::Blocks, 10.0f, (1.0f + randomFloat() * 0.4f - 0.2f) * 0.7f, &middle);
            break;
        case 3001: playWorldSound("entity.ender_dragon.growl", SoundSource::Hostile, 64.0f, 0.8f + randomFloat() * 0.3f, &middle); break;
        case 3002: onFaces("electric_spark", 1, 3); break;
        case 3003:
            onFaces("wax_on", 3, 5);
            playWorldSound("item.honeycomb.wax_on", SoundSource::Blocks, 1.0f, 1.0f, &middle);
            break;
        case 3004: onFaces("wax_off", 3, 5); break;
        case 3005: onFaces("scrape", 3, 5); break;
        case 3009: onFaces("egg_crack", 3, 6); break;
        case 3011:
        case 3012:
        case 3021: flames(data == 1 ? "soul_fire_flame" : "flame", 20); break;
        case 3013:
        case 3019:
            for (int i = 0; i < 30 + std::min(data, 10) * 5; ++i) {
                const double px = middle[0] + (r() * 2.0 - 1.0) * 0.65, py = y + 0.1 + r() * 0.8, pz = middle[2] + (r() * 2.0 - 1.0) * 0.65;
                spawn(type == 3013 ? "trial_spawner_detection" : "trial_spawner_detection_ominous", px, py, pz);
            }
            break;
        case 3014:
        case 3017:
            for (int i = 0; i < 20; ++i) {
                const double px = x + 0.4 + r() * 0.2, py = y + 0.4 + r() * 0.2, pz = z + 0.4 + r() * 0.2;
                const double vx = g() * 0.02, vz = g() * 0.02;
                spawn(type == 3017 && data == 1 ? "soul_fire_flame" : "small_flame", px, py, pz, vx, 0.05, vz);
                spawn("smoke", px, py, pz, vx, 0.05, vz);
            }
            break;
        case 3015:
        case 3016: flames(data == 1 ? "soul_fire_flame" : "small_flame", 20); break;
        case 3018: inBlock("poof", 10); break;
        case 3020:
            playWorldSound("block.trial_spawner.ominous_activate", SoundSource::Blocks, data == 0 ? 0.3f : 1.0f, 0.8f + randomFloat() * 0.4f, &middle);
            flames("soul_fire_flame", 20);
            break;
        case 2015:    // a dragon egg, a shulker, whoever ate chorus fruit, an enderman: from the place it left to where it is now
        case 2016:
        case 2017:
        case 2018: {
            const auto way = unpackWay(data, type == 2015 ? 16 : type == 2016 ? 8 : 127, type == 2018 || type == 2017 ? 127 : 8);
            for (int i = 0; i < 128; ++i) {
                const double part = r(), vx = (r() - 0.5) * 0.2, vy = (r() - 0.5) * 0.2, vz = (r() - 0.5) * 0.2;
                double px = x + way[0] * part, py = y + way[1] * part, pz = z + way[2] * part;
                if (type == 2018) px += (r() - 0.5) * 1.2, py += r() * 2.9, pz += (r() - 0.5) * 1.2;
                else px += r(), py += r() - 0.5, pz += r();
                spawn("portal", px, py, pz, vx, vy, vz);
            }
            break;
        }
        default: break;
    }
}

void GameSession::setServerHandlers() {
    net::RemoteHandler& h = remoteHandler_;
    serverAttributes_.clear();
    effects_.clear();
    weather_ = {};
    border_ = {};
    h.respawned = [this](bool keepAttributes) {
        effects_.clear();
        if (!keepAttributes) serverAttributes_.clear();
        absorption_ = 0.0f;
        nausea_ = frozenTicks_ = 0;
        lastSprintSent_ = false;  // (the game makes a new player: the server has it standing with no keys down, and is told anew)
        lastInputFlags_ = 0;
        player_.sprinting = false;
    };
    h.time = [this](std::int64_t gameTime, const std::vector<net::ClockUpdate>& clocks) {
        gameTime_ = gameTime;
        const char* mine = remoteDimension_ == 2 ? "minecraft:the_end" : "minecraft:overworld";
        for (const net::ClockUpdate& c : clocks) {
            if (c.clock != mine) continue;
            dayTime_ = c.ticks;
            timeFraction_ = c.partial;
            timeRate_ = c.rate;
        }
    };
    h.gameEvent = [this](int event, float value) {
        switch (event) {
            case 0: addChatMessage(services_.language.get("block.minecraft.spawn.not_valid")); break;
            case 1: weather_.raining = true; break;  // (the levels come on their own)
            case 2: weather_.raining = weather_.thundering = false; break;
            case 6: playWorldSound("entity.arrow.hit_player", SoundSource::Players, 0.18f, 0.45f); break;
            case 7:
                weather_.oRainLevel = weather_.rainLevel;
                weather_.rainLevel = std::clamp(value, 0.0f, 1.0f);
                weather_.raining = weather_.rainLevel > 0.2f;
                break;
            case 8:
                weather_.oThunderLevel = weather_.thunderLevel;
                weather_.thunderLevel = std::clamp(value, 0.0f, 1.0f);
                break;
            case 9: playWorldSound("entity.puffer_fish.sting", SoundSource::Neutral, 1.0f, 1.0f); break;
            case 10:
                ghostTicks_ = 30;
                if (value == 1.0f) playWorldSound("entity.elder_guardian.curse", SoundSource::Hostile, 1.0f, 1.0f);
                break;
            case 11: setGameRule("immediate_respawn", value != 0.0f ? "true" : "false"); break;
            case 12: setGameRule("limited_crafting", value != 0.0f ? "true" : "false"); break;
            default: break;
        }
    };
    h.effect = [this](const std::string& effect, int amplifier, int duration, int flags) {
        const std::string id = bare(effect);
        effects_.remove(id);  // (the server's word is what there is, weaker or not)
        effects_.add({id, amplifier, duration, (flags & 4) != 0});
    };
    h.effectGone = [this](const std::string& effect) { effects_.remove(bare(effect)); };
    h.selfAttribute = [this](const std::string& name, double value) { serverAttributes_[bare(name)] = value; };
    h.absorption = [this](float hearts) { absorption_ = hearts; };
    h.airSupply = [this](int air) { airSupply_ = air; };
    h.frozenTicks = [this](int ticks) { frozenTicks_ = ticks; };
    h.entitySound = [this](const std::string& event, int source, int entity, float volume, float pitch) {
        const SoundSource from = static_cast<SoundSource>(std::clamp(source, 0, kSoundSourceCount - 1));
        if (entity == remote_->selfEntity()) {
            playWorldSound(event, from, volume, pitch);
            return;
        }
        const auto at = serverEntityPlace(entity);
        if (!at) return;
        if (const std::uint64_t voice = startWorldSound(event, from, volume, pitch, &*at); voice != 0) followingSounds_.push_back({voice, entity, volume});
    };
    h.stopSound = [this](int source, const std::string& event) {
        (void)services_.sounds.stopSounds(event, source >= 0 && source < kSoundSourceCount ? std::optional<SoundSource>(static_cast<SoundSource>(source)) : std::nullopt);
    };
    h.particles = [this](const net::ParticlesPacket& p) {
        const double dx = p.x - player_.x, dy = p.y - player_.y, dz = p.z - player_.z;
        const ParticleStatus setting = services_.options.particles;
        if (!p.overrideLimiter && (dx * dx + dy * dy + dz * dz > 32.0 * 32.0 || setting == ParticleStatus::Minimal)) return;
        if (p.count == 0) return serverParticle(p.particle, p.x, p.y, p.z, p.speed[0] * p.spread[0], p.speed[1] * p.spread[1], p.speed[2] * p.spread[2]);
        std::normal_distribution<double> gauss(0.0, 1.0);
        for (int i = 0; i < std::min(p.count, 2000); ++i) {
            if (!p.overrideLimiter && setting == ParticleStatus::Decreased && rng_() % 3u == 0) continue;
            std::array<double, 6> v{};
            for (double& each : v) each = p.randomization != 0 ? 2.0 * randomFloat() - 1.0 : gauss(rng_);
            serverParticle(p.particle, p.x + v[0] * p.spread[0], p.y + v[1] * p.spread[1], p.z + v[2] * p.spread[2], v[3] * p.speed[0], v[4] * p.speed[1], v[5] * p.speed[2]);
        }
    };
    h.motion = [this](double vx, double vy, double vz, bool add) {
        player_.vx = add ? player_.vx + vx : vx;
        player_.vy = add ? player_.vy + vy : vy;
        player_.vz = add ? player_.vz + vz : vz;
    };
    h.explosion = [this](const net::ExplosionPacket& e) {
        const std::array<double, 3> at = {e.x, e.y, e.z};
        if (!e.sound.empty()) {
            const float up = randomFloat(), down = randomFloat();
            playWorldSound(e.sound, SoundSource::Blocks, 4.0f, (1.0f + (up - down) * 0.2f) * 0.7f, &at);
        }
        if (!e.particle.name.empty()) serverParticle(e.particle, e.x, e.y, e.z, 1.0, 0.0, 0.0);
        int weights = 0;
        for (const auto& b : e.blockParticles) weights += std::max(0, b.weight);
        if (weights <= 0 || services_.options.particles == ParticleStatus::Minimal) return;
        const int count = std::min(e.blocks, 512) / (services_.options.particles == ParticleStatus::Decreased ? 2 : 1);
        for (int i = 0; i < count; ++i) {  // ClientExplosionTracker: thrown out of the ball, harder the nearer the middle
            int pick = static_cast<int>(rng_() % static_cast<unsigned>(weights));
            const auto* chosen = &e.blockParticles.front();
            for (const auto& b : e.blockParticles) {
                if ((pick -= std::max(0, b.weight)) < 0) {
                    chosen = &b;
                    break;
                }
            }
            const double turn = randomFloat() * 6.2831853, height = 2.0 * randomFloat() - 1.0, flat = std::sqrt(1.0 - height * height);
            const double far = std::cbrt(static_cast<double>(randomFloat())) * e.radius * chosen->scaling;
            const std::array<double, 3> way = {std::cos(turn) * flat, height, std::sin(turn) * flat};
            const double push = 0.5 / (far / std::max(0.1, static_cast<double>(e.radius)) + 0.1) * (0.3 + 0.7 * randomFloat()) * chosen->speed * 0.2;
            serverParticle(chosen->particle, e.x + way[0] * far, e.y + way[1] * far, e.z + way[2] * far, way[0] * push, way[1] * push, way[2] * push);
        }
    };
    h.lightning = [this](double x, double y, double z) {
        strikeLightning(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)), true);
    };
    setServerBlockHandlers();
    setServerHudHandlers();
    setServerScreenHandlers();
}

std::optional<std::array<double, 3>> GameSession::serverEntityPlace(int entity) const {
    if (!remote_) return std::nullopt;
    if (const auto e = remote_->players().find(entity); e != remote_->players().end()) return std::array<double, 3>{e->second.x, e->second.y, e->second.z};
    if (const auto item = remote_->items().find(entity); item != remote_->items().end()) return std::array<double, 3>{item->second.x, item->second.y, item->second.z};
    return std::nullopt;
}

void GameSession::tickFollowingSounds() {
    std::erase_if(followingSounds_, [this](const FollowingSound& s) {
        if (!services_.sounds.active(s.voice)) return true;
        const auto at = serverEntityPlace(s.entity);
        if (!at) {
            services_.sounds.stop(s.voice);
            return true;
        }
        services_.sounds.setInstanceVolume(s.voice, s.volume * static_cast<float>(soundReach(s.volume, *at)));
        services_.sounds.setPan(s.voice, panTo((*at)[0], (*at)[2]));
        return false;
    });
}

// ---------------------------------------------------------------------------------------------------------------
// What blocks hold and do.

void GameSession::predictBlock(int x, int y, int z) {
    if (predicting_ && remote_) predictions_.changing({x, y, z}, remote_->blockSequence(), renderer_.level().block(x, y, z), {player_.x, player_.y, player_.z});
}

void GameSession::showServerBlock(int x, int y, int z, Block b) {
    blockEntityReplaced(renderer_.level().block(x, y, z), b, x, y, z);
    renderer_.setBlock(x, y, z, b);
    const std::string& name = registry_->type(b).name;
    if (name == "beacon" || name == "conduit") remoteBeacons_.insert({x, y, z});
    if (name != "vault") vaults_.erase({x, y, z});
    if (name != "trial_spawner") trialSpawners_.erase({x, y, z});
}

// VaultBlockEntity.Client: smoke in the cage of a vault, with flames and a hum when it shows what it gives, and now and then sparks from its keyhole
// to the players it is open to.
void GameSession::tickServerVaults() {
    for (const auto& [pos, v] : vaults_) {
        const double dx = player_.x - pos[0], dy = player_.y - pos[1], dz = player_.z - pos[2];
        if (dx * dx + dy * dy + dz * dz > 32.0 * 32.0) continue;
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (registry_->type(b).name != "vault") continue;
        const auto within = [this](double from, double to) { return from + static_cast<double>(randomFloat()) * (to - from); };
        if (gameTime_ % 20 == 0 && !v.players.empty()) {
            const std::string_view f = registry_->get(b, "facing");
            const std::array<double, 3> hole = {pos[0] + 0.5 + (f == "east" ? 0.5 : f == "west" ? -0.5 : 0.0), pos[1] + 1.75, pos[2] + 0.5 + (f == "south" ? 0.5 : f == "north" ? -0.5 : 0.0)};
            const auto sparks = [&](double x, double y, double z) {
                if ((x - pos[0]) * (x - pos[0]) + (y - pos[1]) * (y - pos[1]) + (z - pos[2]) * (z - pos[2]) > v.range * v.range) return;
                for (int i = 2 + static_cast<int>(rng_() % 4u); i > 0; --i)
                    particles_.spawn("vault_connection", hole[0], hole[1], hole[2], x - hole[0] + within(-0.5, 0.5), y + 0.9 - hole[1] + within(-0.5, 0.5), z - hole[2] + within(-0.5, 0.5));
            };
            for (const net::Uuid& id : v.players) {
                if (id == remote_->selfId()) sparks(player_.x, player_.y, player_.z);
                for (const auto& [number, p] : remote_->players()) {
                    if (p.id == id) sparks(p.x, p.y, p.z);
                }
            }
        }
        if (randomFloat() <= 0.5f) {
            const double x = pos[0] + within(0.1, 0.9), y = pos[1] + within(0.25, 0.75), z = pos[2] + within(0.1, 0.9);
            particles_.spawn("smoke", x, y, z, 0.0, 0.0, 0.0);
            if (!v.shown.isEmpty()) particles_.spawn(registry_->get(b, "ominous") == "true" ? "soul_fire_flame" : "small_flame", x, y, z, 0.0, 0.0, 0.0);
        }
        if (!v.shown.isEmpty() && randomFloat() <= 0.02f) {
            const std::array<double, 3> at = {pos[0] + 0.5, pos[1] + 0.5, pos[2] + 0.5};
            const float volume = randomFloat() * 0.25f + 0.75f;
            playWorldSound("block.vault.ambient", SoundSource::Blocks, volume, randomFloat() + 0.5f, &at);
        }
    }
}

void GameSession::forgetServerBlocks(int cx, int cz) {
    const auto clear = [&](auto& map) {
        for (auto it = map.lower_bound({cx * 16, INT_MIN, INT_MIN}); it != map.end() && it->first[0] < cx * 16 + 16;) it = chunkOf(it->first[2]) == cz ? map.erase(it) : std::next(it);
    };
    clear(storages_.all());
    clear(blockAnims_);
    clear(vaults_);
    clear(trialSpawners_);
    nearBlocksAt_ = 0;
}

// ResolvableProfile: a skin named outright (the `textures` property), else an account's id to ask for. What is found is kept in the head's data as `skin`.
// ponytail: a head with only a name, or with a picture of the game's own named in its profile, looks like Steve
// What a head's profile names: a skin, or else whose it is (an id or a name). It may be the name alone.
static std::pair<std::optional<net::SkinInfo>, std::string> headProfile(const NbtTag& profile) {
    if (profile.type == NbtTag::Type::String) return {std::nullopt, profile.text};
    if (const NbtTag* properties = profile.get("properties")) {
        for (const NbtTag& p : properties->items) {
            if (p.getString("name") != "textures") continue;
            if (const auto skin = net::parseTexturesProperty(p.getString("value"))) return {net::SkinInfo{skin->hash, skin->slim, {}}, {}};
        }
    }
    if (const NbtTag* id = profile.get("id"); id != nullptr && id->numbers.size() == 4) {
        std::string hex;
        for (const std::int64_t part : id->numbers) hex += format("%08x", static_cast<unsigned>(part & 0xFFFFFFFF));
        return {std::nullopt, hex};
    }
    return {std::nullopt, profile.getString("name")};
}

void GameSession::wantHeadSkin(BlockStorage& head) {
    const NbtTag* profile = head.data.get("profile");
    if (profile == nullptr) return;
    if (!headSkins_) headSkins_ = std::make_unique<net::SkinFetcher>();
    const auto [skin, who] = headProfile(*profile);
    if (skin) {
        head.data.put("skin", NbtTag::ofString(skin->hash));
        if (!models_.hasPicture("skin/" + skin->hash)) headSkins_->request(*skin);
    } else if (!who.empty()) {
        head.data.put("skin_of", NbtTag::ofString(who));
        if (const auto known = headSkins_->profileSkin(who)) head.data.put("skin", NbtTag::ofString(known->hash));
        else headSkins_->requestProfile(who);
    }
}

void GameSession::wantHeadSkins() {
    for (auto& [pos, storage] : storages_.all()) {
        if (storage->kind == StorageKind::Skull) wantHeadSkin(*storage);
    }
}

void GameSession::resourcesReloaded() {
    packSteps_ = 1 | 2 | 8 | 16 | 32;
    oldModelsAt_ = {};
    packStepsAt_ = {};
    finishPackChange();
}

// Each step by itself: one that finds no memory (the Wii, near its limit: it ended the game) leaves the others their turn and comes again.
void GameSession::finishPackChange() {
    if (packSteps_ == 0 || std::chrono::steady_clock::now() < packStepsAt_) return;
    SlowSteps steps;
    const auto step = [&](unsigned bit, const char* name, const auto& work) {
        if ((packSteps_ & bit) == 0) return;
        try {
            work();
            packSteps_ &= ~bit;
        } catch (const std::bad_alloc&) {
            log::line("%s: no memory, once more in a second", name);
        }
        steps.done(name);
    };
    step(1, "packs: pictures let go", [&] {
        mapSprites_.clear();
        fontSheet_ = {};
        for (auto& [id, picture] : mapPictures_) picture.stale = true;
        if (mobs_) mobs_->letGo();
        hand_.reload();
        itemIcons_.reload();
        particles_.reloadPictures();
    });
    step(2, "packs: block models", [&] {
        if (!models_.reload(resources_)) return;
        packSteps_ |= 4;
    });
    step(4, "packs: chunks", [&] {
        models_.setBiomes(serverBiomes_ ? serverBiomes_.get() : overworld_ ? &overworld_->biomes() : flatWorld_.registry.get());  // (a pack's colour maps)
        renderer_.reloadChunks();
    });
    step(8, "packs: the sky", [&] { renderer_.reloadSkyPictures(); });  // (the sun, moon and End sky: read once and kept)
    step(16, "packs: the player", [&] {
        std::string error;
        if (auto fresh = PlayerBodyRenderer::create(resources_, resources_.dataRoot(), error, models_.cardReader())) body_ = std::move(fresh);
    });
    packStepsAt_ = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    if (packSteps_ == 32) {  // (all but this one: the models from before, once no chunk can still be in the making with them)
        if (oldModelsAt_ == std::chrono::steady_clock::time_point{}) oldModelsAt_ = packStepsAt_ + std::chrono::seconds(30);
        else if (packStepsAt_ > oldModelsAt_) models_.dropRetired(), packSteps_ = 0;
    }
}

void GameSession::makeRoomForPacks() {
    mapSprites_.clear();
    if (mobs_) mobs_->letGo();
    hand_.reload();
    itemIcons_.reload();
    particles_.reloadPictures();
    services_.sounds.letGo();
}

void GameSession::drawWornHead(const ItemStack& worn, const BodyHands& body, int sky, int block, const Matrix4f* viewProj) {
    if (body.hasHead && !worn.isEmpty() && worn.type().armorSlot == EquipSlot::None && worn.type().name != "elytra") hand_.renderOnHead(renderer_, viewProj != nullptr ? *viewProj : renderer_.viewProjection(), worn, body.head, sky, block);
}

void GameSession::pumpHeadSkins() {
    for (const std::string& components : models_.takeHeadsWanted()) {  // (heads in hands, on heads and in slots)
        const auto profile = parseSnbt(componentValue(components, "profile"));
        if (!profile) continue;
        if (!headSkins_) headSkins_ = std::make_unique<net::SkinFetcher>();
        const auto [skin, who] = headProfile(*profile);
        if (skin) {
            models_.setHeadPicture(components, "skin/" + skin->hash);
            if (!models_.hasPicture("skin/" + skin->hash)) headSkins_->request(*skin);
        } else if (!who.empty()) {
            headSkins_->requestProfile(who);
            headsToName_.emplace_back(components, who);
        }
    }
    if (!headSkins_) return;
    std::erase_if(headsToName_, [this](const auto& head) {
        const auto skin = headSkins_->profileSkin(head.second);
        if (skin) models_.setHeadPicture(head.first, "skin/" + skin->hash);
        return skin.has_value();
    });
    for (net::SkinFetcher::Done& d : headSkins_->takeFinished()) {
        if (d.cape) continue;
        d.image.height = 16;  // (a head's part of the picture: the rest is not kept)
        d.image.rgba.resize(static_cast<std::size_t>(d.image.width) * 16 * 4);
        d.image.rgba.shrink_to_fit();
        const auto inUse = [this](const std::string& name) {  // a head in a loaded chunk wears it
            return std::any_of(storages_.all().begin(), storages_.all().end(), [&](const auto& e) { return e.second->kind == StorageKind::Skull && "skin/" + e.second->data.getString("skin") == name; });
        };
        std::string gone;
        const bool added = models_.addPicture("skin/" + d.hash, std::move(d.image), inUse, gone);
        if (!added || !gone.empty()) headSkins_->forget(added ? gone.substr(5) : d.hash);  // (it may be asked for again)
        if (!added) continue;
        for (auto& [pos, storage] : storages_.all()) {
            if (storage->kind != StorageKind::Skull) continue;
            if (const std::string of = storage->data.getString("skin_of"); !of.empty() && !storage->data.contains("skin")) {
                if (const auto skin = headSkins_->profileSkin(of)) storage->data.put("skin", NbtTag::ofString(skin->hash));
            }
            if (storage->data.getString("skin") == d.hash && renderer_.level().isLoaded(pos[0], pos[2])) renderer_.remeshBlock(pos[0], pos[1], pos[2]);
        }
    }
}

void GameSession::setServerBlockHandlers() {
    net::RemoteHandler& h = remoteHandler_;
    h.blockEntity = [this](int x, int y, int z, const std::string& kind, const NbtTag& data) {
        if (bare(kind) == "vault") {  // (what it shows and whom it is open to; the rest is the server's alone)
            OpenVault& v = vaults_[{x, y, z}];
            v = {};
            const NbtTag* shared = data.get("shared_data");
            if (shared == nullptr) return;
            if (const NbtTag* item = shared->get("display_item")) v.shown = stackFromNbt(*item);
            v.range = shared->getDouble("connected_particles_range", v.range);
            if (const NbtTag* players = shared->get("connected_players")) {
                for (const NbtTag& id : players->items) {
                    if (id.numbers.size() != 4) continue;
                    net::Uuid& to = v.players.emplace_back();
                    for (std::size_t i = 0; i < 16; ++i) to[i] = static_cast<std::uint8_t>(id.numbers[i / 4] >> (24 - 8 * (i % 4)));
                }
            }
            return;
        }
        if (bare(kind) == "trial_spawner") {  // (TrialSpawnerStateData.getUpdateTag)
            TrialSpawnerState& t = trialSpawners_[{x, y, z}];
            t.nextAt = data.getInt("next_mob_spawns_at");
            const NbtTag* spawn = data.get("spawn_data");
            const NbtTag* entity = spawn != nullptr ? spawn->get("entity") : nullptr;
            t.cagedMob = entity != nullptr ? bare(entity->getString("id")) : std::string();
            t.cagedBaby = entity != nullptr && entity->getInt("IsBaby") != 0;
            return;
        }
        const StorageKind storage = storageOf(bare(kind));
        if (storage == StorageKind::None) return;
        BlockStorage& s = storages_.ensure({x, y, z}, storage);
        s.data = data;
        if (storage == StorageKind::Skull) wantHeadSkin(s);
        if (storage == StorageKind::Shelf || storage == StorageKind::Campfire) {
            for (int i = 0; i < s.items.size(); ++i) s.items.item(i) = ItemStack();
            if (const NbtTag* items = data.get("Items")) {
                for (const NbtTag& t : items->items) {
                    const int slot = static_cast<int>(t.getInt("Slot"));
                    if (slot >= 0 && slot < s.items.size()) s.items.item(slot) = stackFromNbt(t);
                }
            }
        }
        nearBlocksAt_ = 0;
        if (renderer_.level().isLoaded(x, z)) renderer_.remeshBlock(x, y, z);
    };
    h.blockEvent = [this](int x, int y, int z, int b0, int b1, int) {
        if (!renderer_.level().isLoaded(x, z)) return;
        const Block b = renderer_.level().block(x, y, z);
        const std::string& name = registry_->type(b).name;
        const std::array<int, 3> pos = {x, y, z};
        const StorageKind kind = storageKindOf(name);
        if (kind == StorageKind::Chest || kind == StorageKind::EnderChest || kind == StorageKind::Shulker) {
            if (b0 != 1) return;
            if (b1 > 0 || blockAnims_.count(pos) != 0) blockAnim(pos, 0).lid.open = b1 > 0;
            if (const auto other = chestPartner(x, y, z); other && (b1 > 0 || blockAnims_.count(*other) != 0)) blockAnim(*other, 0).lid.open = b1 > 0;
        } else if (name == "bell" && b0 == 1) {
            static constexpr int kTurn[6] = {0, 0, 0, 2, 3, 1};
            blockAnim(pos, 1).bell.ring(kTurn[static_cast<std::size_t>(std::clamp(b1, 0, 5))]);
        } else if (name == "decorated_pot" && b0 == 1) {
            blockAnim(pos, 2).pot = PotWobble{b1 == 0, gameTime_};
        } else if (name == "note_block") {
            const std::string instrument(registry_->get(b, "instrument"));
            const int note = std::atoi(std::string(registry_->get(b, "note")).c_str());
            const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
            const bool head = instrument == "zombie" || instrument == "skeleton" || instrument == "creeper" || instrument == "dragon" || instrument == "wither_skeleton" ||
                              instrument == "piglin" || instrument == "custom_head";
            if (!head) {
                net::ParticleSpec spec;
                spec.name = "note";
                serverParticle(spec, x + 0.5, y + 1.2, z + 0.5, note / 24.0, 0.0, 0.0);
            }
            if (instrument == "custom_head") {  // NoteBlock.getCustomSoundId: a player's head has a sound of its own, or none
                const BlockStorage* skull = storages_.find({x, y + 1, z});
                const std::string sound = skull != nullptr && skull->kind == StorageKind::Skull ? skull->data.getString("note_block_sound") : std::string();
                if (!sound.empty()) playWorldSound(bare(sound), SoundSource::Records, 3.0f, 1.0f, &at);
                return;
            }
            playWorldSound(head ? "block.note_block.imitate." + instrument : "block.note_block." + (instrument.empty() ? std::string("harp") : instrument), SoundSource::Records, 3.0f,
                           head ? 1.0f : static_cast<float>(std::pow(2.0, (note - 12) / 12.0)), &at);
        } else if ((name == "piston" || name == "sticky_piston") && redstone_) {
            redstone_->pistonEvent(x, y, z, b0);
        } else if (name == "end_gateway" && b0 == 1) {
            particles_.gustBurst(x + 0.5, y + 0.5, z + 0.5, false);
        }
    };
    h.blockDestruction = [this](int breaker, int x, int y, int z, int progress) {
        if (breaker == remote_->selfEntity()) return;
        if (progress < 0 || progress > 9) crackedBlocks_.erase(breaker);
        else crackedBlocks_[breaker] = {{x, y, z}, progress, gameTime_ + 400};
    };
}

// ---------------------------------------------------------------------------------------------------------------
// The scoreboard, the boss bars, the border.

void GameSession::setServerHudHandlers() {
    net::RemoteHandler& h = remoteHandler_;
    scoreboard_ = {};
    bossbars_.clear();
    serverSlots_.clear();
    h.bossBar = [this](const net::BossBarPacket& p) {
        static const char* const kColors[7] = {"pink", "blue", "red", "green", "yellow", "purple", "white"};
        static const char* const kStyles[5] = {"progress", "notched_6", "notched_10", "notched_12", "notched_20"};
        const std::string id(p.id.begin(), p.id.end());
        auto bar = std::find_if(bossbars_.begin(), bossbars_.end(), [&](const CustomBossbar& b) { return b.id == id; });
        if (p.op == 1) {
            if (bar != bossbars_.end()) bossbars_.erase(bar);
            return;
        }
        if (bar == bossbars_.end()) {
            if (p.op != 0) return;
            bar = bossbars_.insert(bossbars_.end(), CustomBossbar{});
            bar->id = id;
            bar->max = 1000;
            bar->player = true;
        }
        if (p.op == 0 || p.op == 2) bar->value = static_cast<int>(std::lround(std::clamp(p.progress, 0.0f, 1.0f) * 1000.0f));
        if (p.op == 0 || p.op == 3) bar->name = legacyText(p.name);
        if (p.op == 0 || p.op == 4) {
            bar->color = kColors[static_cast<std::size_t>(std::clamp(p.color, 0, 6))];
            bar->style = kStyles[static_cast<std::size_t>(std::clamp(p.overlay, 0, 4))];
        }
        if (p.op == 0 || p.op == 5) bar->flags = p.flags;
    };
    h.displayObjective = [this](int slot, const std::string& objective) {
        if (objective.empty()) serverSlots_.erase(slot);
        else serverSlots_[slot] = objective;
        scoreboard_.sidebar = serverSlots_.count(1) != 0 ? serverSlots_.at(1) : std::string();
    };
    h.objective = [this](const net::ObjectivePacket& p) {
        if (p.method == 1) return scoreboard_.removeObjective(p.name);
        Objective* o = scoreboard_.objective(p.name);
        if (o == nullptr) {
            scoreboard_.objectives.push_back({p.name, "dummy", {}, false, {}});
            o = &scoreboard_.objectives.back();
        }
        o->displayName = legacyText(p.title);
        o->hearts = p.hearts;
        o->numberFormat = numberFormat(p.format);
    };
    h.score = [this](const net::ScorePacket& p) {
        scoreboard_.access(p.owner, p.objective) = p.score;
        const std::pair<std::string, std::string> key{p.owner, p.objective};
        if (!p.hasName && p.format.kind < 0) scoreboard_.looks.erase(key);
        else scoreboard_.looks[key] = {false, p.hasName ? legacyText(p.name) : std::string(), numberFormat(p.format)};
    };
    h.resetScore = [this](const std::string& owner, const std::string& objective) { (void)scoreboard_.reset(owner, objective); };
    h.border = [this](const net::BorderPacket& p) {
        using Kind = net::BorderPacket::Kind;
        if (p.kind == Kind::Init || p.kind == Kind::Center) border_.centerX = p.x, border_.centerZ = p.z;
        if (p.kind == Kind::Init || p.kind == Kind::Lerp) {
            border_.setSize(p.from, 0);
            border_.setSize(p.to, p.ticks);
        }
        if (p.kind == Kind::Size) border_.setSize(p.to, 0);
        if (p.kind == Kind::Init || p.kind == Kind::WarningDelay) border_.warningTime = p.warningTime;
        if (p.kind == Kind::Init || p.kind == Kind::WarningDistance) border_.warningBlocks = p.warningBlocks;
    };
    h.cooldown = [this](const std::string& group, int ticks) {
        if (ticks <= 0) itemCooldowns_.erase(bare(group));
        else itemCooldowns_[bare(group)] = {gameTime_, gameTime_ + ticks};
    };
}

// ---------------------------------------------------------------------------------------------------------------
// The windows, books, maps and recipes.

// A window for a menu the server opened: what is clicked in it is told to the server.
void GameSession::openServerMenu(RemoteMenuKind kind, int rows, int id, std::string title) {
    remoteMenu_ = std::make_unique<RemoteMenu>(inventoryMenu_->player(), kind, rows, id);
    remoteMenu_->onClicked = [this, id](int slot, int button, ClickType type, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried) {
        if (remote_ && remote_->inPlay()) remote_->sendContainerClick(id, slot, button, static_cast<int>(type), changed, carried);
    };
    remoteMenu_->onRemoved = [this, id] {
        if (remote_ && remote_->inPlay()) remote_->sendContainerClose(id);
        remoteMenuOpen_ = false;
    };
    remoteMenu_->experienceLevel = [this] { return vitals_.level; };
    remoteMenu_->onRename = [this](const std::string& name) {
        if (remote_ && remote_->inPlay()) remote_->sendRenameItem(name);
    };
    remoteMenu_->onSelectTrade = [this](int index) {
        if (remote_ && remote_->inPlay()) remote_->sendSelectTrade(index);
    };
    remoteMenu_->onButton = [this, id](int button) {
        if (remote_ && remote_->inPlay()) remote_->sendContainerButton(id, button);
    };
    remoteMenu_->onBeacon = [this](int primary, int secondary) {
        if (remote_ && remote_->inPlay()) remote_->sendSetBeacon(primary, secondary);
    };
    remoteMenu_->onSlotSwitched = [this, id](int slot, bool off) {  // (a crafter's)
        if (remote_ && remote_->inPlay()) remote_->sendCrafterSlot(id, slot, !off);
    };
    switch (kind) {
        case RemoteMenuKind::Stonecutter:
        case RemoteMenuKind::Loom:
        case RemoteMenuKind::Grindstone:
        case RemoteMenuKind::Smithing:
        case RemoteMenuKind::Cartography: remoteMenu_->setOfServer(stationRecipes_); break;
        default: break;
    }
    if (kind == RemoteMenuKind::Loom || kind == RemoteMenuKind::Stonecutter) {  // (the choice is heard at once; what is taken out is the server's to sound)
        remoteMenu_->onButton = [this, loom = kind == RemoteMenuKind::Loom, tell = remoteMenu_->onButton](int button) {
            tell(button);
            playWorldSound(loom ? "ui.loom.select_pattern" : "ui.stonecutter.select_recipe", SoundSource::Ui, 1.0f, 1.0f);
        };
    }
    if (kind == RemoteMenuKind::Loom) {
        remoteMenu_->loomPatternsFor = [this](const ItemStack& item) { return remote_ ? remote_->patternTag(loomTagOf(item)) : std::vector<std::string>{}; };
    }
    remoteMenuTitle_ = std::move(title);
    remoteMenuOpen_ = true;
    containerOpenRequested_ = true;
}

void GameSession::toastAdvancement(const AdvancementDef& d) {
    if (d.toast) toastQueue_.push_back(d);
}

Ingredient GameSession::serverIngredient(const std::vector<std::string>& cell) const {
    Ingredient out;
    for (const std::string& name : cell) {
        if (name.starts_with('#')) {
            if (const auto* tag = remote_ ? remote_->itemTag(name.find(':') == std::string::npos ? "minecraft:" + name.substr(1) : name.substr(1)) : nullptr) out.items.insert(out.items.end(), tag->begin(), tag->end());
        } else if (const auto item = itemRegistry().find(name)) {
            out.items.push_back(itemId(*item));
        }
    }
    std::sort(out.items.begin(), out.items.end());
    out.items.erase(std::unique(out.items.begin(), out.items.end()), out.items.end());
    return out;
}

std::vector<RecipeCollection> GameSession::serverRecipeCollections(RecipeBookType book) const {
    // The recipe_book_category registry: which book each number is in, and its tab there (the stonecutter's, smithing's and campfire's are in none).
    using C = RecipeCategory;
    using B = RecipeBookType;
    static constexpr std::pair<B, C> kCategories[] = {{B::Crafting, C::Building}, {B::Crafting, C::Redstone}, {B::Crafting, C::Equipment}, {B::Crafting, C::Misc},
                                                      {B::Furnace, C::Food},      {B::Furnace, C::Blocks},    {B::Furnace, C::Misc},       {B::BlastFurnace, C::Blocks},
                                                      {B::BlastFurnace, C::Misc}, {B::Smoker, C::Food}};
    std::vector<RecipeCollection> out;
    std::map<std::pair<int, int>, std::size_t> byGroup;
    for (const auto& [id, e] : serverRecipes_) {
        if (e.category < 0 || e.category >= static_cast<int>(std::size(kCategories)) || kCategories[e.category].first != book || e.display.result.isEmpty()) continue;
        BookRecipe r{std::to_string(id), e.display.result, e.display.width, e.display.height, {}};
        if (e.display.kind == 2) r.width = r.height = 1;
        for (const auto& cell : e.display.cells) r.ingredients.push_back(serverIngredient(cell));
        if (e.group != 0) {
            const auto [it, fresh] = byGroup.emplace(std::pair{e.category, e.group}, out.size());
            if (!fresh) {
                out[it->second].recipes.push_back(std::move(r));
                continue;
            }
        }
        out.push_back({kCategories[e.category].second, {std::move(r)}});
    }
    return out;
}

void GameSession::placeServerRecipe(int container, const std::string& id, bool all) {
    if (remote_) remote_->sendPlaceRecipe(container, std::atoi(id.c_str()), all);
}

void GameSession::setServerScreenHandlers() {
    net::RemoteHandler& h = remoteHandler_;
    h.openSign = [this](int x, int y, int z, bool front) {
        const std::string& name = registry_->type(renderer_.level().block(x, y, z)).name;
        if (isSignBlock(name)) editSign(x, y, z, front);
    };
    h.openBook = [this](int hand) {
        const ItemStack& book = hand == 1 ? inventory_.offhand() : inventory_.selectedItem();
        if (!book.isEmpty() && book.type().name == "written_book") bookRead_ = lecternPages(book);
    };
    // ClientboundMountScreenOpenPacket: a horse's, a llama's or a nautilus's window (its saddle, what it wears, the columns of its chest).
    h.mountScreen = [this](int container, int columns, int entity) {
        const auto on = remote_->players().find(entity);
        const std::string* type = on != remote_->players().end() ? remote_->mobName(on->second.type) : nullptr;
        if (type == nullptr) return remote_->sendContainerClose(container);
        const bool llama = type->find("llama") != std::string::npos, nautilus = type->find("nautilus") != std::string::npos;
        const int flags = (columns & 7) | (llama ? 32 : 8) | (*type == "horse" ? 16 : 0) | (nautilus ? 64 : 0);
        serverMount_ = {*type, (columns & 7) > 0};
        openServerMenu(RemoteMenuKind::Horse, flags, container, services_.language.get("entity.minecraft." + *type));
    };
    h.map = [this](const net::MapPacket& p) {
        const auto [it, fresh] = maps_.try_emplace(p.id);
        MapData& map = it->second;
        if (fresh) map.dimension = -1;  // (the server tells every marker, the player's too)
        map.scale = p.scale;
        map.locked = p.locked;
        if (p.decorations) {
            map.targets.clear();
            for (const auto& d : *p.decorations) map.targets.push_back({d.type, d.x, d.y, d.rotation, d.name});
        }
        for (int y = 0; y < p.height; ++y) {
            for (int x = 0; x < p.width; ++x) {
                const int at = (p.startY + y) * 128 + p.startX + x;
                if (p.startX + x < 128 && p.startY + y < 128) map.colors[static_cast<std::size_t>(at)] = p.colors[static_cast<std::size_t>(y * p.width + x)];
            }
        }
        if (p.width > 0) map.changed = true;
    };
    // ClientAdvancements.update: the server's tree with the player's progress in it.
    h.advancements = [this](const net::AdvancementsPacket& p) {
        const auto keyOf = [](const std::string& id) { return bare(id); };
        if (p.reset) serverAdvancements_.clear(), advancements_.clear();
        for (const std::string& id : p.removed) std::erase_if(serverAdvancements_, [&](const AdvancementDef& d) { return d.id == keyOf(id); });
        for (const auto& e : p.added) {
            if (!e.display) continue;  // (a recipe's)
            AdvancementDef d;
            d.id = keyOf(e.id);
            d.parent = keyOf(e.parent);
            d.icon = e.icon.isEmpty() ? std::string() : e.icon.type().name;
            d.frame = e.frame == 1 ? "challenge" : e.frame == 2 ? "goal" : "task";
            d.background = bare(e.background);
            d.hidden = e.hidden;
            d.toast = e.toast;
            d.title = plainText(e.title);
            d.description = plainText(e.description);
            d.requirements = e.requirements;
            d.x = e.x, d.y = e.y;
            std::erase_if(serverAdvancements_, [&](const AdvancementDef& old) { return old.id == d.id; });
            serverAdvancements_.push_back(std::move(d));
        }
        if (p.reset || !p.added.empty() || !p.removed.empty()) advancementTree_ = AdvancementTree::fromDefs(serverAdvancements_);
        for (const auto& g : p.progress) {
            const std::string id = keyOf(g.id);
            for (const auto& [criterion, met] : g.criteria) {
                if (met) advancements_.insert(id + "#" + criterion);
                else advancements_.erase(id + "#" + criterion);
            }
            const int at = advancementTree_ ? advancementTree_->indexOf(id) : -1;
            if (at < 0) continue;
            const AdvancementDef& d = advancementTree_->all()[static_cast<std::size_t>(at)];
            const bool done = !d.requirements.empty() && std::all_of(d.requirements.begin(), d.requirements.end(), [&](const std::vector<std::string>& any) {
                return std::any_of(any.begin(), any.end(), [&](const std::string& c) { return advancements_.count(id + "#" + c) != 0; });
            });
            if (!done) advancements_.erase(id);
            else if (advancements_.insert(id).second && !p.reset && p.show) toastAdvancement(d);
        }
    };
    h.advancementsTab = [this](const std::string& tab) { advancementTab_ = bare(tab); };
    h.stats = [this](const std::vector<net::StatUpdate>& stats) {
        for (const net::StatUpdate& s : stats) stats_[s.key] = s.value;
        ++statsRevision_;
    };
    h.codeOfConduct = [this](const std::string& words) { conduct_ = words; };
    h.resourcePack = [this](const ServerPackOffer& offer) { packEvents_.push_back({offer, {}}); };
    h.resourcePackGone = [this](const std::optional<net::Uuid>& id) { packEvents_.push_back({{}, id}); };
    h.recipesAdded = [this](const std::vector<net::RecipeBookEntry>& entries, bool replace) {
        if (replace) serverRecipes_.clear(), knownRecipes_.clear();
        std::vector<Item> fresh;
        for (const net::RecipeBookEntry& e : entries) {
            if ((e.flags & 1) != 0 && !e.display.result.isEmpty()) fresh.push_back(e.display.result.item);
            serverRecipes_[e.id] = e;
        }
        if (!fresh.empty()) recipeToast_.add(fresh);
        // Which of the game's own recipes these are (the console look's crafting goes by them).
        // ponytail: told apart by what they make and of how many things, not by each cell
        const auto recipes = currentRecipeManager();
        if (!recipes) return;
        std::set<std::pair<int, std::size_t>> made;
        for (const net::RecipeBookEntry& e : entries) {
            const auto used = std::count_if(e.display.cells.begin(), e.display.cells.end(), [](const auto& c) { return !c.empty(); });
            if (e.display.kind <= 1) made.insert({static_cast<int>(e.display.result.item), static_cast<std::size_t>(used)});
        }
        for (const ShapedRecipe& r : recipes->shaped()) {
            const auto used = std::count_if(r.cells.begin(), r.cells.end(), [](const Ingredient& c) { return !c.empty(); });
            if (made.count({static_cast<int>(r.result.item), static_cast<std::size_t>(used)}) != 0) knownRecipes_.insert(r.id);
        }
        for (const ShapelessRecipe& r : recipes->shapeless()) {
            if (made.count({static_cast<int>(r.result.item), r.ingredients.size()}) != 0) knownRecipes_.insert(r.id);
        }
        for (const TransmuteRecipe& r : recipes->transmute()) {
            if (made.count({static_cast<int>(r.result), 2}) != 0) knownRecipes_.insert(r.id);
        }
    };
    h.stationRecipes = [this](const net::StationRecipesPacket& p) {
        auto recipes = std::make_shared<StationRecipes>();
        for (const auto& [name, items] : p.accepts) {
            for (const std::uint16_t item : items) recipes->accepts[name].insert(static_cast<Item>(item));
        }
        for (const auto& [input, result] : p.cuts) {
            CookingRecipe r;
            r.kind = CookingKind::Stonecutting;
            r.ingredient = serverIngredient(input);
            r.result = result;
            recipes->cuts.push_back(std::move(r));
        }
        stationRecipes_ = std::move(recipes);
    };
    h.recipesRemoved = [this](const std::vector<int>& ids) {
        for (const int id : ids) serverRecipes_.erase(id);
    };
    h.recipeBookSettings = [this](const std::array<std::pair<bool, bool>, 4>& books) {
        recipeBook_ = 0;
        for (std::size_t i = 0; i < 4; ++i) recipeBook_ |= (books[i].first ? 1 << i : 0) | (books[i].second ? 16 << i : 0);
    };
    h.ghostRecipe = [this](int container, const net::RecipeDisplayInfo& recipe) { ghostRecipe_ = {container, recipe}; };
}

}  // namespace falcon
