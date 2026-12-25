// What the world does to the mobs in it: water over the head, a block round it, powder snow, fire, cacti and the like; and what a hurt
// zombie or a robbed piglin makes of it.
#include "falcon/world/hazards.hpp"
#include "falcon/util/floor.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {
namespace {

int fl(double v) { return falcon::floorToInt(v); }

enum class Touch : std::uint8_t { None, Fire, SoulFire, Magma, Cactus, Berries, Campfire, SoulCampfire, WitherRose, PowderSnow, Cauldron, LavaCauldron };

// What touching each block type does, found once.
Touch touchOf(const BlockRegistry& registry, Block b) {
    static const std::vector<Touch> table = [&registry] {
        static constexpr std::pair<std::string_view, Touch> kBlocks[] = {
            {"fire", Touch::Fire}, {"soul_fire", Touch::SoulFire}, {"magma_block", Touch::Magma}, {"cactus", Touch::Cactus}, {"sweet_berry_bush", Touch::Berries},
            {"campfire", Touch::Campfire}, {"soul_campfire", Touch::SoulCampfire}, {"wither_rose", Touch::WitherRose}, {"powder_snow", Touch::PowderSnow},
            {"water_cauldron", Touch::Cauldron}, {"powder_snow_cauldron", Touch::Cauldron}, {"lava_cauldron", Touch::LavaCauldron}};
        std::vector<Touch> t(registry.blocks().size(), Touch::None);
        for (std::size_t i = 0; i < t.size(); ++i) {
            for (const auto& [name, touch] : kBlocks) {
                if (registry.blocks()[i].name == name) t[i] = touch;
            }
        }
        return t;
    }();
    const std::size_t type = static_cast<std::size_t>(registry.state(b).block);
    return type < table.size() ? table[type] : Touch::None;
}

}  // namespace

// LayeredCauldronBlock.lowerFillLevel: a third less in it, empty after the last.
Block drainedCauldron(Block b) {
    const BlockRegistry& registry = blockRegistry();
    const std::string_view level = registry.get(b, "level");
    if (level == "3" || level == "2") return registry.with(b, "level", level == "3" ? "2" : "1");
    return registry.find("cauldron").value_or(Block::Air);
}

// LivingEntity.baseTick and the blocks' entityInside / stepOn, for a mob. ponytail: looked at every fourth tick (a hurt mob is spared for
// ten anyway), so the counters go up by four.
void Mobs::tickSurroundings(Mob& m, const MobTick& in) {
    constexpr int kStep = 4;
    if ((m.age + m.id) % kStep != 0 || (m.species->traits & (kMobDragon | kMobCrystal | kMobNoClip | kMobFangs | kMobStand | kMobCushion)) != 0) return;
    const std::string_view id = m.species->id;
    if (id == "warden" && (m.emerging > 0 || m.digging > 0)) return;
    const Level& level = *in.level;
    const BlockRegistry& registry = blockRegistry();
    const auto become = [&](const char* species, const char* sound) {  // Mob.convertTo, keeping what it wears and holds
        if (host_.sound) host_.sound(sound, m.x, m.y, m.z, 1.0f, 1.0f, true);
        m.species = mobSpecies(species);
        m.health = m.species->health;
        m.wet = m.chill = 0;
        m.path.clear();
    };

    const Block atEye = level.block(fl(m.x), fl(m.eyeY()), fl(m.z));
    if (registry.state(atEye).has(kStateWater)) {
        m.wet += kStep;
        const bool turns = id == "zombie" || id == "husk" || id == "zombie_villager" || id == "frostbite";
        if (turns && m.wet >= 900) {  // Zombie.tick: 600 ticks under water, then 300 of shaking. ponytail: coming up for air starts it all over
            if (id == "husk") become("zombie", "entity.husk.converted_to_zombie");
            else if (id == "frostbite") become("zombie", "entity.frostbite.converted_to_zombie");
            else become("drowned", "entity.zombie.converted_to_drowned");
            return;
        }
        const bool breathes = undeadMob(m) || (m.species->traits & kMobSwims) != 0 || id == "axolotl" || id == "frog" || id == "turtle" || id == "copper_golem" || id == "iron_golem" ||
                              id == "nautilus" || id == "dolphin" || m.effects.level("water_breathing") >= 0;
        if (!breathes && m.wet >= 320) {  // (300 ticks of air, then two points a second)
            m.wet = 300;
            hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, true);
        }
    } else {
        m.wet = 0;
        // Entity.isInWall: a block that suffocates at its eyes. (a shulker is part of its block)
        if (id != "shulker" && !m.sleeping) {
            const double r = static_cast<double>(m.width) * 0.4;
            bool inWall = false;
            for (const double dx : {-r, r}) {
                for (const double dz : {-r, r}) {
                    const int bx = fl(m.x + dx), bz = fl(m.z + dz);
                    if (inWall || !level.isLoaded(bx, bz)) continue;
                    const Block b = level.block(bx, fl(m.eyeY()), bz);
                    inWall = registry.state(b).has(kStateFullCollision) && suffocates(registry.type(b).name);
                }
            }
            if (inWall) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
    }
    if (m.dead()) return;

    const bool fireproof = (m.species->traits & kMobFireImmune) != 0 || m.effects.level("fire_resistance") >= 0;
    const bool moved = std::max(std::abs(m.x - m.xo), std::abs(m.z - m.zo)) >= 0.003;
    const Aabb box = m.box().deflated(1.0e-5);
    bool snowed = false;
    for (int y = fl(box.minY); y <= fl(box.maxY); ++y) {
        for (int x = fl(box.minX); x <= fl(box.maxX); ++x) {
            for (int z = fl(box.minZ); z <= fl(box.maxZ); ++z) {
                const Block b = level.block(x, y, z);
                const Touch touch = touchOf(registry, b);
                if (touch == Touch::None || m.dead()) continue;
                switch (touch) {
                    case Touch::Fire:
                    case Touch::SoulFire:
                        if (fireproof) break;
                        hurt(m.id, touch == Touch::Fire ? 1.0f : 2.0f, m.x, m.z, 0.0f, false);
                        m.burn = std::max(m.burn, 160);
                        break;
                    case Touch::Cactus: hurt(m.id, 1.0f, m.x, m.z, 0.0f, false); break;
                    case Touch::Berries:
                        if (moved && id != "fox" && id != "bee" && registry.get(b, "age") != "0") hurt(m.id, 1.0f, m.x, m.z, 0.0f, false);
                        break;
                    case Touch::Campfire:
                    case Touch::SoulCampfire:
                        if (!fireproof && registry.get(b, "lit") == "true") hurt(m.id, touch == Touch::Campfire ? 1.0f : 2.0f, m.x, m.z, 0.0f, false);
                        break;
                    case Touch::WitherRose:
                        if (in.difficulty > 0 && id != "wither_skeleton" && id != "wither") (void)addEffect(m.id, StatusEffect{"wither", 0, 40, true});
                        break;
                    case Touch::PowderSnow: snowed = true; break;
                    case Touch::LavaCauldron:  // LavaCauldronBlock.entityInside: as in lava
                        if (fireproof || box.minY >= y + 0.9375) break;
                        hurt(m.id, 4.0f, m.x, m.z, 0.0f, false);
                        m.burn = std::max(m.burn, 300);
                        break;
                    case Touch::Cauldron:  // LayeredCauldronBlock.entityInside: it puts out what burns, for a third of what is in it
                        if (m.burn > 0 && in.mobGriefing && host_.setBlock) {
                            m.burn = 0;
                            host_.setBlock(x, y, z, drainedCauldron(b));
                        }
                        break;
                    default: break;
                }
            }
        }
    }
    if (m.dead()) return;
    if (m.onGround && !fireproof && touchOf(registry, level.block(fl(m.x), fl(m.y - 0.2), fl(m.z))) == Touch::Magma) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false);  // (MagmaBlock.stepOn)
    if (snowed) m.burn = 0;
    const bool leather = std::any_of(m.armor.begin(), m.armor.end(), [](const std::string& a) { return a.starts_with("leather_"); });
    if (undeadMob(m)) {  // (#immune_to_freezing) Skeleton / Zombie.tick's ConversionTracker: 140 ticks in powder snow, then 300 of shaking; out of it, all over again
        const bool turns = id == "skeleton" || id == "zombie" || id == "husk" || id == "drowned";
        m.chill = snowed && !leather && turns ? m.chill + kStep : 0;
        if (m.chill < 440) return;
        if (id == "skeleton") become("stray", "entity.skeleton.converted_to_stray");
        else if (id == "zombie") become("frostbite", "entity.zombie.converted_to_frostbite");
        else if (id == "husk") become("zombie", "entity.husk.converted_to_zombie");
        else if (id == "drowned") become("zombie", "entity.drowned.converted_to_zombie");
        return;
    }
    // LivingEntity.aiStep: powder snow and the Freezing effect each add a tick of cold a tick; without either it thaws twice as fast. (Not
    // while it burns: Entity.canFreeze.)
    const bool freezing = m.effects.level("freezing") >= 0;
    if (leather || m.burn > 0 || (!snowed && !freezing)) {
        m.chill = std::max(0, m.chill - 2 * kStep);
        return;
    }
    if (id == "polar_bear" || id == "snow_golem") return;
    m.chill = std::min(kFrozenFully, m.chill + (snowed ? kStep : 0) + (freezing ? kStep : 0));
    if (m.chill >= kFrozenFully && (m.age + m.id) % 40 == 0) hurt(m.id, (freezing ? 1.5f : 1.0f) * (id == "strider" || id == "blaze" || id == "magma_cube" ? 5.0f : 1.0f), m.x, m.z, 0.0f, false, true);
}

// PiglinAi.angerNearbyPiglins: a chest opened or a block of #guarded_by_piglins broken: the grown piglins within 16 turn on the player.
void Mobs::angerPiglins(double x, double y, double z) {
    for (Mob& o : mobs_) {
        if (o.dead() || o.growth < 0 || std::string_view(o.species->id) != "piglin") continue;
        if ((o.x - x) * (o.x - x) + (o.y - y) * (o.y - y) + (o.z - z) * (o.z - z) <= 16.0 * 16.0) o.angry = 600;
    }
}

// Zombie.hurtServer: on Hard a hurt zombie may call another of its kind to a dark place 7 to 40 blocks off (its own chance, up to a tenth;
// each call costs both of them 0.05 of it).
void Mobs::callReinforcement(Mob& m, const MobTick& in) {
    m.callsHelp = false;
    if (m.reinforce < 0.0f) m.reinforce = random() * 0.1f;
    if (in.difficulty < 3 || !in.spawnMobs || !in.spawnMonsters || random() >= m.reinforce) return;
    const auto away = [this] { return (7 + randomInt(34)) * (randomInt(3) - 1); };
    const Level& level = *in.level;
    for (int tries = 0; tries < 50; ++tries) {
        const int x = fl(m.x) + away(), y = fl(m.y) + away(), z = fl(m.z) + away();
        if (!level.isLoaded(x, z) || !mobBlocks(level.block(x, y - 1, z)) || mobBlocks(level.block(x, y, z)) || mobBlocks(level.block(x, y + 1, z)) || mobHazard(level.block(x, y, z))) continue;
        int sky = 0, block = 0;
        if (host_.light) host_.light(x, y, z, sky, block);
        if (block > 0 || std::max(0, sky - static_cast<int>(std::lround(in.darkSteps))) > randomInt(8)) continue;
        const double dx = x + 0.5 - in.player[0], dy = y - in.player[1], dz = z + 0.5 - in.player[2];
        if (dx * dx + dy * dy + dz * dz < 49.0) continue;
        pending_.push_back({m.species->id, x + 0.5, static_cast<double>(y), z + 0.5, 0, [chance = std::max(0.0f, random() * 0.1f - 0.05f)](Mob& z2) {
                                z2.target = 1;
                                z2.reinforce = chance;
                            }});
        m.reinforce = std::max(0.0f, m.reinforce - 0.05f);
        return;
    }
}

}  // namespace falcon
