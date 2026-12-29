#include <cstdio>
#include <utility>
#include "falcon/world/fluids.hpp"
#include "falcon/util/floor.hpp"
#include "falcon/world/mob.hpp"

#include "falcon/util/slow_part.hpp"
#include "falcon/world/attributes.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/boat.hpp"
#include "falcon/world/hazards.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/rails.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/worldgen/random.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/world/player.hpp"

#include <algorithm>
#include <cstring>
#include <cmath>
#include <limits>
#include <optional>
#include <span>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr float kDegrees = 57.29577951308232f;

int fl(double v) { return falcon::floorToInt(v); }
// The camel and the camel husk share the camel's ride, dash and saddle (CamelHusk extends Camel); the husk never breeds.
bool camelKind(std::string_view id) { return id == "camel" || id == "camel_husk"; }
// Camel: sitting down takes 40 ticks, getting up 52; until it is up again it goes nowhere.
constexpr int kCamelSitTicks = 40, kCamelStandTicks = 52;
bool camelStays(const Mob& m) { return m.camelSits || m.poseTicks < kCamelStandTicks; }
void camelStandsAtOnce(Mob& m) { m.camelSits = false, m.poseTicks = 1000; }
bool nautilusKind(std::string_view id) { return id == "nautilus" || id == "zombie_nautilus"; }

// The voices a chicken, a cow, a pig, a cat and a wolf are drawn from as they spawn (the game's sound variants, minus the classic one, which is
// Mob::voice left empty); none for any other kind.
std::span<const char* const> voicesOf(std::string_view id) {
    static constexpr const char* kChicken[] = {"picky"}, *kCow[] = {"moody"}, *kPig[] = {"big", "mini"}, *kCat[] = {"royal"};
    static constexpr const char* kWolf[] = {"angry", "big", "cute", "grumpy", "puglin", "sad"};
    if (id == "chicken") return kChicken;
    if (id == "cow") return kCow;
    if (id == "pig") return kPig;
    if (id == "cat") return kCat;
    if (id == "wolf") return kWolf;
    return {};
}

// The event of a mob's sound `what` ("hurt", "eat", ...). A few kinds sound like another, some babies have a set of their own, and the drawn
// voice names the rest; then what the mob is in or doing picks among a kind's own (each kind's getHurtSound and the like).
std::string mobSound(const Mob& m, std::string_view what) {
    std::string_view id = m.species->id;
    if (id == "cave_spider") id = "spider";
    else if (id == "mooshroom") id = "cow";
    else if (id == "trader_llama") id = "llama";
    else if (id == "pufferfish") id = "puffer_fish";
    const bool baby = m.growth < 0, cry = what == "hurt" || what == "death", said = cry || what == "ambient";
    std::string name = "entity.", end;
    if (baby && (id == "cat" || id == "chicken" || id == "horse" || id == "nautilus" || id == "pig" || id == "wolf")) name += "baby_";
    else if (baby && id == "happy_ghast" && said) id = "ghastling";
    else if (id == "sulfur_cube" && m.size == 1) name += "small_";
    name += id;
    if (!baby && !m.voice.empty() && !(what == "step" && (id == "pig" || id == "wolf"))) name += "_" + m.voice;
    if (id == "copper_golem" && (cry || what == "step") && m.weather >= 2) name += m.weather == 2 ? "_weathered" : "_oxidized";
    if (m.screaming) name += ".screaming";
    if ((cry || what == "squish") && (((id == "slime" || id == "magma_cube") && m.size == 1))) end = "_small";
    if (baby && ((id == "turtle" && cry) || (id == "polar_bear" && what == "ambient"))) end = "_baby";
    if (m.inWater ? (id == "drowned" && said) || ((id == "dolphin" || id == "skeleton_horse") && what == "ambient") : false) end = "_water";
    if (!m.inWater && said && (nautilusKind(id) || id == "guardian" || id == "elder_guardian")) end = "_land";
    if (id == "shulker" && what == "hurt" && m.peekTarget == 0) end = "_closed";
    if (id == "armadillo" && what == "hurt" && m.rolled > 0) end = "_reduced";
    if (id == "creaking" && what == "hurt") what = "sway";
    return name + "." + std::string(what) + end;
}

// Mob.getSoundVolume, where a kind has its own.
float mobVolume(const Mob& m) {
    const std::string_view id = m.species->id;
    if (id == "ghast" || id == "ender_dragon") return 5.0f;
    if (id == "warden") return 4.0f;
    if (id == "happy_ghast") return m.growth < 0 ? 1.0f : 4.0f;
    if (id == "bat") return 0.1f;
    if (id == "cow" || id == "mooshroom" || id == "wolf" || id == "bee" || id == "allay" || id == "squid" || id == "glow_squid") return 0.4f;
    if (m.size > 0) return 0.4f * static_cast<float>(m.size);
    return horseFamily(m.species->id) ? 0.8f : 1.0f;
}

// Mob.getAmbientSoundInterval: the ticks of silence after each idle sound.
int quietTicks(const Mob& m) {
    const std::string_view id = m.species->id;
    if (horseFamily(m.species->id)) return 400;
    if (id == "ocelot") return 900;
    if (id == "turtle") return 200;
    if (id == "guardian" || id == "elder_guardian") return 160;
    return m.species->kind == MobKind::Passive || id == "iron_golem" || id == "snow_golem" || id == "copper_golem" || id == "shulker" || id == "hoglin" ? 120 : 80;
}

// The kinds whose steps are their own; the others' are the block's they walk on (Entity.playStepSound), and a few make none.
enum class Step { Own, Block, None };
Step stepOf(const Mob& m) {
    static constexpr std::string_view kOwn[] = {"armadillo", "camel", "camel_husk", "chicken", "cow", "mooshroom", "pig", "wolf", "copper_golem", "creaking", "endermite", "frog", "goat", "hoglin", "iron_golem",
                                                "llama", "trader_llama", "panda", "parrot", "piglin", "piglin_brute", "polar_bear", "ravager", "sheep", "silverfish", "bogged", "parched", "skeleton",
                                                "stray", "wither_skeleton", "sniffer", "spider", "cave_spider", "warden", "zoglin", "zombie", "husk", "drowned", "frostbite", "zombie_villager",
                                                "strider", "zombified_piglin", "turtle", "horse", "donkey", "mule", "skeleton_horse", "zombie_horse"};
    static constexpr std::string_view kNone[] = {"allay", "bee", "happy_ghast", "nautilus", "zombie_nautilus", "cod", "salmon", "pufferfish", "tropical_fish", "tadpole"};
    const std::string_view id = m.species->id;
    if (std::find(std::begin(kOwn), std::end(kOwn), id) != std::end(kOwn)) return Step::Own;
    if ((m.species->traits & (kMobCart | kMobBoat | kMobCushion | kMobStand | kMobCrystal)) != 0 || std::find(std::begin(kNone), std::end(kNone), id) != std::end(kNone)) return Step::None;
    return id == "sulfur_cube" && !m.body.isEmpty() ? Step::None : Step::Block;
}
bool isFish(std::string_view item) { return item == "cod" || item == "salmon" || item == "cooked_cod" || item == "cooked_salmon" || item == "tropical_fish" || item == "pufferfish"; }
bool isFishBucket(std::string_view item) { return item == "cod_bucket" || item == "salmon_bucket" || item == "pufferfish_bucket" || item == "tropical_fish_bucket"; }

// Every kind with its size (mob_sizes.inc; what is not in there has its picture's).
PushKind pushKindOf(const MobSpecies& s);
std::vector<MobSpecies> sized(std::vector<MobSpecies> kinds) {
    struct Row {
        std::string_view id;
        MobSize grown, young;
    };
    static constexpr Row kSizes[] = {
#include "mob_sizes.inc"
    };
    for (MobSpecies& s : kinds) {
        const Row* row = std::find_if(std::begin(kSizes), std::end(kSizes), [&](const Row& r) { return r.id == s.id; });
        if (row != std::end(kSizes)) {
            s.grown = row->grown, s.young = row->young;
        } else {
            s.grown = {0.6f, 1.8f, 0.0f};
            (void)MobRenderer::sizeOf(s.id, s.grown.width, s.grown.height);
            s.grown.eye = s.grown.height * 0.85f;
        }
        s.push = pushKindOf(s);
    }
    return kinds;
}

// The mobs Falcon knows. Health, speed, damage, follow range and drops are the game's.
const std::vector<MobSpecies>& makeSpecies() {
    static const std::vector<MobSpecies> table = sized({
        {"pig", MobKind::Passive, 10.0f, 0.25f, 0.0f, 16.0f, 0, 1, {{{"porkchop", 1, 3, 1.0f}}}},
        {"cow", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"beef", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"sheep", MobKind::Passive, 8.0f, 0.23f, 0.0f, 16.0f, 0, 1, {{{"mutton", 1, 2, 1.0f}, {"white_wool", 1, 1, 1.0f}}}},
        {"chicken", MobKind::Passive, 4.0f, 0.25f, 0.0f, 16.0f, kMobNoFallDamage | kMobLaysEggs | kMobSlowFall, 1, {{{"chicken", 1, 1, 1.0f}, {"feather", 0, 2, 1.0f}}}},
        {"zombie", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"iron_ingot", 1, 1, 0.025f}}}},
        {"husk", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, 0, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"iron_ingot", 1, 1, 0.025f}}}},
        {"skeleton", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"creeper", MobKind::Hostile, 20.0f, 0.25f, 0.0f, 16.0f, kMobCreeper, 5, {{{"gunpowder", 0, 2, 1.0f}}}},
        {"spider", MobKind::Hostile, 16.0f, 0.3f, 2.0f, 16.0f, kMobNeutralInDaylight | kMobLeaps | kMobClimbs, 5, {{{"string", 0, 2, 1.0f}, {"spider_eye", 1, 1, 0.33f}}}},
        {"enderman", MobKind::Neutral, 40.0f, 0.3f, 7.0f, 64.0f, kMobTeleports | kMobAngryWhenLookedAt | kMobHurtByWater, 5, {{{"ender_pearl", 0, 1, 1.0f}}}},
        {"zombified_piglin", MobKind::Neutral, 20.0f, 0.23f, 5.0f, 35.0f, kMobAngryWhenHurt | kMobFireImmune, 5, {{{"rotten_flesh", 0, 1, 1.0f}, {"gold_nugget", 0, 1, 1.0f}}}},
        {"blaze", MobKind::Hostile, 20.0f, 0.23f, 6.0f, 48.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 10, {{{"blaze_rod", 0, 1, 1.0f}}}},
        {"ender_dragon", MobKind::Hostile, 200.0f, 0.4f, 10.0f, 150.0f, kMobFlies | kMobFireImmune | kMobNoFallDamage | kMobDragon, 12000, {{{"dragon_egg", 0, 0, 1.0f}}}},
        {"end_crystal", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCrystal | kMobFireImmune | kMobNoFallDamage, 0, {{}}},
        {"ghast", MobKind::Hostile, 10.0f, 0.1f, 0.0f, 100.0f, kMobFlies | kMobFireballs | kMobFireImmune | kMobNoFallDamage, 5, {{{"ghast_tear", 0, 1, 1.0f}, {"gunpowder", 0, 2, 1.0f}}}},
        // More of the game's mobs on the behaviours above (2026-11-26; the biome spawn tables bring them in). ponytail: no swimming for the
        // drowned, no slowness arrows for strays or poison for cave spiders and bogged, no wither effect, no taming, riding or carrying.
        {"drowned", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"copper_ingot", 1, 1, 0.11f}}}},
        {"frostbite", MobKind::Hostile, 24.0f, 0.21f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}, {"ice_ball", 0, 3, 1.0f}}}},
        {"zombie_villager", MobKind::Hostile, 20.0f, 0.23f, 3.0f, 35.0f, kMobBurnsInDaylight, 5, {{{"rotten_flesh", 0, 2, 1.0f}}}},
        {"stray", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"bogged", MobKind::Hostile, 16.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        // The parched is a skeleton (AbstractSkeleton), not a husk: its arrows bring weakness. Its drops are the skeleton's too.
        {"parched", MobKind::Hostile, 20.0f, 0.25f, 2.0f, 16.0f, kMobBurnsInDaylight | kMobArcher, 5, {{{"arrow", 0, 2, 1.0f}, {"bone", 0, 2, 1.0f}}}},
        {"wither_skeleton", MobKind::Hostile, 20.0f, 0.25f, 8.0f, 16.0f, kMobFireImmune, 5, {{{"coal", 0, 1, 0.33f}, {"bone", 0, 2, 1.0f}, {"wither_skeleton_skull", 1, 1, 0.025f}}}},
        {"cave_spider", MobKind::Hostile, 12.0f, 0.3f, 2.0f, 16.0f, kMobNeutralInDaylight | kMobLeaps | kMobClimbs, 5, {{{"string", 0, 2, 1.0f}, {"spider_eye", 1, 1, 0.33f}}}},
        {"silverfish", MobKind::Hostile, 8.0f, 0.25f, 1.0f, 16.0f, 0, 5, {{}}},
        {"endermite", MobKind::Hostile, 8.0f, 0.25f, 2.0f, 16.0f, 0, 3, {{}}},
        {"hoglin", MobKind::Hostile, 40.0f, 0.3f, 6.0f, 16.0f, 0, 5, {{{"porkchop", 2, 4, 1.0f}, {"leather", 0, 1, 1.0f}}}},
        {"polar_bear", MobKind::Neutral, 30.0f, 0.25f, 6.0f, 20.0f, kMobAngryWhenHurt, 1, {{{"cod", 0, 2, 0.75f}, {"salmon", 0, 2, 0.25f}}}},
        {"wolf", MobKind::Neutral, 8.0f, 0.3f, 4.0f, 16.0f, kMobAngryWhenHurt | kMobLeaps, 1, {{}}},
        {"rabbit", MobKind::Passive, 3.0f, 0.3f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{{"rabbit_hide", 0, 1, 1.0f}, {"rabbit", 0, 1, 1.0f}, {"rabbit_foot", 1, 1, 0.1f}}}},
        {"mooshroom", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"beef", 1, 3, 1.0f}, {"leather", 0, 2, 1.0f}}}},
        {"goat", MobKind::Passive, 10.0f, 0.2f, 0.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"horse", MobKind::Passive, 22.0f, 0.225f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"donkey", MobKind::Passive, 22.0f, 0.175f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"mule", MobKind::Passive, 22.0f, 0.175f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},  // (born of a horse and a donkey; none spawn)
        {"llama", MobKind::Passive, 22.0f, 0.175f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},
        {"trader_llama", MobKind::Passive, 22.0f, 0.175f, 0.0f, 16.0f, 0, 1, {{{"leather", 0, 2, 1.0f}}}},  // (a wandering trader's: see llama())
        {"fox", MobKind::Passive, 10.0f, 0.3f, 2.0f, 16.0f, 0, 1, {{}}},
        {"cat", MobKind::Passive, 10.0f, 0.3f, 3.0f, 16.0f, kMobNoFallDamage, 1, {{{"string", 0, 2, 1.0f}}}},
        {"ocelot", MobKind::Passive, 10.0f, 0.3f, 3.0f, 16.0f, kMobNoFallDamage, 1, {{}}},
        {"panda", MobKind::Passive, 20.0f, 0.15f, 6.0f, 16.0f, 0, 1, {{{"bamboo", 0, 2, 1.0f}}}},
        {"turtle", MobKind::Passive, 30.0f, 0.25f, 0.0f, 16.0f, 0, 1, {{{"seagrass", 0, 2, 1.0f}}}},
        // (its life: MobBrain::villager, with schedules, beds, bells, job sites, gossip, breeding, fleeing, farming and food sharing)
        // (its speed attribute is 0.5, but it strolls at about half of it, and Falcon's wander goal walks at the full speed)
        {"villager", MobKind::Passive, 20.0f, 0.25f, 0.0f, 48.0f, 0, 0, {{}}},
        // Golems (MobBrain::ironGolem / snowGolem): built from blocks (GameSession::checkGolemBuilt), an iron one also called by villagers
        // under attack (MobBrain::callGolem); they never despawn.
        {"iron_golem", MobKind::Neutral, 100.0f, 0.25f, 15.0f, 16.0f, kMobNoFallDamage, 0, {{{"iron_ingot", 3, 5, 1.0f}, {"poppy", 0, 2, 1.0f}}}},
        {"snow_golem", MobKind::Neutral, 4.0f, 0.2f, 0.0f, 16.0f, kMobHurtByWater, 0, {{{"snowball", 0, 15, 1.0f}}}},
        // Copper golem: a passive stroller that carries items between chests (copperGolem; see there); it weathers and at last turns into a statue
        // (tickMob). ponytail: no head spin, no eye layer, the unaffected one's sounds at every stage, no buttons (Horizon has none), no drops; health 10 and speed 0.2 are vanilla's from memory.
        {"copper_golem", MobKind::Passive, 12.0f, 0.2f, 0.0f, 16.0f, 0, 0, {{}}},
        // Slime / MagmaCube: health and size are set by its size (Mobs::setSlimeSize); a magma cube is fire-proof, hops higher, and hurts
        // at every size. ponytail: drops by size (slime balls from the smallest, magma cream from the bigger) are Falcon's simple table.
        {"slime", MobKind::Hostile, 1.0f, 0.3f, 0.0f, 16.0f, kMobSlime, 1, {{{"slime_ball", 0, 2, 1.0f}}}},
        {"magma_cube", MobKind::Hostile, 1.0f, 0.3f, 0.0f, 16.0f, kMobSlime | kMobFireImmune | kMobNoFallDamage, 1, {{{"magma_cream", 1, 1, 1.0f / 6.0f}}}},
        // Sulfur cube (SulfurCube): hops like a slime but never hurts (SulfurCube.canDealDamage), and is tempted toward a player holding
        // a slime ball (SulfurCubeTemptGoal). Its vanilla loot table has no pools, so it drops nothing. It swallows, fuses (TNT), buckets and
        // splits into babies (see sulfurCube). ponytail: no archetype physics, no block drawn inside, no sulfur-cave spawns; xp is always 1 (Horizon: 1 or 2, none as a baby).
        {"sulfur_cube", MobKind::Passive, 4.0f, 0.3f, 0.0f, 16.0f, kMobSlime, 1, {{}}},
        {"evoker_fangs", MobKind::Passive, 1.0f, 0.0f, 6.0f, 0.0f, kMobFangs | kMobNoFallDamage, 0, {{}}},
        {"wandering_trader", MobKind::Passive, 20.0f, 0.25f, 0.0f, 48.0f, 0, 0, {{}}},  // (invisible at night: MobBrain::traderDrinks)
        // Illagers and the Nether's piglins on the melee and archer brains (their weapons from Mobs::equip; one holding a crossbow shoots).
        // Piglins leave a player in golden armour be, barter for gold (MobBrain::piglin), and turn into zombified piglins out of the Nether
        // (hoglins into zoglins, which go for every mob but zoglins and creepers).
        {"pillager", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 32.0f, 0, 5, {{}}},
        {"vindicator", MobKind::Hostile, 24.0f, 0.35f, 5.0f, 12.0f, 0, 5, {{{"emerald", 0, 1, 1.0f}}}},
        {"piglin", MobKind::Hostile, 16.0f, 0.35f, 5.0f, 16.0f, kMobFireImmune, 5, {{}}},
        {"piglin_brute", MobKind::Hostile, 50.0f, 0.35f, 7.0f, 16.0f, kMobFireImmune, 20, {{}}},
        // Witch: throws splash potions (Witch.performRangedAttack's choice). ponytail: it drinks none of its own; drops are four of the
        // seven loot items at a flat chance.
        {"witch", MobKind::Hostile, 26.0f, 0.25f, 0.0f, 16.0f, kMobPotions, 5,
         {{{"glowstone_dust", 0, 2, 0.3f}, {"redstone", 0, 2, 0.3f}, {"gunpowder", 0, 2, 0.3f}, {"sugar", 0, 2, 0.3f}}}},
        // Phantom (size 0): circles high up and swoops at the player (MobBrain::phantom); undead, burns by day.
        {"phantom", MobKind::Hostile, 20.0f, 0.5f, 6.0f, 64.0f, kMobFlies | kMobBurnsInDaylight | kMobNoFallDamage, 5, {{{"phantom_membrane", 0, 1, 1.0f}}}},
        // A minecart (AbstractMinecart): a "mob" with no brain that runs on rails; four punches break it into its item.
        {"minecart", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobCart | kMobNoFallDamage, 0, {{{"minecart", 1, 1, 1.0f}}}},
        // The carts that carry something (MinecartChest, MinecartHopper: cartItems; MinecartTNT: cartFuse); each breaks into its own item.
        {"chest_minecart", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobCart | kMobNoFallDamage, 0, {{{"chest_minecart", 1, 1, 1.0f}}}},
        {"hopper_minecart", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobCart | kMobNoFallDamage, 0, {{{"hopper_minecart", 1, 1, 1.0f}}}},
        {"furnace_minecart", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobCart | kMobNoFallDamage, 0, {{{"furnace_minecart", 1, 1, 1.0f}}}},
        // An armor stand (ArmorStand): no brain; it falls like a body (tickMob); its armour is dropped by hitStand (its item and gear, not a loot table).
        {"armor_stand", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobStand, 0, {{}}},
        {"tnt_minecart", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobCart | kMobNoFallDamage, 0, {{{"tnt_minecart", 1, 1, 1.0f}}}},
        // Boats and rafts (AbstractBoat): brainless, they float (BoatBody); a punch or two breaks one into its item. ponytail: the chest
        // boats keep no chest.
        {"oak_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"oak_boat", 1, 1, 1.0f}}}},
        {"oak_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"oak_chest_boat", 1, 1, 1.0f}}}},
        {"spruce_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"spruce_boat", 1, 1, 1.0f}}}},
        {"spruce_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"spruce_chest_boat", 1, 1, 1.0f}}}},
        {"birch_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"birch_boat", 1, 1, 1.0f}}}},
        {"birch_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"birch_chest_boat", 1, 1, 1.0f}}}},
        {"jungle_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"jungle_boat", 1, 1, 1.0f}}}},
        {"jungle_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"jungle_chest_boat", 1, 1, 1.0f}}}},
        {"acacia_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"acacia_boat", 1, 1, 1.0f}}}},
        {"acacia_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"acacia_chest_boat", 1, 1, 1.0f}}}},
        {"dark_oak_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"dark_oak_boat", 1, 1, 1.0f}}}},
        {"dark_oak_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"dark_oak_chest_boat", 1, 1, 1.0f}}}},
        {"mangrove_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"mangrove_boat", 1, 1, 1.0f}}}},
        {"mangrove_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"mangrove_chest_boat", 1, 1, 1.0f}}}},
        {"cherry_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"cherry_boat", 1, 1, 1.0f}}}},
        {"cherry_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"cherry_chest_boat", 1, 1, 1.0f}}}},
        {"pale_oak_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"pale_oak_boat", 1, 1, 1.0f}}}},
        {"pale_oak_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"pale_oak_chest_boat", 1, 1, 1.0f}}}},
        {"poplar_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"poplar_boat", 1, 1, 1.0f}}}},
        {"poplar_chest_boat", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"poplar_chest_boat", 1, 1, 1.0f}}}},
        {"bamboo_raft", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"bamboo_raft", 1, 1, 1.0f}}}},
        {"bamboo_chest_raft", MobKind::Passive, 4.0f, 0.0f, 0.0f, 0.0f, kMobBoat | kMobNoFallDamage, 0, {{{"bamboo_chest_raft", 1, 1, 1.0f}}}},
        // More of the game's mobs (2026-11-26): guardians (MobBrain::guardian), the evoker and its vexes, the shulker, the ravager, the
        // strider and the camel (ridden through Mobs::tickRidden).
        {"guardian", MobKind::Hostile, 30.0f, 0.5f, 6.0f, 16.0f, kMobSwims | kMobNoFallDamage, 10, {{{"prismarine_shard", 0, 2, 1.0f}, {"cod", 0, 1, 0.4f}, {"prismarine_crystals", 0, 1, 0.33f}}}},
        {"elder_guardian", MobKind::Hostile, 80.0f, 0.3f, 8.0f, 16.0f, kMobSwims | kMobNoFallDamage, 10, {{{"prismarine_shard", 0, 2, 1.0f}, {"wet_sponge", 1, 1, 1.0f}, {"cod", 0, 1, 0.5f}}}},
        {"evoker", MobKind::Hostile, 24.0f, 0.5f, 0.0f, 12.0f, 0, 10, {{{"totem_of_undying", 1, 1, 1.0f}, {"emerald", 0, 1, 1.0f}}}},
        {"vex", MobKind::Hostile, 14.0f, 0.3f, 4.0f, 16.0f, kMobFlies | kMobNoClip | kMobNoFallDamage, 3, {{}}},
        {"shulker", MobKind::Hostile, 30.0f, 0.0f, 0.0f, 16.0f, kMobNoFallDamage, 5, {{{"shulker_shell", 0, 1, 0.5f}}}},
        {"ravager", MobKind::Hostile, 100.0f, 0.3f, 12.0f, 32.0f, 0, 20, {{{"saddle", 1, 1, 1.0f}}}},
        {"strider", MobKind::Passive, 20.0f, 0.175f, 0.0f, 16.0f, kMobFireImmune | kMobLavaWalker, 1, {{{"string", 2, 5, 1.0f}}}},
        {"camel", MobKind::Passive, 32.0f, 0.09f, 0.0f, 16.0f, 0, 1, {{}}},
        // The camel husk: a hostile camel (CamelHusk extends Camel, so the camel's numbers). ponytail: no melee attack, so it only rides and dashes.
        {"camel_husk", MobKind::Hostile, 32.0f, 0.09f, 0.0f, 16.0f, 0, 5, {{}}},
        // The Wither (WitherBoss): MobBrain::wither; built from soul sand and skulls (GameSession::checkWitherBuilt).
        {"wither", MobKind::Hostile, 300.0f, 0.6f, 0.0f, 64.0f, kMobFlies | kMobFireImmune | kMobNoFallDamage, 50, {{{"nether_star", 1, 1, 1.0f}}}},
        // The Warden: MobBrain::warden; summoned by sculk shriekers (GameSession::shriek).
        {"warden", MobKind::Hostile, 500.0f, 0.3f, 30.0f, 24.0f, kMobNoFallDamage, 5, {{{"sculk_catalyst", 1, 1, 1.0f}}}},
        // The Breeze (its Brain, simplified): hops about and fires wind charges; arrows turn away from it.
        {"breeze", MobKind::Hostile, 30.0f, 0.63f, 0.0f, 24.0f, kMobNoFallDamage, 10, {{{"breeze_rod", 1, 2, 1.0f}}}},
        // Cushions (Cushion, a BlockAttachedEntity): one for each dye.
        {"white_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"orange_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"magenta_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"light_blue_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"yellow_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"lime_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"pink_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"gray_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"light_gray_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"cyan_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"purple_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"blue_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"brown_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"green_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"red_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        {"black_cushion", MobKind::Passive, 1.0f, 0.0f, 0.0f, 0.0f, kMobCushion | kMobNoFallDamage, 0, {{}}},
        // The Creaking: MobBrain::creaking; made by a creaking heart (GameSession::tickCreakingHearts), its anchor the heart.
        {"creaking", MobKind::Hostile, 1.0f, 0.4f, 3.0f, 32.0f, kMobNoFallDamage, 0, {{}}},
        // The Allay (AllayAi, simplified): given an item, it fetches what lies about of that kind to the player.
        {"allay", MobKind::Passive, 20.0f, 0.1f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 0, {{}}},
        // The Illusioner: a bow, blindness and mirror images; only summoned, as in the game.
        {"illusioner", MobKind::Hostile, 32.0f, 0.5f, 0.0f, 18.0f, kMobArcher, 5, {{}}},
        {"zoglin", MobKind::Hostile, 40.0f, 0.3f, 6.0f, 16.0f, kMobFireImmune, 5, {{{"rotten_flesh", 1, 3, 1.0f}}}},
        // Water mobs (MobBrain::swimmer): they swim about at random and flop on land. ponytail: no air supply (a fish on land does not
        // die), no schooling, no puffing up, no dolphin's grace or treasure, no squid ink cloud.
        {"cod", MobKind::Passive, 3.0f, 0.7f, 0.0f, 16.0f, kMobSwims, 1, {{{"cod", 1, 1, 1.0f}, {"bone_meal", 1, 1, 0.05f}}}},
        {"salmon", MobKind::Passive, 3.0f, 0.7f, 0.0f, 16.0f, kMobSwims, 1, {{{"salmon", 1, 1, 1.0f}, {"bone_meal", 1, 1, 0.05f}}}},
        {"pufferfish", MobKind::Passive, 3.0f, 0.7f, 0.0f, 16.0f, kMobSwims, 1, {{{"pufferfish", 1, 1, 1.0f}, {"bone_meal", 1, 1, 0.05f}}}},
        {"tropical_fish", MobKind::Passive, 3.0f, 0.7f, 0.0f, 16.0f, kMobSwims, 1, {{{"tropical_fish", 1, 1, 1.0f}, {"bone_meal", 1, 1, 0.05f}}}},
        {"squid", MobKind::Passive, 10.0f, 0.7f, 0.0f, 16.0f, kMobSwims, 1, {{{"ink_sac", 1, 3, 1.0f}}}},
        {"glow_squid", MobKind::Passive, 10.0f, 0.7f, 0.0f, 16.0f, kMobSwims, 1, {{{"glow_ink_sac", 1, 3, 1.0f}}}},
        {"dolphin", MobKind::Passive, 10.0f, 1.2f, 3.0f, 16.0f, kMobSwims, 1, {{{"cod", 0, 1, 1.0f}}}},
        // Nautilus and zombie nautilus (MobBrain::nautilus): they swim, charge what hurts them, are tamed with pufferfish and ridden. The
        // zombie one comes under a drowned with a trident (Mobs::equip).
        {"nautilus", MobKind::Passive, 15.0f, 1.0f, 3.0f, 16.0f, kMobSwims, 1, {{{"nautilus_shell", 1, 1, 0.05f}}}},
        {"zombie_nautilus", MobKind::Passive, 15.0f, 1.1f, 3.0f, 16.0f, kMobSwims, 1, {{{"rotten_flesh", 0, 3, 1.0f}}}},
        {"tadpole", MobKind::Passive, 6.0f, 1.0f, 0.0f, 16.0f, kMobSwims, 0, {{}}},
        {"axolotl", MobKind::Passive, 14.0f, 1.0f, 2.0f, 16.0f, kMobSwims, 1, {{}}},  // (swims in water, walks on land)
        // Animals on the passive brain. ponytail: no skeleton horse trap.
        {"frog", MobKind::Passive, 10.0f, 0.25f, 0.0f, 16.0f, 0, 1, {{}}},  // (movement_speed 1.0, but a frog hops slowly: walked at a pig's pace)
        {"armadillo", MobKind::Passive, 12.0f, 0.14f, 0.0f, 16.0f, 0, 1, {{}}},
        {"sniffer", MobKind::Passive, 14.0f, 0.1f, 0.0f, 16.0f, 0, 1, {{}}},
        {"zombie_horse", MobKind::Passive, 25.0f, 0.225f, 0.0f, 16.0f, 0, 1, {{{"rotten_flesh", 0, 2, 1.0f}}}},
        {"skeleton_horse", MobKind::Passive, 15.0f, 0.2f, 0.0f, 16.0f, 0, 1, {{{"bone", 0, 2, 1.0f}}}},
        {"happy_ghast", MobKind::Passive, 20.0f, 0.05f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1, {{}}},
        {"parrot", MobKind::Passive, 6.0f, 0.2f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 1, {{{"feather", 1, 2, 1.0f}}}},
        {"bee", MobKind::Passive, 10.0f, 0.3f, 2.0f, 48.0f, kMobFlies | kMobNoFallDamage, 1, {{}}},
        // Ambient: a bat (AmbientCreature, 6 health, no drops). ponytail: no takeoff sound, no look-around while it hangs.
        {"bat", MobKind::Passive, 6.0f, 0.1f, 0.0f, 16.0f, kMobFlies | kMobNoFallDamage, 0, {{}}},
    });
    return table;
}

float scaleForDifficulty(float damage, int difficulty) {  // LivingEntity.hurtServer: what a mob's hit does on each difficulty
    if (difficulty <= 0) return 0.0f;
    if (difficulty == 1) return std::min(damage / 2.0f + 1.0f, damage);
    if (difficulty == 3) return damage * 3.0f / 2.0f;
    return damage;
}

float wrapDegrees(float d) {
    d = std::fmod(d, 360.0f);
    if (d >= 180.0f) d -= 360.0f;
    if (d < -180.0f) d += 360.0f;
    return d;
}

float yawTo(double dx, double dz) { return static_cast<float>(std::atan2(-dx, dz)) * kDegrees; }  // 0 faces south (+z), 90 west

bool isDay(long long dayTime) {  // timeline gameplay/monsters_burn: from 23460 round to 12542
    const long long t = ((dayTime % 24000) + 24000) % 24000;
    return t >= 23460 || t < 12542;
}

bool lineClear(const Level& level, double x0, double y0, double z0, double x1, double y1, double z1) {
    const double dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
    const int steps = std::max(1, static_cast<int>(length / 0.4));
    for (int i = 1; i < steps; ++i) {
        const double t = static_cast<double>(i) / steps;
        if (mobBlocks(level.block(fl(x0 + dx * t), fl(y0 + dy * t), fl(z0 + dz * t)))) return false;
    }
    return true;
}

// Entity.move with a step up of 0.6 (maxUpStep): the way it can go, and where it ended.
void moveBody(const Level& level, Mob& m, double dx, double dy, double dz, bool step, const std::vector<Aabb>* solids = nullptr) {
    const Aabb box = m.box();
    std::array<double, 3> actual = collideAabb(level, box, dx, dy, dz, solids);
    // (Entity.move: a difference under 1.0E-5 is no collision, Mth.equal. A leftover sideways speed of a billionth, which the collision routine rounds away on the ground, was one before,
    // and a mob walking in a straight line hopped over nothing every few steps.)
    const bool hitX = std::abs(dx - actual[0]) > 1.0e-5, hitZ = std::abs(dz - actual[2]) > 1.0e-5;
    const bool groundedAfter = m.onGround || (dy < 0.0 && std::abs(dy - actual[1]) > 1.0e-9);
    if (step && groundedAfter && (hitX || hitZ)) {
        const double up = collideAabb(level, box, 0.0, static_cast<double>(m.stepHeight), 0.0, solids)[1];
        if (up > 0.0) {
            const auto over = collideAabb(level, box.moved(0.0, up, 0.0), dx, 0.0, dz, solids);
            if (over[0] * over[0] + over[2] * over[2] > actual[0] * actual[0] + actual[2] * actual[2]) {
                const auto down = collideAabb(level, box.moved(over[0], up, over[2]), 0.0, -up, 0.0, solids);
                actual = {over[0], up + down[1], over[2]};
            }
        }
    }
    if (actual[1] < 0.0 && walksOnSnow(m.species->id)) {  // PowderSnowBlock.getCollisionShape: a full block to those that walk on it, from above
        const int top = fl(m.y + 1.0e-6);
        static const auto snow = blockRegistry().find("powder_snow");
        if (snow && level.block(fl(m.x), top - 1, fl(m.z)) == *snow) actual[1] = std::max(actual[1], std::min(0.0, top - m.y));
    }
    m.x += actual[0];
    m.y += actual[1];
    m.z += actual[2];
    m.horizontalCollision = hitX || hitZ;
    const bool hitY = std::abs(dy - actual[1]) > 1.0e-9;
    m.onGround = hitY && dy < 0.0;
    if (hitX) m.vx = 0.0;
    if (hitZ) m.vz = 0.0;
    if (hitY) m.vy = 0.0;
    // Falling: the distance adds up in the air and is settled on landing.
    if (m.onGround) {
        // (settled by the caller, which knows the species)
    } else if (actual[1] < 0.0) {
        m.fallDistance -= actual[1];
    }
}

}  // namespace

static bool temptedStrider(const Mob& m, const MobTick& in);
static double wornValue(const Mob& m, Attribute a, double base);
namespace {
float maxHealthOf(const Mob& m);
}

// The game's own sulfur_cube_archetype registry, for when its data is not there. (Read otherwise: MobsHost::cubeKinds.)
static std::vector<CubeKind> builtInCubeKinds() {
    struct Row {
        const char* tag;
        float resistance, bounce, friction, drag;
        bool floats;
        float across, up, quiet, least;
    };
    static constexpr Row kRows[] = {
        {"bouncy", -2.0f, 0.9f, -0.7f, -0.99f, true, 0.4125f, 0.105f, 0.7f, 0.3f},       {"cold", 0.5f, 0.1f, -0.95f, -0.99f, false, 0.6625f, 0.09f, 1.0f, 0.05f},
        {"explosive", -1.0f, 0.5f, -0.7f, -0.7f, true, 0.4125f, 0.09f, 0.7f, 0.1f},      {"fast_flat", -1.0f, 0.5f, -0.8f, -0.99f, false, 0.9125f, 0.09f, 0.9f, 0.03f},
        {"fast_sliding", 0.5f, 0.1f, -0.95f, -0.99f, false, 0.6625f, 0.09f, 1.0f, 0.05f}, {"high_resistance", 0.7f, 0.2f, 0.0f, -0.99f, false, 0.4125f, 0.09f, 0.7f, 0.03f},
        {"hot", -1.0f, 0.5f, -0.7f, -0.9f, true, 0.4125f, 0.09f, 0.7f, 0.2f},            {"light", -1.0f, 1.0f, -0.7f, 0.8f, true, 0.4125f, 0.18f, 0.7f, 0.2f},
        {"regular", -1.0f, 0.5f, -0.7f, -0.9f, true, 0.4125f, 0.09f, 0.5f, 0.2f},        {"slow_bouncy", 0.4f, 0.6f, -0.7f, -0.95f, false, 0.4125f, 0.24f, 0.5f, 0.05f},
        {"slow_flat", 0.5f, 0.4f, -0.6f, -0.9f, false, 0.4125f, 0.105f, 0.9f, 0.03f},    {"slow_sliding", 0.8f, 0.1f, -0.95f, -0.99f, false, 0.4125f, 0.09f, 1.0f, 0.02f},
        {"sticky", -2.0f, 0.0f, 1.0f, -0.99f, false, 0.4125f, 0.09f, 0.5f, 0.05f}};
    std::vector<CubeKind> out;
    for (const Row& r : kRows) {
        const std::string tag = r.tag, sound = "entity.sulfur_cube." + (tag == "cold" ? std::string("fast_sliding") : tag);
        out.push_back({{"#sulfur_cube_archetype/" + tag}, r.resistance, r.bounce, r.friction, r.drag, r.floats, r.across, r.up, r.quiet, r.least, sound + ".hit", sound + ".push",
                       tag == "explosive" ? 3.0f : 0.0f, 120, tag == "hot" ? 1.0f : 0.0f, tag == "cold"});
    }
    return out;
}

const CubeKind* Mobs::cubeKind(const Mob& m) {
    if (m.body.isEmpty() || std::string_view(m.species->id) != "sulfur_cube") return nullptr;
    const std::string& item = m.body.type().name;
    const auto known = cubeKinds_.find(item);
    if (known != cubeKinds_.end()) return known->second;
    if (kinds_.empty() && host_.cubeKinds) kinds_ = host_.cubeKinds();
    if (kinds_.empty()) kinds_ = builtInCubeKinds();
    const CubeKind* kind = nullptr;
    for (const CubeKind& k : kinds_) {
        for (const std::string& i : k.items) {
            if (i.starts_with('#') ? host_.itemInTag && host_.itemInTag(i.substr(1), item) : i == item) kind = &k;
            else if (kind == nullptr && i == "#sulfur_cube_archetype/regular") kind = &k;  // (in no tag: like most blocks)
        }
    }
    return cubeKinds_[item] = kind;
}

// SulfurCube.primeTime: the fuse of an explosive one is lit, short (10 to 29 ticks, as TNT's) by a blast.
bool Mobs::primeCube(Mob& m, bool soon) {
    const CubeKind* kind = cubeKind(m);
    if (kind == nullptr || kind->blast <= 0.0f || m.dead() || m.cartFuse >= 0 || (host_.tntExplodes && !host_.tntExplodes())) return false;
    m.cartFuse = soon ? 10 + randomInt(20) : kind->fuse;
    if (host_.sound) host_.sound("entity.tnt.primed", m.x, m.y, m.z, 1.0f, 1.0f, false);
    return true;
}

// SulfurCube.knockback: a blow of `amount` sends a cube holding a block off, farther by its square root. Where on the cube the hitter looks
// counts: off its middle sends it to the other side, low lifts it and high keeps it down; and so does standing over or under it.
void Mobs::knockCube(Mob& m, const CubeKind& kind, float amount, double fromX, double fromZ, bool byPlayer, int byMob) {
    double dx = m.x - fromX, dz = m.z - fromZ;
    double across = static_cast<double>(kind.across), up = static_cast<double>(kind.up);
    std::optional<std::array<double, 7>> aim;
    if (const Mob* by = byMob != 0 ? find(byMob) : nullptr; by != nullptr) {
        const double yaw = static_cast<double>(by->yaw + by->headYaw) / static_cast<double>(kDegrees), pitch = static_cast<double>(by->headPitch) / static_cast<double>(kDegrees);
        aim = {by->x, by->eyeY(), by->z, -std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch), by->y};
    } else if (byPlayer) {
        aim = aim_;
    }
    if (aim) {
        const auto& [ex, ey, ez, lx, ly, lz, feet] = *aim;
        const double cx = m.x - ex, cz = m.z - ez, flat = std::sqrt(cx * cx + cz * cz);
        const double turn = 1.6 * std::atan2(lx * cz - lz * cx, lx * cx + lz * cz);
        const double tx = dx * std::cos(turn) - dz * std::sin(turn);
        dz = dx * std::sin(turn) + dz * std::cos(turn), dx = tx;
        const auto pitchTo = [&](double y) { return (y - ey) / std::max(1.0e-6, std::sqrt(flat * flat + (y - ey) * (y - ey))); };
        const double top = pitchTo(m.y + static_cast<double>(m.height)), bottom = pitchTo(m.y);
        const double low = std::clamp((top - ly) / std::max(1.0e-6, top - bottom), 0.0, 1.0) - 0.5;  // (-0.5 at its top .. 0.5 at its foot)
        const double h = across * (1.0 - low), v = up * (1.0 + low);
        const double lean = -0.8 * std::atan2(feet - m.y, flat);  // (from over it, down)
        double h2 = h * std::cos(lean) - v * std::sin(lean), v2 = h * std::sin(lean) + v * std::cos(lean);
        if (const double over = std::max(across > 0.0 ? std::abs(h2) / across : 0.0, up > 0.0 ? std::abs(v2) / up : 0.0); over > 1.0) h2 /= over, v2 /= over;
        across = h2, up = v2;
    }
    const double length = std::sqrt(dx * dx + dz * dz), power = std::sqrt(static_cast<double>(std::max(0.0f, amount))) * (1.0 - static_cast<double>(kind.resistance));
    if (length > 1.0e-4) {
        const double out = std::clamp(across * power * 0.4, -128.0, 128.0);
        m.vx += dx / length * out;
        m.vz += dz / length * out;
    }
    m.vy += std::clamp(up * power, -128.0, 128.0) * 1.2;
    if (host_.sound && !kind.hit.empty()) host_.sound(kind.hit, m.x, m.y, m.z, 1.0f, 1.0f, false);
}

// SulfurCube.playerPush: walking into a cube with a block in it sends it rolling, by how fast the player moves; a hot one burns.
void Mobs::rollCubes(const MobTick& in) {
    const double sx = in.player[0] - playerWas_[0], sy = in.player[1] - playerWas_[1], sz = in.player[2] - playerWas_[2];
    playerWas_ = in.player;
    if (!in.playerPushable) return;
    const double speed = std::clamp(std::sqrt(sx * sx + sy * sy + sz * sz) * 2.0 * (in.mount != 0 ? 0.16 : 0.3), 0.0, 0.5);
    for (Mob& m : mobs_) {
        if (m.dead()) continue;
        const CubeKind* kind = cubeKind(m);
        if (kind == nullptr) continue;
        if (m.pushQuiet > 0) --m.pushQuiet;
        const double dx = m.x - in.player[0], dz = m.z - in.player[2], flat = std::sqrt(dx * dx + dz * dz);
        if (flat >= 1.3 || in.player[1] > m.y + static_cast<double>(m.height) || in.player[1] + static_cast<double>(in.playerHeight) <= m.y) continue;
        const double give = std::max(0.0, 1.0 - static_cast<double>(kind->resistance)) * speed, l = std::max(1.0e-6, flat);
        const double px = dx / l * give, py = m.onGround ? 0.3 * give : 0.0, pz = dz / l * give;
        if (px * px + py * py + pz * pz > static_cast<double>(kind->least * kind->least) && m.pushQuiet <= 0) {
            m.pushQuiet = static_cast<int>(kind->quiet * 20.0f);
            if (host_.sound && !kind->push.empty()) host_.sound(kind->push, m.x, m.y, m.z, 1.0f, 1.0f, false);
        }
        m.vx += px, m.vy += py, m.vz += pz;
        if (kind->burns > 0.0f && in.playerTargetable && host_.hurtPlayer) host_.hurtPlayer(kind->burns, m.x, m.z, 0.0f);
    }
}

// A cube with a block in it moves as a loose thing: it slides and flies on by its kind's friction and drag, and comes back off what it hits.
void Mobs::moveCube(Mob& m, const CubeKind& kind, const Level& level) {
    const auto eased = [](double f, float modifier) { return std::clamp(1.0 - (1.0 - f) * (1.0 + static_cast<double>(modifier)), 0.0, 1.0); };  // (LivingEntity.computeModifiedFriction)
    const bool wet = m.inWater || m.inLava;
    const BlockRegistry& blocks = blockRegistry();
    const double grip = m.onGround ? eased(static_cast<double>(blocks.state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction()), kind.friction) : 1.0;
    const double vx = m.vx, vy = m.vy, vz = m.vz;
    moveBody(level, m, vx, vy, vz, false, inWayOf(m, vx, vy, vz));
    if (m.vx == 0.0 && std::abs(vx) > 1.0e-5) m.vx = -vx * static_cast<double>(kind.bounce);
    if (m.vz == 0.0 && std::abs(vz) > 1.0e-5) m.vz = -vz * static_cast<double>(kind.bounce);
    if (m.onGround && vy < -0.08) {  // (Entity.move: the livelier of the two, its own bounce or the block's)
        const double floor = blocks.type(level.block(fl(m.x), fl(m.y - 0.2), fl(m.z))).name == "slime_block" ? 1.0 : 0.0;
        m.vy = -vy * std::max(static_cast<double>(kind.bounce), floor);
    }
    m.fallDistance = 0.0;
    if (wet) {
        m.vx *= m.inWater ? 0.8 : 0.5, m.vz *= m.inWater ? 0.8 : 0.5;
        m.vy = m.inWater ? m.vy * 0.8 - 0.005 : m.vy * 0.5 - 0.02;
        if (kind.floats) {  // SulfurCube.travelInFluid: it bobs with a fifth of itself under
            const auto fluid = [&](int y) { return blocks.state(level.block(fl(m.x), y, fl(m.z))).has(m.inWater ? kStateWater : kStateLava); };
            int top = fl(m.y);
            while (top < fl(m.y) + 3 && fluid(top + 1)) ++top;
            const double deep = (fluid(top) ? top + 8.0 / 9.0 - m.y : 0.0) - static_cast<double>(m.height) * 0.2 + 0.2 * std::sin(static_cast<double>(m.age) * 0.4);
            if (deep > 0.0) m.vy += std::min(1.0, deep) * 0.04;
        }
        return;
    }
    const double air = eased(0.91, kind.drag);
    m.vx *= grip * air;
    m.vz *= grip * air;
    m.vy = (m.vy - 0.08) * air;
}

bool sensitiveToImpaling(std::string_view species) {
    static const char* const kAquatic[] = {"turtle", "axolotl", "guardian", "elder_guardian", "cod", "pufferfish", "salmon", "tropical_fish", "dolphin",
                                           "squid", "glow_squid", "tadpole", "nautilus", "zombie_nautilus"};
    return std::find(std::begin(kAquatic), std::end(kAquatic), species) != std::end(kAquatic);
}


const MobSpecies* mobSpecies(const std::string& id) {
    for (const MobSpecies& s : makeSpecies()) {
        if (id == s.id) return &s;
    }
    return nullptr;
}
const std::vector<MobSpecies>& allMobSpecies() { return makeSpecies(); }

// ---------------------------------------------------------------------------------------------------------------

Mobs::Mobs(MobsHost host, std::uint64_t seed) : host_(std::move(host)), rng_(seed ^ 0x6d6f62734d6f6273ull), worldSeed_(static_cast<std::int64_t>(seed)) {
    mobs_.reserve(96);  // (a Mob* from spawn() stays good while there are fewer: the cap is 70)
}

bool Mobs::slimeChunk(int chunkX, int chunkZ, std::int64_t seed) {
    const auto i32 = [](std::int64_t v) { return static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(v))); };  // (Java int arithmetic)
    const std::int64_t a = i32(i32(static_cast<std::int64_t>(chunkX) * chunkX) * 4987142);
    const std::int64_t b = i32(static_cast<std::int64_t>(chunkX) * 5947611);
    const std::int64_t c = i32(static_cast<std::int64_t>(chunkZ) * chunkZ) * 4392871LL;
    const std::int64_t d = i32(static_cast<std::int64_t>(chunkZ) * 389711);
    const std::int64_t mixed = static_cast<std::int64_t>(static_cast<std::uint64_t>(seed) + static_cast<std::uint64_t>(a) + static_cast<std::uint64_t>(b) + static_cast<std::uint64_t>(c) +
                                                         static_cast<std::uint64_t>(d)) ^ 987234911LL;
    worldgen::LegacyRandomSource r(mixed);
    return r.nextInt(10) == 0;
}

void Mobs::setSlimeSize(Mob& m, int size) {
    size = std::clamp(size, 1, 127);
    m.size = size;
    m.fitSize();
    m.health = static_cast<float>(std::string_view(m.species->id) == "sulfur_cube" ? 4 * size : size * size);  // (a sulfur cube: 4 a size)
}

void Mobs::resize(int id, int size) {
    Mob* m = find(id);
    if (m == nullptr) return;
    if (m->size > 0) setSlimeSize(*m, size);
    else if (std::string_view(m->species->id) == "phantom") setPhantomSize(*m, size - 1);
}

// Phantom.updatePhantomSizeInfo: its box (0.9 x 0.5) and bite grow with its size.
void Mobs::setPhantomSize(Mob& m, int size) {
    m.phantomSize = std::clamp(size, 0, 64);
    m.fitSize();
}

void Mob::fitSize() {
    if (species == nullptr) return;
    const std::string_view id = species->id;
    const auto fit = [this](const MobSize& s, float scale = 1.0f) { width = s.width * scale, height = s.height * scale, eyeHeight = s.eye * scale; };
    if (size > 0) {  // AbstractCubeMob: a slime's and a magma cube's box is 0.52 a size, a sulfur cube's 0.49
        fit(id == "sulfur_cube" ? MobSize{0.49f, 0.49f, 0.175f} : MobSize{0.52f, 0.52f, 0.325f}, static_cast<float>(size));
        return;
    }
    if (growth >= 0) fit(species->grown);
    else if (species->young.width > 0.0f) fit(species->young);
    else fit(species->grown, 0.5f);
    if (id == "phantom") fit(species->grown, 1.0f + 0.15f * static_cast<float>(phantomSize));
    else if (id == "pufferfish") fit(species->grown, puff == 0 ? 0.5f : puff == 1 ? 0.7f : 1.0f);
    else if (camelSits) height -= growth < 0 ? 0.975f : 1.43f, eyeHeight -= growth < 0 ? 0.97f : 1.43f;
    else if (leaping && id == "goat") width *= 0.7f, height *= 0.7f, eyeHeight *= 0.7f;
    else if (sleeping) width = height = eyeHeight = 0.2f;  // (LivingEntity.SLEEPING_DIMENSIONS)
    else if (emerging > 0 || digging > 0) height = 1.0f, eyeHeight = 0.85f;  // (Warden.getDefaultDimensions)
}

// What the table says of a kind at that age.
const MobSize& sizeOf(const Mob& m) { return m.growth < 0 && m.species->young.width > 0.0f ? m.species->young : m.species->grown; }

Aabb Mob::opened(Aabb b, float open) const {
    const double up = 0.5 - std::sin((0.5 + static_cast<double>(open)) * 3.14159265358979) * 0.5;  // (Shulker.getPhysicalPeek)
    switch (attach) {  // (the face it holds on to: it opens the other way)
        case 1: b.minY -= up; break;
        case 2: b.maxZ += up; break;
        case 3: b.minZ -= up; break;
        case 4: b.maxX += up; break;
        case 5: b.minX -= up; break;
        default: b.maxY += up; break;
    }
    return b;
}

Mob* Mobs::spawn(const std::string& type, double x, double y, double z, bool persistent) {
    const MobSpecies* species = mobSpecies(type);
    if (species == nullptr) return nullptr;
    Mob m;
    m.id = nextId_++;
    m.species = species;
    m.fitSize();
    m.x = m.xo = x;
    m.y = m.yo = y;
    m.z = m.zo = z;
    m.yaw = m.yawo = random() * 360.0f - 180.0f;
    if ((species->traits & kMobCart) != 0) m.yaw = m.yawo = 0.0f;
    m.health = species->health;
    m.persistent = persistent;
    m.ambientTimer = -randomInt(80);
    m.uuid = (static_cast<std::uint64_t>(randomInt(1 << 30)) << 32 | static_cast<std::uint64_t>(randomInt(1 << 30)) << 2 | static_cast<std::uint64_t>(randomInt(4))) + 1;
    m.eggTimer = 6000 + randomInt(6000);
    m.flyAngle = random() * 6.28318f;
    equip(m);
    enchantSpawnGear(m);
    if (type == "chest_minecart" || type == "hopper_minecart") m.cartItems = std::make_shared<SimpleContainer>(type == "chest_minecart" ? 27 : 5);
    if (type == "zombie_villager") {  // (ZombieVillager: a random profession of the fifteen, "none" among them)
        static const char* const kJobs[15] = {"", "armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher", "leatherworker", "librarian", "mason", "nitwit", "shepherd", "toolsmith", "weaponsmith"};
        m.profession = kJobs[randomInt(15)];
    }
    mobs_.push_back(std::move(m));
    return &mobs_.back();
}

void Mobs::wakeVillager(Mob& m) {
    if (!m.sleeping) return;
    m.sleeping = false;
    m.wokenAt = tickCount_;
    if (!m.home) return;
    const auto& h = *m.home;
    if (host_.setBedOccupied) (void)host_.setBedOccupied(h[0], h[1], h[2], false);
    m.y = m.yo = h[1] + 0.5625;
}

bool Mobs::wakeVillagerIn(const std::array<int, 3>& bedHead) {
    for (Mob& m : mobs_) {
        if (m.dead() || !m.sleeping || m.home != bedHead) continue;
        wakeVillager(m);
        return true;
    }
    return false;
}

Mob* Mobs::find(int id) {
    for (Mob& m : mobs_) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

int Mobs::count(MobKind kind) const {
    int n = 0;
    for (const Mob& m : mobs_) {
        if (m.species->kind == kind && !m.dead()) ++n;
    }
    return n;
}

int Mobs::remove(const std::function<bool(const Mob&)>& which) {
    const std::size_t before = mobs_.size();
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), which), mobs_.end());
    return static_cast<int>(before - mobs_.size());
}

void Mobs::clear() {
    mobs_.clear();
    shots_.clear();
}

std::vector<int> Mobs::pickAll(const std::array<double, 3>& eye, const std::array<double, 3>& look, double minDistance, double maxDistance) const {
    std::vector<std::pair<double, int>> hits;
    for (const Mob& m : mobs_) {
        if (m.dead() || (m.species->traits & kMobFangs) != 0 || m.inHive > 0 || m.shoulder != 0) continue;
        const Aabb b = m.box();
        constexpr double kMargin = 0.125;  // (AttackRange.hitboxMargin: the box is grown by this for a stab)
        const double lo[3] = {b.minX - kMargin, b.minY - kMargin, b.minZ - kMargin}, hi[3] = {b.maxX + kMargin, b.maxY + kMargin, b.maxZ + kMargin};
        double tNear = minDistance, tFar = maxDistance;
        bool hit = true;
        for (int axis = 0; axis < 3 && hit; ++axis) {
            const std::size_t a = static_cast<std::size_t>(axis);
            if (std::abs(look[a]) < 1.0e-9) {
                if (eye[a] < lo[axis] || eye[a] > hi[axis]) hit = false;
                continue;
            }
            double t0 = (lo[axis] - eye[a]) / look[a], t1 = (hi[axis] - eye[a]) / look[a];
            if (t0 > t1) std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar) hit = false;
        }
        if (hit) hits.emplace_back(tNear, m.id);
    }
    std::sort(hits.begin(), hits.end());
    std::vector<int> ids;
    for (const auto& h : hits) ids.push_back(h.second);
    return ids;
}

int Mobs::pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int found = -1;
    double best = maxDistance;
    for (const Mob& m : mobs_) {
        if (m.dead() || (m.species->traits & kMobFangs) != 0 || m.inHive > 0 || m.shoulder != 0) continue;
        const Aabb b = m.box();
        const double lo[3] = {b.minX, b.minY, b.minZ}, hi[3] = {b.maxX, b.maxY, b.maxZ};
        double tNear = 0.0, tFar = best;
        bool hit = true;
        for (int axis = 0; axis < 3 && hit; ++axis) {
            const std::size_t a = static_cast<std::size_t>(axis);
            if (std::abs(look[a]) < 1.0e-9) {
                if (eye[a] < lo[axis] || eye[a] > hi[axis]) hit = false;
                continue;
            }
            double t0 = (lo[axis] - eye[a]) / look[a], t1 = (hi[axis] - eye[a]) / look[a];
            if (t0 > t1) std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar) hit = false;
        }
        if (hit && tNear < best) {
            best = tNear;
            found = m.id;
        }
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
}

bool Mobs::turnShot(const std::array<double, 3>& eye, const std::array<double, 3>& look, double reach) {
    for (Projectile& p : shots_) {
        const bool ball = p.kind == Projectile::Kind::LargeFireball;
        if ((!ball && p.kind != Projectile::Kind::WindCharge) || p.age >= 10000) continue;
        // the nearest the view comes to its middle, within its size and the pick radius a thing like it has (1 for a fireball, 0.3 for a charge)
        const double size = ball ? 1.0 : 0.3, dx = p.x - eye[0], dy = p.y + size / 2.0 - eye[1], dz = p.z - eye[2];
        const double along = std::clamp(dx * look[0] + dy * look[1] + dz * look[2], 0.0, reach);
        const double ex = dx - look[0] * along, ey = dy - look[1] * along, ez = dz - look[2] * along;
        if (std::max({std::abs(ex), std::abs(ey), std::abs(ez)}) > size / 2.0 + (ball ? 0.5 : 0.15)) continue;
        if (!ball && p.ownerId > 0) p.breezes = true;
        p.ownerId = -1;
        p.leftOwner = false;
        p.vx = look[0], p.vy = look[1], p.vz = look[2];  // (ProjectileDeflection.AIM_DEFLECT)
        return true;
    }
    return false;
}

int Mobs::seatsOf(const Mob& m) {
    if ((m.species->traits & kMobBoat) != 0) return std::string_view(m.species->id).find("chest") != std::string_view::npos ? 1 : 2;
    return camelKind(m.species->id) ? 2 : 1;  // ponytail: a happy ghast's four seats are the player's alone
}

// ---------------------------------------------------------------------------------------------------------------
// Who pushes whom. Every living mob pushes what it touches at the end of its own tick (LivingEntity.pushEntities), so two mobs part twice a
// tick; the player is pushed once by each, on their own machine, and pushes back in a turn of their own.

namespace {

// AbstractHorse and its kin: not pushed with a rider on (AbstractHorse.isPushable).
bool horseKind(std::string_view id) {
    return id == "horse" || id == "donkey" || id == "mule" || id == "llama" || id == "trader_llama" || id == "skeleton_horse" || id == "zombie_horse" || camelKind(id);
}
constexpr std::uint32_t kThings = kMobThings;
bool living(const Mob& m) { return (m.species->traits & kThings) == 0 && std::string_view(m.species->id) != "leash_knot"; }
PushKind pushKindOf(const MobSpecies& s) {
    const std::string_view id = s.id;
    if ((s.traits & (kMobCart | kMobBoat)) != 0) return PushKind::Vehicle;
    if ((s.traits & (kThings | kMobDragon)) != 0 || id == "leash_knot" || id == "bat") return PushKind::Never;
    return id == "parrot" ? PushKind::Parrot : id == "creaking" ? PushKind::Creaking : id == "warden" ? PushKind::Warden : id == "shulker" ? PushKind::Shulker : horseKind(id) ? PushKind::Horse : PushKind::Plain;
}

}  // namespace

Aabb Mobs::playerBox() const {
    const MobTick& in = *now_;
    const double h = static_cast<double>(in.playerWidth) / 2.0;
    return {in.player[0] - h, in.player[1], in.player[2] - h, in.player[0] + h, in.player[1] + static_cast<double>(in.playerHeight), in.player[2] + h};
}

int Mobs::rootOf(const Mob& m) {
    const Mob* at = &m;
    for (int deep = 0; at->vehicle != 0 && deep < 8; ++deep) {
        const Mob* under = find(at->vehicle);
        if (under == nullptr) break;
        at = under;
    }
    return at->id;
}

int Mobs::playerRoot() {
    const Mob* v = now_->mount != 0 ? find(now_->mount) : nullptr;
    return v != nullptr ? rootOf(*v) : -1;
}

bool Mobs::ridden(const Mob& m) const { return m.passenger != 0 || m.passenger2 != 0 || (now_ != nullptr && now_->mount == m.id) || (second_ != nullptr && second_->mount == m.id); }

// Entity.isPushable
bool Mobs::pushable(const Mob& m) const {
    if (m.dead() || m.inHive > 0 || m.shoulder != 0) return false;
    switch (m.species->push) {
        case PushKind::Vehicle: case PushKind::Parrot: return true;
        case PushKind::Never: return false;
        case PushKind::Creaking: return !m.climbing && m.burst != 1;  // (not while it is looked at)
        case PushKind::Warden: return !m.climbing && m.emerging <= 0 && m.digging <= 0;
        case PushKind::Horse: return !m.climbing && !ridden(m);
        default: return !m.climbing;
    }
}

// Entity.push: 0.05 at most a tick each, less the farther apart they are, along the way from one to the other. What is ridden stays.
std::array<double, 2> entityPush(double dx, double dz) {
    const double far = std::max(std::abs(dx), std::abs(dz));
    if (far < 0.01) return {0.0, 0.0};
    const double d = std::sqrt(far), k = std::min(1.0, 1.0 / d) / d * 0.05;
    return {dx * k, dz * k};
}

void Mobs::apart(Mob* self, Mob* by, bool onClient) {
    const MobTick& in = *now_;
    double dx = (by != nullptr ? by->x : in.player[0]) - (self != nullptr ? self->x : in.player[0]);
    double dz = (by != nullptr ? by->z : in.player[2]) - (self != nullptr ? self->z : in.player[2]);
    const std::array<double, 2> push = entityPush(dx, dz);
    dx = push[0], dz = push[1];
    if (dx == 0.0 && dz == 0.0) return;
    const auto go = [&](Mob* m, double px, double pz) {
        if (m == nullptr) {
            if (onClient && in.mount == 0 && !in.playerSleeping && !in.playerClimbing && host_.pushPlayer) host_.pushPlayer(px, pz);
        } else if (!ridden(*m) && m->species->push != PushKind::Shulker && (m == self || pushable(*m))) {
            (m->boat ? m->boat->vx : m->vx) += px;
            (m->boat ? m->boat->vz : m->vz) += pz;
        }
    };
    go(self, -dx, -dz);
    go(by, dx, dz);
}

// AbstractMinecart.push: the cart gets the whole push, even with a rider, and the other a quarter of it. Two carts share their speed, when one
// is ahead of the other (AbstractMinecart.pushOtherMinecart); a furnace cart passes its own on.
void Mobs::cartPushBy(Mob& cart, Mob* by) {
    double dx = (by != nullptr ? by->x : now_->player[0]) - cart.x, dz = (by != nullptr ? by->z : now_->player[2]) - cart.z;
    const double d2 = dx * dx + dz * dz;
    if (d2 < 1.0e-4) return;
    const double d = std::sqrt(d2), ux = dx / d, uz = dz / d, k = std::min(1.0, 1.0 / d) * 0.05;
    dx = ux * k, dz = uz * k;
    if (by == nullptr || (by->species->traits & kMobCart) == 0) {
        cart.vx -= dx, cart.vz -= dz;
        if (by == nullptr) return;
        (by->boat ? by->boat->vx : by->vx) += dx * 0.25;
        (by->boat ? by->boat->vz : by->vz) += dz * 0.25;
        return;
    }
    const double yaw = static_cast<double>(cart.yaw) / static_cast<double>(kDegrees);
    if (std::abs(ux * std::cos(yaw) + uz * std::sin(yaw)) < 0.8) return;
    const bool drives = std::string_view(cart.species->id) == "furnace_minecart", driven = std::string_view(by->species->id) == "furnace_minecart";
    const double ax = cart.vx, az = cart.vz, bx = by->vx, bz = by->vz;
    if (driven && !drives) {
        cart.vx = ax * 0.2 + bx - dx, cart.vz = az * 0.2 + bz - dz;
        by->vx = bx * 0.95, by->vz = bz * 0.95;
    } else if (drives && !driven) {
        by->vx = bx * 0.2 + ax + dx, by->vz = bz * 0.2 + az + dz;
        cart.vx = ax * 0.95, cart.vz = az * 0.95;
    } else {
        const double mx = (ax + bx) / 2.0, mz = (az + bz) / 2.0;
        cart.vx = ax * 0.2 + mx - dx, cart.vz = az * 0.2 + mz - dz;
        by->vx = bx * 0.2 + mx + dx, by->vz = bz * 0.2 + mz + dz;
    }
}

// self.push(by), with what the kinds do of their own.
void Mobs::pushBy(Mob& self, Mob* by, bool onClient) {
    if (rootOf(self) == (by != nullptr ? rootOf(*by) : playerRoot())) return;  // (on the same mount)
    const std::string_view id = self.species->id;
    if (self.species->push == PushKind::Shulker || self.sleeping) return;
    if ((self.species->traits & kMobCart) != 0) return cartPushBy(self, by);
    if ((self.species->traits & kMobBoat) != 0) {  // AbstractBoat.push: not by what stands on it
        const double feet = by != nullptr ? by->y : now_->player[1];
        if (by != nullptr && (by->species->traits & kMobBoat) != 0 ? feet >= self.y + static_cast<double>(self.height) : feet > self.y) return;
    }
    apart(&self, by, onClient);
    if (by != nullptr && self.size > 0 && id != "sulfur_cube" && (self.size > 1 || id == "magma_cube") && std::string_view(by->species->id) == "iron_golem")  // AbstractCubeMob.push
        (void)hurt(by->id, static_cast<float>(self.size + (id == "magma_cube" ? 2 : 0)), self.x, self.z, 0.4f, false, false, self.id);
}

void Mobs::pushFrom(std::size_t at) {
    Mob& m = mobs_[at];
    if ((m.species->traits & kMobStand) != 0 && !m.dead()) {  // ArmorStand.pushEntities: only a plain cart that is right at it
        for (Mob& v : mobs_) {
            const double dx = m.x - v.x, dy = m.y - v.y, dz = m.z - v.z;
            if (dx * dx + dy * dy + dz * dz <= 0.2 && !v.dead() && std::string_view(v.species->id) == "minecart") cartPushBy(v, &m);
        }
        return;
    }
    if (m.deathTime >= 20 || m.inHive > 0 || m.shoulder != 0 || !living(m) || (m.species->traits & kMobDragon) != 0) return;
    const std::string_view id = m.species->id;
    if (id == "bat") return;
    const Spot here = spots_[at];
    const Aabb box = m.box();
    const bool through = (m.species->traits & kMobNoClip) != 0;  // (a vex goes through things: it pushes nobody)
    const CubeKind* cube = m.size > 0 ? cubeKind(m) : nullptr;
    int crowd = 0;
    const auto touch = [&](double x, double y, double z, bool player) {  // Warden.doPush
        if (id != "warden" || m.touchWait > 0 || m.noAi) return;
        m.touchWait = 20;
        if (player && now_->playerTargetable && difficulty_ > 0) m.anger = std::min(150, m.anger + 35);
        m.disturbed = true, m.disturbX = x, m.disturbY = y, m.disturbZ = z;
    };
    for (std::size_t j = 0; j < mobs_.size() && j < spots_.size(); ++j) {
        const Spot& there = spots_[j];
        if (j == at || std::abs(there.x - here.x) > here.half + there.half || std::abs(there.z - here.z) > here.half + there.half) continue;
        Mob& o = mobs_[j];
        if (!box.intersects(o.box()) || !pushable(o) || (host_.mayPush && !host_.mayPush(m.id, o.id))) continue;
        if (o.vehicle == 0) ++crowd;
        if (through) continue;
        touch(o.x, o.y, o.z, false);
        if (id == "iron_golem" && o.species->kind == MobKind::Hostile && (o.species->traits & kMobCreeper) == 0 && randomInt(20) == 0) m.targetMob = o.id;  // IronGolem.doPush
        pushBy(o, &m, false);
        if (cube != nullptr && cube->burns > 0.0f && living(o)) (void)hurt(o.id, cube->burns, m.x, m.z, 0.0f, false, false);  // SulfurCube.doPush: a hot one burns whoever it touches
    }
    if (now_->playerThere && !now_->playerClimbing && box.intersects(playerBox()) && (!host_.mayPush || host_.mayPush(m.id, -1))) {
        if (now_->mount == 0) ++crowd;
        if (!through && id != "parrot") {  // (Parrot.doPush: never the player)
            touch(now_->player[0], now_->player[1], now_->player[2], true);
            if (!now_->playerSleeping && rootOf(m) != playerRoot()) apart(nullptr, &m, true);
        }
    }
    if (maxCramming_ > 0 && crowd > maxCramming_ - 1 && randomInt(4) == 0) (void)hurt(m.id, 6.0f, m.x, m.z, 0.0f, false, true);  // (too many in one place crush each other)
}

void Mobs::pushFromPlayer() {
    playerCrowd_ = 0;
    if (!now_->playerThere) return;
    const Aabb box = playerBox();
    for (Mob& o : mobs_) {
        if (std::abs(o.x - now_->player[0]) > 4.0 || std::abs(o.z - now_->player[2]) > 4.0 || !box.intersects(o.box()) || !pushable(o) || (host_.mayPush && !host_.mayPush(o.id, -1))) continue;
        if (o.vehicle == 0) ++playerCrowd_;
        pushBy(o, nullptr, false);
    }
}

// Whether `r` gets into the boat or cart it touches, while there is room; nothing gets out again before that is broken.
bool Mobs::boards(Mob& v, const Mob& r) const {
    const bool boat = (v.species->traits & kMobBoat) != 0;
    const std::string_view id = r.species->id;
    if (r.vehicle != 0 || r.passenger != 0 || now_->mount == r.id || r.sleeping || !living(r) || id == "wither" || (boat && r.width >= v.width)) return false;
    return !(boat ? id == "creaking" || ((r.species->traits & kMobSwims) != 0 && id != "axolotl") : id == "iron_golem");
}

// AbstractBoat.tick and OldMinecartBehavior.pushAndPickupEntities: a boat nobody paddles and a plain cart rolling along take in the mobs they
// touch while they have seats; the rest is pushed. A cart that stands, or carries goods, minds only other carts.
void Mobs::vehicleMeets(Mob& v) {
    if (v.dead()) return;
    const bool boat = (v.species->traits & kMobBoat) != 0;
    const std::string_view kind = v.species->id;
    const bool rolling = !boat && kind == "minecart" && v.vx * v.vx + v.vz * v.vz >= 0.01;
    Aabb reach = v.box();
    reach.minX -= 0.2, reach.maxX += 0.2, reach.minZ -= 0.2, reach.maxZ += 0.2;
    if (boat) reach.minY += 0.01, reach.maxY -= 0.01;
    for (Mob& o : mobs_) {
        if (o.id == v.id || std::abs(o.x - v.x) > 4.0 || std::abs(o.z - v.z) > 4.0 || o.vehicle == v.id || !reach.intersects(o.box())) continue;
        const bool cart = (o.species->traits & kMobCart) != 0;
        if (!pushable(o) || (!boat && !rolling && !cart)) continue;
        if ((boat || rolling) && host_.mayPush && !host_.mayPush(v.id, o.id)) continue;
        if (boat ? now_->mount != v.id && (v.passenger != 0) + (v.passenger2 != 0) < seatsOf(v) && boards(v, o) : rolling && !ridden(v) && boards(v, o)) (void)seatRider(v, o);
        else if (boat) pushBy(v, &o, false);
        else pushBy(o, &v, false);
    }
    if (!now_->playerThere || now_->mount == v.id || now_->playerClimbing || !(boat || rolling) || !reach.intersects(playerBox())) return;
    if (host_.mayPush && !host_.mayPush(v.id, -1)) return;
    if (boat) pushBy(v, nullptr, true);
    else apart(&v, nullptr, false);  // (a cart is the server's: the player does not feel it)
}

// Entity.canCollideWith: what stops `m` on its way besides blocks. Boats, shulkers and a happy ghast that keeps still stop everybody; a boat or
// a cart is stopped by whatever can be pushed, too.
const std::vector<Aabb>* Mobs::inWayOf(const Mob& m, double dx, double dy, double dz) {
    const bool rolls = (m.species->traits & (kMobCart | kMobBoat)) != 0;
    if (now_ == nullptr || (solid_.empty() && !rolls)) return nullptr;
    inWay_.clear();
    const Aabb way = rolls ? m.box().expandedTowards(-1.0, -1.0, -1.0).expandedTowards(1.0, 1.0, 1.0) : m.box().expandedTowards(dx, dy, dz);
    const auto look = [&](const Mob& o) {
        if (o.id == m.id || o.dead() || std::abs(o.x - m.x) > 6.0 || std::abs(o.z - m.z) > 6.0) return;
        const Aabb box = o.box();
        if (!way.intersects(box)) return;
        const std::string_view id = o.species->id;
        const bool ghast = id == "happy_ghast";
        const bool solid = (o.species->traits & kMobBoat) != 0 || id == "shulker" || (ghast && o.growth >= 0 && ((ridden(o) && std::string_view(m.species->id) == "happy_ghast") || o.stillTimeout > 0));
        if ((solid || (rolls && pushable(o))) && rootOf(m) != rootOf(o)) inWay_.push_back(box);
    };
    if (rolls) {
        for (const Mob& o : mobs_) look(o);
        if (now_->playerThere && !now_->playerClimbing && rootOf(m) != playerRoot() && way.intersects(playerBox())) inWay_.push_back(playerBox());
    } else {
        for (const int i : solid_) look(mobs_[static_cast<std::size_t>(i)]);
    }
    return inWay_.empty() ? nullptr : &inWay_;
}

// ---------------------------------------------------------------------------------------------------------------
// Hurting and dying

// LivingEntity.knockback: half of what it moved at is kept, and it is pushed away from (towardX, towardZ), the direction of what pushes it; up too, when it stands on the ground.
void Mobs::push(int id, float strength, double towardX, double towardZ) {
    const float strength0 = strength;
    Mob* m = find(id);
    if (m == nullptr || strength <= 0.0f) return;
    const double length = std::sqrt(towardX * towardX + towardZ * towardZ);
    if (length <= 1.0e-4) return;
    const double dx = towardX / length, dz = towardZ / length;
    strength -= strength0 * static_cast<float>(std::clamp(wornValue(*m, Attribute::KnockbackResistance, 0.0), 0.0, 1.0));
    m->vx = m->vx / 2.0 - dx * static_cast<double>(strength);
    m->vz = m->vz / 2.0 - dz * static_cast<double>(strength);
    if (m->onGround) m->vy = std::min(0.4, m->vy / 2.0 + static_cast<double>(strength));
}

ItemStack gearStack(const Mob& m, std::size_t g) {
    const std::string& name = gearName(m, g);
    const auto item = name.empty() ? std::nullopt : itemRegistry().find(name);
    if (!item) return {};
    ItemStack stack(*item, 1);
    if (m.gearComponents[g].first == name) stack.components = m.gearComponents[g].second, stack.damage = m.gearComponents[g].damage;
    return stack;
}

void setGear(Mob& m, std::size_t g, const ItemStack& stack) {
    gearName(m, g) = stack.isEmpty() ? std::string() : stack.type().name;
    m.gearComponents[g] = {gearName(m, g), stack.isEmpty() ? std::string() : stack.components, stack.isEmpty() ? 0 : stack.damage};
}

const ItemStack& ominousBanner() {
    static ItemStack s;
    if (s.isEmpty()) {
        if (const auto banner = itemRegistry().find("white_banner")) s = ItemStack(*banner, 1);
        if (!s.isEmpty()) setBannerPatterns(s, {{"rhombus", "cyan"}, {"stripe_bottom", "light_gray"}, {"stripe_center", "gray"}, {"border", "light_gray"},
                              {"stripe_middle", "black"}, {"half_horizontal", "light_gray"}, {"circle", "light_gray"}, {"border", "black"}});
    }
    return s;
}

bool isOminousBanner(const ItemStack& stack) {
    return !stack.isEmpty() && stack.type().name == "white_banner" && bannerPatterns(stack) == bannerPatterns(ominousBanner());
}

void makeCaptain(Mob& m) {
    m.captain = true;
    setGear(m, 0, ominousBanner());
    m.keepsGear[0] = true;  // (setDropChance 2: it always falls)
}

// AttributeInstance.calculateValue: an attribute of a mob with what it wears and holds.
static double wornValue(const Mob& m, Attribute a, double base) {
    static AttributeBonuses bonuses;  // (one for all: nothing kept per mob)
    std::array<ItemStack, 6> s;
    static constexpr std::size_t kSlots[6] = {4, 5, 3, 2, 1, 0};  // (WornSlot's order)
    for (std::size_t i = 0; i < 6; ++i) s[i] = gearStack(m, kSlots[i]);
    bonuses.update({&s[0], &s[1], &s[2], &s[3], &s[4], &s[5]});
    return bonuses.apply(a, base);
}

// ArmorStand.hurtServer by a player: a creative one breaks it at once and drops nothing; otherwise the first blow wobbles it and a second
// within five ticks breaks it, dropping the stand and what it wears (the session's mob_drops rule stops those drops).
// ponytail: mobs do not hurt a stand (hurt() ignores it).
bool Mobs::hitStand(int id, bool creative, bool dropsStand) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || (m->species->traits & kMobStand) == 0) return false;
    if (!creative && m->age - m->standHitAge > 5) {
        m->standHitAge = m->age;
        if (host_.sound) host_.sound("entity.armor_stand.hit", m->x, m->y, m->z, 0.3f, 1.0f, false);
        return true;
    }
    if (host_.sound) host_.sound("entity.armor_stand.break", m->x, m->y, m->z, 1.0f, 1.0f, false);
    if (!creative && host_.dropItem) {
        if (const auto stand = itemRegistry().find("armor_stand"); stand && dropsStand) host_.dropItem(ItemStack(*stand, 1), m->x, m->y + 0.3, m->z);
        for (std::size_t g = 0; g < 6; ++g) {
            if (ItemStack stack = gearStack(*m, g); !stack.isEmpty()) host_.dropItem(std::move(stack), m->x, m->y + 0.3, m->z);
        }
    }
    m->armor = {};
    m->mainHand.clear();
    m->offHand.clear();
    m->health = 0.0f;
    m->deathTime = 100;
    return true;
}

// ArmorStand.swapItem with its arms shown: a shield goes into the off hand, anything else into the main one. Empty-handed takes the main
// hand's item, else the off hand's. Into an empty slot a stack gives one (a creative player's copy keeps the stack); into a full slot a stack
// of more than one is refused, and a single item swaps with what is there.
bool Mobs::standHandSwap(int id, ItemStack& hand, bool creative) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || (m->species->traits & kMobStand) == 0 || !m->showArms) return false;
    if (hand.isEmpty()) {
        const std::size_t from = m->mainHand.empty() ? 5 : 4;
        hand = gearStack(*m, from);
        setGear(*m, from, {});
        return !hand.isEmpty();
    }
    const std::size_t to = hand.type().name == "shield" ? 5 : 4;
    const ItemStack had = gearStack(*m, to);
    if (!had.isEmpty() && hand.count > 1) return false;
    setGear(*m, to, hand);
    if (!had.isEmpty()) hand = had;
    else if (!creative) hand.shrink(1);
    if (hand.count <= 0) hand = ItemStack();
    return true;
}

void Mobs::discard(int id) {
    if (Mob* m = find(id)) m->health = 0.0f, m->deathTime = 100;
}

bool Mobs::occupied(const Aabb& box) const {
    for (const Mob& m : mobs_) {
        if (!m.dead() && m.box().intersects(box)) return true;
    }
    return false;
}

void Mobs::infestedHurt(const StatusEffects& effects, double x, double y, double z) {
    if (effects.level("infested") < 0 || random() > 0.1f) return;
    for (int n = 1 + randomInt(2); n > 0; --n) queueSpawn("silverfish", x, y, z);  // ponytail: they come out where it stands, not thrown the way it looks
    if (host_.sound) host_.sound("entity.silverfish.hurt", x, y, z, 1.0f, 1.0f, true);
}

void Mobs::deathEffects(const StatusEffects& effects, double x, double y, double z, double height, bool webs) {
    if (effects.all().empty()) return;
    if (effects.level("wind_charged") >= 0 && host_.windBurst) host_.windBurst(x, y + height / 2.0, z, false);
    if (webs && effects.level("weaving") >= 0 && host_.weaveCobwebs) host_.weaveCobwebs(x, y, z);
    if (effects.level("oozing") >= 0) {  // OozingMobEffect: two slimes of size 2, fewer when max_entity_cramming of them are about
        int about = 0;
        for (const Mob& o : mobs_) {
            if (!o.dead() && std::string_view(o.species->id) == "slime" && std::abs(o.x - x) < 2.0 && std::abs(o.y - y) < 2.0 && std::abs(o.z - z) < 2.0) ++about;
        }
        for (int n = maxCramming_ < 1 ? 2 : std::clamp(maxCramming_ - about, 0, 2); n > 0; --n) {
            queueSpawn("slime", x, y + 0.5, z);
            pending_.back().setUp = [this](Mob& slime) { setSlimeSize(slime, 2); };
        }
    }
}

void Mobs::forgivePlayer() {
    for (Mob& m : mobs_) {
        if (m.angry > 0) m.angry = 0, m.target = 0;
    }
}

void Mobs::dropPearls() {
    for (Projectile& p : shots_) {
        if (p.kind == Projectile::Kind::EnderPearl && p.ownerId == -1) p.age = 100000;
    }
}

int wolfArmorCrack(const ItemStack& armour) {
    if (armour.isEmpty() || armour.maxDamage() <= 0) return 0;
    const float left = 1.0f - static_cast<float>(armour.damage) / static_cast<float>(armour.maxDamage());
    return left < 0.32f ? 3 : left < 0.69f ? 2 : left < 0.95f ? 1 : 0;
}

void Mobs::blockedByShield(int id) {
    Mob* m = find(id);
    if (m == nullptr || std::string_view(m->species->id) != "ravager" || m->roaring != 0) return;
    if (random() < 0.5f) {
        m->stunned = 40;
        m->path.clear();
        if (host_.sound) host_.sound("entity.ravager.stunned", m->x, m->y, m->z, 1.0f, 1.0f, true);
    } else {
        flingPlayerFrom(*m);
    }
}

// Ravager.strongKnockback, for the player: four blocks a tick shared out by the distance, and a little up.
void Mobs::flingPlayerFrom(const Mob& m) {
    const double dx = playerAt_[0] - m.x, dz = playerAt_[2] - m.z, d2 = std::max(dx * dx + dz * dz, 0.001);
    if (host_.flingPlayer) host_.flingPlayer(dx / d2 * 4.0, 0.2, dz / d2 * 4.0);
}

bool Mobs::hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer, bool bypassArmor, int byMob, int breachLevel, bool magic) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || amount <= 0.0f || m->shielded) return false;
    if (std::string_view(m->species->id) == "warden" && (m->emerging > 0 || m->digging > 0)) return false;
    if ((m->species->traits & kMobFangs) != 0) return false;  // (fangs are not living things)
    if ((m->species->traits & kMobDragon) != 0 && m->burst == 6) return false;  // (the dragon on its last flight)
    if ((m->species->traits & kMobStand) != 0) return false;  // (an armor stand is broken by hitStand)
    if ((m->species->traits & kMobCushion) != 0) {  // BlockAttachedEntity.hurtServer: any hit at all breaks it
        m->lastHurt = byPlayer ? -1.0f : amount;
        die(*m);
        return true;
    }
    if (const CubeKind* kind = cubeKind(*m)) {  // SulfurCube.hurtServer: with a block in it a cube takes no harm from a blow, a shot or a blast, it is sent off
        if (m->cartFuse >= 0) return false;
        if (igniting) (void)primeCube(*m, knockback <= 0.0f);
        if (!magic && (!bypassArmor || byPlayer || byMob != 0)) {
            if (knockback > 0.0f) knockCube(*m, *kind, amount, fromX, fromZ, byPlayer, byMob);
            return true;
        }
    }
    if (m->shoulder != 0) return false;  // (a parrot on the player's shoulder is not in the world)
    if (std::string_view(m->species->id) == "shulker" && m->health - amount < m->species->health / 2.0f && randomInt(4) == 0) m->teleportOwed = true;  // (Shulker.hurtServer)  // (it cannot be hurt coming up or going down)
    if (byPlayer && !m->tamed) m->seat = static_cast<std::uint8_t>(seat);
    if (byPlayer || byMob != 0) m->lastHurtBy = byPlayer ? -1 : byMob, m->lastHurtByAge = m->age;
    if (byPlayer && (std::string_view(m->species->id) == "piglin" || std::string_view(m->species->id) == "piglin_brute")) {
        // PiglinAi.wasHurtBy / broadcastAngerTarget: angry at the player 600 ticks, and so are the adult piglins within 16; admiring stops
        for (Mob& o : mobs_) {
            const std::string_view oid = o.species->id;
            if (o.dead() || (oid != "piglin" && oid != "piglin_brute") || (&o != m && o.growth < 0)) continue;
            if (&o != m && (o.x - m->x) * (o.x - m->x) + (o.y - m->y) * (o.y - m->y) + (o.z - m->z) * (o.z - m->z) > 16.0 * 16.0) continue;
            o.angry = 600;
            if (o.admire > 0) {
                o.admire = 0;
                setGear(o, 5, {});
            }
        }
    }
    if ((std::string_view(m->species->id) == "guardian" || std::string_view(m->species->id) == "elder_guardian") && knockback > 0.0f && !bypassArmor &&
        m->vx * m->vx + m->vz * m->vz <= 1.0e-4) {  // Guardian.hurtServer: still, its spikes out, a melee blow pricks the hitter for 2
        if (byPlayer && host_.hurtPlayer) host_.hurtPlayer(2.0f, m->x, m->z, 0.0f);
        else if (byMob != 0 && byMob != id) (void)hurt(byMob, 2.0f, m->x, m->z, 0.0f, false, true);
    }
    m->pacified = 0;  // (HoglinAi.wasHurtBy)
    if (nautilusKind(m->species->id) && (byPlayer || byMob != 0)) m->angry = 400, m->targetMob = byMob;  // (NautilusAi.setAngerTarget)
    if (std::string_view(m->species->id) == "wither" && m->bossInvul <= 0 && m->destroyBlocks <= 0) m->destroyBlocks = 20;  // (WitherBoss.hurtServer)
    if (std::string_view(m->species->id) == "silverfish" && (byPlayer || byMob != 0 || magic) && m->wakeFriends == 0) m->wakeFriends = 20;  // (Silverfish.hurtServer: magic counts too)
    if (byPlayer && std::string_view(m->species->id) == "warden") m->anger = std::min(150, m->anger + 100);  // (Warden.hurtServer: a blow makes it angry at once)
    if (horseFamily(m->species->id) && m->standCounter == 0 && randomInt(3) == 0) m->standCounter = 1;  // (AbstractHorse.hurtServer: standIfPossible)  // (whoever hits a warden is its target from then on)
    if (std::string_view(m->species->id) == "creaking" && m->anchored && host_.heartAt && host_.heartAt(fl(m->anchorX), fl(m->anchorY), fl(m->anchorZ))) {
        if (host_.sound) host_.sound("entity.creaking.sway", m->x, m->y, m->z, 1.0f, 1.0f, true);  // (it cannot be hurt while its heart stands)
        if (host_.creakingHurt) host_.creakingHurt(fl(m->anchorX), fl(m->anchorY), fl(m->anchorZ));
        if (host_.creakingTrail) host_.creakingTrail(fl(m->anchorX), fl(m->anchorY), fl(m->anchorZ), *m);
        return false;
    }
    if (!bypassArmor) {  // CombatRules.getDamageAfterAbsorb
        float defense = static_cast<float>(wornValue(*m, Attribute::Armor, 0.0)), toughness = static_cast<float>(wornValue(*m, Attribute::ArmorToughness, 0.0));
        if (!m->body.isEmpty() && std::string_view(m->species->id) != "wolf") {  // (horse and nautilus armour; a wolf's takes the blow whole, above)
            defense += m->body.type().armor;
            toughness += m->body.type().armorToughness;
        }
        if (std::string_view(m->species->id) == "shulker" && m->peekTarget == 0) defense += 20.0f;  // (Shulker: armour 20 while it is shut)
        if (defense > 0.0f) {
            const float f = 2.0f + toughness / 4.0f;
            const float g = std::clamp(defense - amount / f, defense * 0.2f, 20.0f);
            amount *= 1.0f - armorEffectiveness(g, breachLevel);
        }
    }
    if (const int r = m->effects.level("resistance"); r >= 0) {  // (20 % a level)
        const float left = std::max(0.0f, amount * static_cast<float>(4 - r) / 5.0f);
        if (byPlayer) dealtResisted += amount - left;
        if ((amount = left) <= 0.0f) return false;
    }
    if (m->rolled > 0) amount = std::max(0.0f, (amount - 1.0f) / 2.0f);  // (Armadillo.hurtServer: rolled up)
    if (std::string_view(m->species->id) == "axolotl" && m->playDead == 0 && !m->noAi && randomInt(3) == 0) {  // (Axolotl.hurtServer: it plays dead, and heals)
        const bool hard = static_cast<float>(randomInt(3)) < amount || m->health / m->species->health < 0.5f;
        if (hard && amount < m->health && m->inWater && (byPlayer || byMob != 0)) {
            m->playDead = 200;
            (void)m->effects.add(StatusEffect{"regeneration", 0, 200, true});
        }
    }
    float applied = amount;
    if (m->invulnerable > 10) {  // LivingEntity.hurtServer: in the half second after a hit only a stronger one counts, for the difference
        if (amount <= m->lastHurt) return false;
        applied = amount - m->lastHurt;
        m->lastHurt = amount;
    } else {
        m->lastHurt = amount;
        m->invulnerable = 20;
        m->hurtTime = 10;
    }
    if (byPlayer && !m->tamed) ownerFight(id);
    // Wolf.actuallyHurt: wolf armour takes the whole blow and wears by it (ponytail: fire goes through, as every bypassArmor damage does).
    if (std::string_view(m->species->id) == "wolf" && !m->body.isEmpty() && !bypassArmor && !magic) {
        const int before = wolfArmorCrack(m->body);
        m->body.damage += static_cast<int>(std::ceil(applied));
        const bool broke = m->body.damage >= m->body.maxDamage();
        if (broke) m->body = ItemStack();
        if (host_.sound) {
            host_.sound(broke ? "item.wolf_armor.break" : "item.wolf_armor.damage", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
            if (!broke && wolfArmorCrack(m->body) != before) host_.sound("item.wolf_armor.crack", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        }
        if (knockback > 0.0f) push(id, knockback, fromX - m->x, fromZ - m->z);
        return true;
    }
    if (const int a = m->effects.level("absorption"); a < 0) {
        m->absorbed = 0.0f;
    } else {  // (4 points a level go first; ponytail: a second dose fills them again only once the first has run out)
        const float taken = std::clamp(4.0f * static_cast<float>(a + 1) - m->absorbed, 0.0f, applied);
        m->absorbed += taken, applied -= taken;
        if (byPlayer) dealtAbsorbed += taken;
    }
    m->health -= applied;
    if (byPlayer) tell("player_hurt_entity", *m, {}, applied);
    if (m->camelSits) camelStandsAtOnce(*m);  // (Camel.actuallyHurt)
    infestedHurt(m->effects, m->x, m->y + m->height / 2.0, m->z);
    if ((m->species->traits & kMobDragon) != 0) {
        if (m->burst == 4) {  // EnderDragon.hurt: on the portal it takes off once it has taken a quarter of its health there
            m->sitHurt += applied;
            if (!m->dead() && m->sitHurt > 0.25f * m->species->health) m->burst = 5, m->flyTimer = 0;
        } else if (m->dead()) {  // handleKillingBlow: in the air it does not die yet, it flies to the portal first
            m->health = 1.0f;
            m->burst = 6;
            m->flyTimer = 0;
        }
    }
    const bool villager = std::string_view(m->species->id) == "villager";
    if (byPlayer && villager) gossipAdd(m->gossip, kGossipMinorNegative, 25);  // (Villager.setLastHurtByMob: VILLAGER_HURT)
    if (byPlayer && villager && m->dead()) {  // tellWitnessesThatIWasMurdered: VILLAGER_KILLED to the villagers within 16 (ponytail: no line of sight asked)
        for (Mob& o : mobs_) {
            if (&o != m && !o.dead() && std::string_view(o.species->id) == "villager" && (o.x - m->x) * (o.x - m->x) + (o.y - m->y) * (o.y - m->y) + (o.z - m->z) * (o.z - m->z) < 256.0)
                gossipAdd(o.gossip, kGossipMajorNegative, 25);
        }
    }
    const bool golem = std::string_view(m->species->id) == "iron_golem";
    if (knockback > 0.0f && !golem) push(id, knockback, fromX - m->x, fromZ - m->z);  // (pushed away from where the blow came from; an iron golem's knockback resistance is 1)
    const bool hostile = m->species->kind != MobKind::Passive;
    if (host_.sound && !m->dead()) sayAs(*m, mobSound(*m, "hurt"), hostile);
    // What the blow makes it do.
    if (const std::string_view sid = m->species->id; (byPlayer || byMob != 0) && (sid == "squid" || sid == "glow_squid")) {  // Squid.spawnInk (ponytail: a cloud round it, not a jet)
        if (host_.sound) host_.sound(mobSound(*m, "squirt"), m->x, m->y, m->z, 0.4f, 1.0f, false);
        if (host_.mobParticles) host_.mobParticles(sid == "squid" ? "squid_ink" : "glow_squid_ink", *m, 30);
    }
    if (m->species->kind == MobKind::Passive) {
        m->panic = 100;
        m->path.clear();
        m->foxSleeping = m->lieOnBack = false;
        m->sitTicks = m->rollTicks = 0;
        if (std::string_view(m->species->id) == "bee" && byPlayer) {  // (Bee: angry at the player 20 to 39 s, and the bees near with it: BeeHurtByOtherGoal)
            m->panic = 0;
            for (Mob& o : mobs_) {
                if (!o.dead() && o.inHive == 0 && o.species == m->species && std::abs(o.x - m->x) <= 10.0 && std::abs(o.y - m->y) <= 10.0 && std::abs(o.z - m->z) <= 10.0)
                    o.angry = 400 + randomInt(380);
            }
        }
        if (std::string_view(m->species->id) == "panda" && byPlayer) {  // PandaHurtByTargetGoal: it turns on the player once its panic (40 ticks) is over; an aggressive one calls the aggressive ones near it
            m->panic = 40;
            m->angry = 600 + randomInt(400);
            m->target = 1;
            if (pandaGene(*m) == "aggressive") {
                for (Mob& other : mobs_) {
                    if (&other != m && other.species == m->species && pandaGene(other) == "aggressive" && std::abs(other.x - m->x) < 16.0 && std::abs(other.z - m->z) < 16.0 && std::abs(other.y - m->y) < 10.0)
                        other.angry = 600 + randomInt(400), other.target = 1, other.seat = m->seat;
                }
            }
        }
    } else {
        if (m->tamed || unprovoked) {  // (a pet does not turn on its owner)
            if (m->dead()) die(*m);
            return true;
        }
        if (byMob != 0 && byMob != id) {  // HurtByTargetGoal: it turns on the mob that hit it
            m->targetMob = byMob;
            if (m->dead()) die(*m);
            return true;
        }
        if (golem) {  // (an iron golem is a NeutralMob: angry at the player who hit it, the others stay calm)
            if (byPlayer) m->angry = 400 + randomInt(380);
            if (m->dead()) {
                m->lastHurt = byPlayer ? -1.0f : m->lastHurt;
                die(*m);
            }
            return true;
        }
        m->target = 1;
        if (const std::string_view zid = m->species->id; byPlayer && (zid == "zombie" || zid == "husk" || zid == "drowned" || zid == "frostbite" || zid == "zombie_villager")) {
            m->callsHelp = true;
            // Zombie's HurtByTargetGoal.setAlertOthers: the others of its kind within its follow range (10 up and down) with no target join in
            const double r = static_cast<double>(m->species->follow);
            for (Mob& other : mobs_) {
                if (&other != m && !other.dead() && other.species == m->species && other.target == 0 && std::abs(other.x - m->x) < r && std::abs(other.z - m->z) < r && std::abs(other.y - m->y) < 10.0) other.target = 1, other.seat = m->seat;
            }
        }
        if ((m->species->traits & (kMobAngryWhenHurt | kMobAngryWhenLookedAt | kMobNeutralInDaylight)) != 0 && byPlayer) m->angry = 600 + randomInt(400);
        if ((m->species->traits & kMobAngryWhenHurt) != 0 || (universalAnger_ && byPlayer && m->angry > 0)) {  // the others near it join in (all neutral kinds by universal_anger)
            for (Mob& other : mobs_) {
                if (&other != m && other.species == m->species && std::abs(other.x - m->x) < 16.0 && std::abs(other.z - m->z) < 16.0 && std::abs(other.y - m->y) < 10.0) {
                    other.angry = 600 + randomInt(400);
                    other.target = 1, other.seat = m->seat;
                }
            }
        }
    }
    if (m->dead()) {
        if (byPlayer) m->lastHurt = -1.0f;  // (marks who did it, for the drops and the experience)
        die(*m);
    }
    return true;
}

bool cushionFits(const Level& level, int x, double y, int z, bool placing) {
    const Aabb rest{x + 0.0, y - 0.015625, z + 0.0, x + 1.0 - 1.0e-9, y, z + 1.0 - 1.0e-9};  // (the hair under it)
    bool held = false;
    for (int by = fl(y - 0.140625); by <= fl(y) && !held; ++by) {
        for (const Aabb& box : blockOutlines().shape(level.block(x, by, z)).boxes) held = held || box.moved(x, by, z).intersects(rest);
    }
    const Block here = level.block(x, fl(y + 1.0e-6), z), top = level.block(x, fl(y + 0.25 - 1.0e-6), z);
    if (!held || (blockRegistry().state(here).has(kStateOpaqueCube) && blockRegistry().state(top).has(kStateOpaqueCube))) return false;
    if (!placing) return true;
    // ponytail: "filled" is one collision box over the whole of it, not several put together.
    for (const Aabb& box : collisionShapes().boxes(here)) {
        const double at = y - fl(y + 1.0e-6);
        if (box.minX <= 0.0 && box.maxX >= 1.0 && box.minZ <= 0.0 && box.maxZ >= 1.0 && box.minY <= at + 1.0e-6 && box.maxY >= at + 0.015625) return false;
    }
    return true;
}

// EnderDragon.tickDeath: the dying dragon rises where it was, 0.1 a tick for 200 ticks; the death roar at the start, and over the last
// fifty the experience (of 12000: 8 % every 5 ticks, then 20 % at the end), with explosions over the last twenty. When the 200 are up it is gone, and the
// session (GameSession::tickDragonFight) opens the exit portal where the fight's dragon was.
std::array<std::array<double, 3>, 24> dragonNodes(const std::function<int(int x, int z)>& top) {
    std::array<std::array<double, 3>, 24> out{};
    for (int i = 0; i < 24; ++i) {
        const int n = i < 12 ? i : i < 20 ? i - 12 : i - 20, over = i >= 12 && i < 20 ? 15 : 5;
        const double radius = i < 12 ? 60.0 : i < 20 ? 40.0 : 20.0, a = 2.0 * (-kPi + (i < 12 ? kPi / 12.0 : i < 20 ? kPi / 8.0 : kPi / 4.0) * n);
        const int x = fl(radius * std::cos(a)), z = fl(radius * std::sin(a));
        out[static_cast<std::size_t>(i)] = {static_cast<double>(x), static_cast<double>(std::max(73, top(x, z) + over)), static_cast<double>(z)};
    }
    return out;
}

std::vector<int> dragonPath(const std::array<std::array<double, 3>, 24>& nodes, int from, int to, int first) {
    static constexpr std::array<std::uint32_t, 24> kLeads = {6146, 8197, 8202, 16404, 32808, 32848, 65696, 131392, 131712, 263424, 526848, 525313,
                                                             1581057, 3166214, 2138120, 6373424, 4358208, 12910976, 9044480, 9706496, 15216640, 13688832, 11763712, 8257536};
    const auto between = [&](int a, int b) {
        const auto &p = nodes[static_cast<std::size_t>(a)], &q = nodes[static_cast<std::size_t>(b)];
        return std::sqrt((p[0] - q[0]) * (p[0] - q[0]) + (p[1] - q[1]) * (p[1] - q[1]) + (p[2] - q[2]) * (p[2] - q[2]));
    };
    std::array<double, 24> far;
    std::array<int, 24> before{};
    std::array<bool, 24> done{};
    far.fill(1.0e18);
    far[static_cast<std::size_t>(from)] = 0.0;
    int nearest = from;
    for (;;) {
        int at = -1;
        for (int i = 0; i < 24; ++i) {
            const auto k = static_cast<std::size_t>(i);
            if (!done[k] && far[k] < 1.0e17 && (at < 0 || far[k] < far[static_cast<std::size_t>(at)])) at = i;
        }
        if (at < 0) break;
        done[static_cast<std::size_t>(at)] = true;
        if (between(at, to) < between(nearest, to)) nearest = at;
        for (int i = first; i < 24; ++i) {
            const double d = far[static_cast<std::size_t>(at)] + between(at, i);
            if ((kLeads[static_cast<std::size_t>(at)] >> i & 1u) != 0 && d < far[static_cast<std::size_t>(i)]) far[static_cast<std::size_t>(i)] = d, before[static_cast<std::size_t>(i)] = at;
        }
    }
    std::vector<int> way;
    for (int i = nearest; i != from; i = before[static_cast<std::size_t>(i)]) way.insert(way.begin(), i);
    return way;
}

Mobs::DragonRoute& Mobs::dragonRoute(int id) {
    for (DragonRoute& r : dragonRoutes_) {
        if (r.id == id) return r;
    }
    std::erase_if(dragonRoutes_, [&](const DragonRoute& r) { return find(r.id) == nullptr; });
    dragonRoutes_.emplace_back().id = id;
    return dragonRoutes_.back();
}

// EnderDragon.aiStep's parts: 0 the head, 1 the neck, 2 the body, 3 and 4 the wings.
Aabb dragonPartBox(const Mob& m, int part) {
    const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees), fx = -std::sin(yr), fz = std::cos(yr);
    const auto past = [&](int ticks) { return static_cast<double>(m.hist[static_cast<std::size_t>(m.age - ticks) & 31][0]); };
    const double tilt = m.age > 31 ? (past(5) - past(10)) * 10.0 / static_cast<double>(kDegrees) : 0.0;
    const double lift = m.burst == 4 ? -1.0 : m.age > 31 ? past(5) - past(0) : 0.0;
    double x = m.x, y = m.y, z = m.z, half = 0.5, tall = 1.0;
    if (part <= 1) {
        const double out = part == 0 ? 6.5 : 5.5;
        x += fx * out * std::cos(tilt), y += lift + out * std::sin(tilt), z += fz * out * std::cos(tilt);
        if (part == 1) half = 1.5, tall = 3.0;
    } else if (part == 2) {
        x += fx * 0.5, z += fz * 0.5, half = 2.5, tall = 3.0;
    } else {
        const double side = part == 3 ? 4.5 : -4.5;
        x -= fz * side, y += 2.0, z += fx * side, half = 2.0, tall = 2.0;
    }
    return {x - half, y, z - half, x + half, y + tall, z + half};
}

void Mobs::tickDragonDying(Mob& m) {
    const int t = m.deathTime;
    if (t == 1 && host_.sound) host_.sound("entity.ender_dragon.death", m.x, m.y, m.z, 5.0f, 1.0f, true);
    m.y += 0.1;
    if (host_.dropExperience) {
        const int share = m.respawned ? 24 : 1;  // (500 in all for a dragon brought back)
        if (t > 150 && t % 5 == 0) host_.dropExperience(960 / share, m.x, m.y, m.z);
        if (t == 200) host_.dropExperience(2400 / share, m.x, m.y, m.z);
    }
    if (t >= 180 && t <= 200 && host_.particle)
        host_.particle("explosion_emitter", m.x + (random() - 0.5f) * 8.0f, m.y + 2.0 + (random() - 0.5f) * 4.0f, m.z + (random() - 0.5f) * 8.0f);
}

void Mobs::die(Mob& m) {
    if ((m.species->traits & kMobCushion) != 0) {  // Cushion.dropItem
        m.health = 0.0f;
        m.deathTime = 100;
        if (host_.sound) host_.sound("entity.cushion.break", m.x, m.y, m.z, 1.0f, 1.0f, false);
        if (host_.cushionBroken) host_.cushionBroken(m, m.lastHurt < 0.0f);
        return;
    }
    if ((m.species->traits & kMobCart) != 0) {
        // MinecartTNT.destroy: broken by fire, or while it runs at 0.1 a tick or more, it is lit (a short fuse) instead of breaking.
        if (std::string_view(m.species->id) == "tnt_minecart" && (igniting || m.vx * m.vx + m.vz * m.vz >= 0.01)) {
            m.health = m.species->health;
            if (m.cartFuse < 0) {
                primeCart(m);
                const int a = randomInt(20);
                m.cartFuse = a + randomInt(20);
            }
            return;
        }
        if (m.cartItems && host_.dropItem) {  // AbstractMinecartContainer.destroy: what it carried falls out
            for (int i = 0; i < m.cartItems->size(); ++i) {
                if (!m.cartItems->item(i).isEmpty()) host_.dropItem(std::exchange(m.cartItems->item(i), ItemStack()), m.x, m.y + 0.3, m.z);
            }
        }
    }
    if (!m.carried.isEmpty() && host_.dropItem && std::string_view(m.species->id) != "mooshroom")  // (a copper golem's carry, an enderman's block)
        host_.dropItem(std::exchange(m.carried, ItemStack()), m.x, m.y + 0.3, m.z);
    if (horseFamily(m.species->id) && host_.dropItem) {  // AbstractHorse.dropEquipment: the saddle, the body item, the chest and what is in it
        std::vector<ItemStack> gear;
        if (m.saddled) {
            if (const auto it = itemRegistry().find("saddle")) gear.emplace_back(*it, 1);
        }
        if (!m.body.isEmpty()) gear.push_back(std::exchange(m.body, ItemStack()));
        if (m.chested) {
            if (const auto it = itemRegistry().find("chest")) gear.emplace_back(*it, 1);
        }
        for (int i = 0; m.cartItems && i < m.cartItems->size(); ++i) {
            if (!m.cartItems->item(i).isEmpty()) gear.push_back(std::exchange(m.cartItems->item(i), ItemStack()));
        }
        for (ItemStack& g : gear) host_.dropItem(std::move(g), m.x, m.y + 0.3, m.z);
        m.saddled = m.chested = false;
    }
    if (m.poppy && host_.dropItem) {
        if (const auto poppy = itemRegistry().find("poppy")) host_.dropItem(ItemStack(*poppy, 1), m.x, m.y + 0.3, m.z);
        m.poppy = false;
    }
    if (const std::string_view id = m.species->id; m.saddled && host_.dropItem && (id == "pig" || id == "strider" || nautilusKind(id))) {  // (a saddle someone put on is never lost)
        if (const auto it = itemRegistry().find("saddle")) host_.dropItem(ItemStack(*it, 1), m.x, m.y + 0.3, m.z);
        m.saddled = false;
    }
    if (std::string_view(m.species->id) == "wolf" && !m.body.isEmpty() && host_.dropItem) host_.dropItem(std::exchange(m.body, ItemStack()), m.x, m.y + 0.3, m.z);
    m.health = 0.0f;
    m.deathTime = 0;
    m.path.clear();
    deathEffects(m.effects, m.x, m.y, m.z, m.height, griefing_);
    if ((m.species->traits & kMobCrystal) != 0) {  // an end crystal blows up (EndCrystal.hurt: an explosion of power 6)
        int healed = 0;  // EnderDragon.onCrystalDestroyed: the crystal that was healing it hurts its head, 10
        for (Mob& d : mobs_) {
            if (d.healCrystal == m.id && !d.dead()) d.healCrystal = 0, healed = d.id;
        }
        for (Mob& d : mobs_) {  // (DragonHoldingPatternPhase.onCrystalDestroyed: it goes for the player whose doing it was)
            if ((d.species->traits & kMobDragon) != 0 && !d.dead() && d.burst == 0 && m.lastHurt < 0.0f) d.burst = 2;
        }
        if (healed != 0) hurt(healed, 10.0f, m.x, m.z, 0.0f, m.lastHurt < 0.0f, true);  // (after the loop: a death may add to the list)
        if (host_.crystalBlast) host_.crystalBlast(m.x, m.y, m.z);
        m.deathTime = 100;
        return;
    }
    const bool byPlayer = m.lastHurt < 0.0f;
    if (byPlayer) tell("player_killed_entity", m);
    const bool hostile = m.species->kind != MobKind::Passive;
    sayAs(m, mobSound(m, "death"), hostile);
    // (a baby drops nothing; slime balls come from the smallest slimes, magma cream from the bigger magma cubes)
    const bool slimeDrops = m.size == 0 || (std::string_view(m.species->id) == "slime" ? m.size == 1 : m.size > 1);
    const bool babyAnimal = m.growth < 0 && m.species->kind == MobKind::Passive;  // (a baby animal drops nothing)
    if (chargedBlast_ && host_.dropItem) {  // the charged_creeper tables: the head of the first one its blast kills
        static constexpr std::pair<std::string_view, const char*> kHeads[] = {{"zombie", "zombie_head"}, {"skeleton", "skeleton_skull"}, {"creeper", "creeper_head"},
                                                                              {"wither_skeleton", "wither_skeleton_skull"}, {"piglin", "piglin_head"}};
        for (const auto& [kind, head] : kHeads) {
            if (kind != m.species->id) continue;
            if (const auto item = itemRegistry().find(head)) host_.dropItem(ItemStack(*item, 1), m.x, m.y + 0.3, m.z);
            chargedBlast_ = false;
        }
    }
    const auto tableLoot = host_.deathLoot && host_.dropItem && !babyAnimal ? host_.deathLoot(m, byPlayer, byPlayer ? playerLooting : 0) : std::nullopt;
    if (tableLoot) {  // the game's entity loot table (its conditions: the killer, fire, size, colour, a captain's bottle ...)
        for (const ItemStack& stack : *tableLoot) {
            if (!stack.isEmpty()) host_.dropItem(stack, m.x, m.y + 0.3, m.z);
        }
    }
    if (!tableLoot && host_.dropItem && m.growth >= 0 && slimeDrops) {
        for (const MobDrop& drop : m.species->drops) {
            if (drop.item == nullptr) break;
            // Looting (the entity loot tables' enchanted_count_increase and random_chance_with_enchanted_bonus, roughly): up to the level more of
            // each drop, and a rare drop 1 % a level likelier, when the player made the kill.
            const int looting = byPlayer ? playerLooting : 0;
            if (random() >= drop.chance + (drop.chance < 1.0f ? 0.01f * static_cast<float>(looting) : 0.0f)) continue;
            int n = drop.min + (drop.max > drop.min ? randomInt(drop.max - drop.min + 1) : 0);
            if (looting > 0 && drop.chance >= 1.0f) n += randomInt(looting + 1);
            const auto item = itemRegistry().find(drop.item);
            if (n <= 0 || !item) continue;
            host_.dropItem(ItemStack(*item, n), m.x, m.y + 0.3, m.z);
        }
    }
    // Raider.die: a patrol's captain killed by the player (not in a raid) drops an ominous bottle of level I to V.
    if (!tableLoot && m.captain && !m.inRaid && byPlayer && host_.dropItem) {
        if (const auto bottle = itemRegistry().find("ominous_bottle")) {
            ItemStack s(*bottle, 1);
            s.components = "[ominous_bottle_amplifier=" + std::to_string(randomInt(5)) + "]";
            host_.dropItem(s, m.x, m.y + 0.3, m.z);
        }
    }
    // Mob.dropCustomDeathLoot: what it picked up always falls, as it is; of the rest, when the player killed it, each thing it wears or
    // holds one time in twelve, worn to a random degree (looting: 1 % a level likelier).
    for (std::size_t g = 0; host_.dropItem && !m.lentGear && g < 6; ++g) {
        ItemStack stack = gearStack(m, g);
        if (stack.isEmpty() || (!m.keepsGear[g] && (!byPlayer || random() >= 0.085f + 0.01f * static_cast<float>(playerLooting)))) continue;
        if (const int max = stack.maxDamage(); max > 0 && !m.keepsGear[g]) {
            const int inner = randomInt(std::max(max - 3, 1));
            stack.damage = std::clamp(max - randomInt(1 + inner), 0, max - 1);
        }
        host_.dropItem(std::move(stack), m.x, m.y + 0.3, m.z);
    }
    // SulfurCube: the block it holds drops with it (a death, not a blast), and it splits into two babies (none when primed).
    const bool sulfur = std::string_view(m.species->id) == "sulfur_cube";
    if (sulfur && !m.body.isEmpty() && host_.dropItem) host_.dropItem(std::exchange(m.body, ItemStack()), m.x, m.y + 0.5, m.z);
    if (m.size > 1 && !(sulfur && m.cartFuse >= 0)) {  // Slime.remove: two to four of half the size (a sulfur cube: two)
        const int n = sulfur ? 2 : 2 + randomInt(3);
        for (int k = 0; k < n; ++k) {
            Mob child = m;
            child.id = 0;
            setSlimeSize(child, m.size / 2);
            child.x += (static_cast<double>(k % 2) - 0.5) * m.size / 4.0;
            child.z += (static_cast<double>(k / 2) - 0.5) * m.size / 4.0;
            child.xo = child.x;
            child.zo = child.z;
            child.yaw = child.yawo = random() * 360.0f;
            child.deathTime = 0;
            child.hurtTime = child.invulnerable = 0;
            if (sulfur) {  // (a baby: it grows to size 2 in its own time, see the age tick)
                child.growth = -24000;
                child.heldTicks = 0;
            }
            child.path.clear();
            splits_.push_back(std::move(child));
        }
    }
    const int points = m.growth < 0 || m.species->xp <= 0 || (m.species->traits & kMobDragon) != 0 ? 0 : m.size > 0 ? m.size : m.species->xp > 1 ? m.species->xp : 1 + randomInt(3);
    if ((m.species->traits & (kMobCart | kMobBoat | kMobCushion | kMobStand)) == 0 && host_.catalystTakes && host_.catalystTakes(points, m.x, m.y, m.z)) return;  // (whoever killed it)
    if (byPlayer && host_.dropExperience && points > 0) host_.dropExperience(points, m.x, m.y, m.z);
}

// The infested block and the stone it hides in (InfestedBlock.isCompatibleHostBlock): the same name with or without "infested_", its properties
// kept (a deepslate keeps its axis). Empty if the block is already the other kind or has no twin.
// ponytail: a host is any block with an infested twin, not Horizon's list.
static std::optional<Block> infestedTwin(const BlockRegistry& blocks, Block from, bool toInfested) {
    const std::string& name = blocks.type(from).name;
    if (name.starts_with("infested_") == toInfested) return std::nullopt;
    const auto twin = blocks.find(toInfested ? "infested_" + name : name.substr(std::string_view("infested_").size()));
    if (!twin) return std::nullopt;
    Block next = *twin;
    for (const BlockProperty& prop : blocks.type(*twin).properties) next = blocks.with(next, prop.name, blocks.get(from, prop.name));
    return next;
}

// The food an animal breeds on and follows (each Animal.isFood; the game's item tags cow_food, sheep_food, pig_food, chicken_food).
// #bee_attractive (1) and the crops of #bee_growables (2), by block type, found once. ponytail: the tags written out; cave vines left out.
static bool beeTag(Block block, int which) {
    static const std::vector<std::uint8_t> table = [] {
        static constexpr std::string_view kFlowers[] = {"dandelion", "open_eyeblossom", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip",
                                                        "pink_tulip", "oxeye_daisy", "cornflower", "lily_of_the_valley", "wither_rose", "torchflower", "sunflower", "lilac", "peony",
                                                        "rose_bush", "pitcher_plant", "flowering_azalea_leaves", "flowering_azalea", "mangrove_propagule", "cherry_leaves", "pink_petals",
                                                        "wildflowers", "chorus_flower", "spore_blossom", "cactus_flower"};
        static constexpr std::string_view kCrops[] = {"wheat", "carrots", "potatoes", "beetroots", "melon_stem", "pumpkin_stem", "torchflower_crop", "pitcher_crop", "sweet_berry_bush"};
        const BlockRegistry& registry = blockRegistry();
        std::vector<std::uint8_t> t(registry.blocks().size(), 0);
        for (std::size_t i = 0; i < t.size(); ++i) {
            const std::string_view n = registry.blocks()[i].name;
            if (std::find(std::begin(kFlowers), std::end(kFlowers), n) != std::end(kFlowers)) t[i] = 1;
            if (std::find(std::begin(kCrops), std::end(kCrops), n) != std::end(kCrops)) t[i] = 2;
        }
        return t;
    }();
    const std::size_t type = static_cast<std::size_t>(blockRegistry().state(block).block);
    return type < table.size() && table[type] == which;
}

// Parrot.MOB_SOUND_MAP: the monsters a parrot can imitate (entity.parrot.imitate.<id>).
static bool parrotImitates(std::string_view id) {
    static constexpr std::string_view kLoud[] = {"blaze", "bogged", "breeze", "cave_spider", "creaking", "creeper", "drowned", "elder_guardian", "ender_dragon", "endermite",
                                                 "evoker", "frostbite", "ghast", "guardian", "hoglin", "husk", "illusioner", "magma_cube", "phantom", "piglin", "piglin_brute", "pillager",
                                                 "ravager", "shulker", "silverfish", "skeleton", "slime", "spider", "stray", "vex", "vindicator", "warden", "witch", "wither",
                                                 "wither_skeleton", "zoglin", "zombie", "zombie_villager"};
    return std::find(std::begin(kLoud), std::end(kLoud), id) != std::end(kLoud);
}

bool isFoodOf(const std::string& species, const std::string& item) {
    if (species == "cow" || species == "sheep" || species == "mooshroom" || species == "goat") return item == "wheat";
    if (species == "rabbit") return item == "carrot" || item == "golden_carrot" || item == "dandelion";
    if (species == "panda") return item == "bamboo";
    if (species == "cat" || species == "ocelot") return item == "cod" || item == "salmon";
    if (species == "wolf") {  // the wolf_food tag (#meat and fish)
        static const char* const kMeat[] = {"beef", "cooked_beef", "porkchop", "cooked_porkchop", "chicken", "cooked_chicken", "mutton", "cooked_mutton",
                                            "rabbit", "cooked_rabbit", "rotten_flesh", "cod", "cooked_cod", "salmon", "cooked_salmon",
                                            "tropical_fish", "pufferfish", "rabbit_stew"};
        return std::any_of(std::begin(kMeat), std::end(kMeat), [&](const char* f) { return item == f; });
    }
    if (species == "turtle") return item == "seagrass";
    if (species == "fox") return item == "sweet_berries" || item == "glow_berries";
    if (species == "pig") return item == "carrot" || item == "potato" || item == "beetroot";
    if (species == "frog") return item == "slime_ball";
    if (species == "strider") return item == "warped_fungus";
    if (species == "hoglin") return item == "crimson_fungus";
    if (species == "camel") return item == "cactus";
    if (species == "camel_husk") return item == "rabbit_foot";
    if (species == "armadillo") return item == "spider_eye";
    if (species == "sniffer") return item == "torchflower_seeds";
    if (species == "axolotl") return item == "tropical_fish_bucket";
    if (species == "bee") {  // (the bee_food tag: what it takes nectar from)
        const auto block = blockRegistry().find(item);
        return block && beeTag(*block, 1);
    }
    if (species == "horse" || species == "donkey" || species == "mule") return item == "golden_carrot" || item == "golden_apple" || item == "enchanted_golden_apple";  // (horse_tempt_items)
    if (isLlama(species)) return item == "hay_block";  // (llama_tempt_items)
    if (species == "chicken") return item == "wheat_seeds" || item == "melon_seeds" || item == "pumpkin_seeds" || item == "beetroot_seeds" || item == "torchflower_seeds" || item == "pitcher_pod";
    return false;
}

// ---------------------------------------------------------------------------------------------------------------
// Villager life: gossip, the schedule, food

namespace {
constexpr int kGossipWeight[5] = {-5, -1, 1, 5, 1}, kGossipMax[5] = {100, 200, 25, 20, 25};
constexpr int kGossipDecayPerDay[5] = {10, 20, 1, 0, 2}, kGossipDecayPerTransfer[5] = {10, 20, 5, 20, 20};
constexpr const char* kVillagerFoods[4] = {"bread", "carrot", "potato", "beetroot"};
constexpr int kVillagerFoodPoints[4] = {4, 1, 1, 1};
}  // namespace

void gossipAdd(std::array<int, 5>& g, int kind, int amount) {
    int& v = g[static_cast<std::size_t>(kind)];
    v = v == 0 ? amount : v + amount > kGossipMax[kind] ? std::max(kGossipMax[kind], v) : v + amount;
    v = std::min(v, kGossipMax[kind]);
    if (v < 2) v = 0;
}

int gossipReputation(const std::array<int, 5>& g) {
    int r = 0;
    for (int k = 0; k < 5; ++k) r += g[static_cast<std::size_t>(k)] * kGossipWeight[k];
    return r;
}

void gossipDecay(std::array<int, 5>& g) {
    for (int k = 0; k < 5; ++k) {
        int& v = g[static_cast<std::size_t>(k)];
        if (v != 0) v = v - kGossipDecayPerDay[k] < 2 ? 0 : v - kGossipDecayPerDay[k];
    }
}

void gossipTransfer(std::array<int, 5>& to, const std::array<int, 5>& from, const std::function<int(int)>& roll) {
    int total = 0;
    for (int k = 0; k < 5; ++k) total += std::abs(from[static_cast<std::size_t>(k)] * kGossipWeight[k]);
    if (total == 0) return;
    std::array<bool, 5> picked{};
    for (int i = 0; i < 10; ++i) {  // (GossipContainer.selectGossipsForTransfer: the same entry picked twice counts once)
        int choice = roll(total);
        for (int k = 0; k < 5; ++k) {
            const int w = std::abs(from[static_cast<std::size_t>(k)] * kGossipWeight[k]);
            if (choice < w) {
                picked[static_cast<std::size_t>(k)] = true;
                break;
            }
            choice -= w;
        }
    }
    for (int k = 0; k < 5; ++k) {
        const int heard = from[static_cast<std::size_t>(k)] - kGossipDecayPerTransfer[k];
        if (picked[static_cast<std::size_t>(k)] && heard >= 2) to[static_cast<std::size_t>(k)] = std::max(to[static_cast<std::size_t>(k)], heard);
    }
}

VillagerActivity villagerActivity(long long dayTime, bool baby) {
    const long long t = ((dayTime % 24000) + 24000) % 24000;
    if (t < 10 || t >= 12000) return VillagerActivity::Rest;
    if (baby) return (t >= 3000 && t < 6000) || t >= 10000 ? VillagerActivity::Play : VillagerActivity::Idle;
    if (t >= 2000 && t < 9000) return VillagerActivity::Work;
    if (t >= 9000 && t < 11000) return VillagerActivity::Meet;
    return VillagerActivity::Idle;
}

int villagerFoodPoints(const Mob& m) {
    int points = m.foodLevel;
    for (std::size_t i = 0; i < 4; ++i) points += m.food[i] * kVillagerFoodPoints[i];
    return points;
}

// ---------------------------------------------------------------------------------------------------------------
// The brain

namespace {
bool canMate(const Mob& a, const Mob& b);  // (below)
double clipBlocks(const Level& level, const std::array<double, 3>& a, const std::array<double, 3>& b, std::array<int, 3>& cell);
}  // namespace

// What a hunting animal goes for: a wolf (untamed) sheep, rabbits, foxes and skeletons; a fox chickens, rabbits and fish; a cat rabbits;
// an ocelot chickens; each of them baby turtles (Turtle.BABY_ON_LAND_SELECTOR, ponytail: in the water too).
bool isPrey(std::string_view hunter, const Mob& o) {
    const std::string_view id = o.species->id;
    if (o.tamed) return false;
    if (id == "turtle") return o.growth < 0;
    if (hunter == "wolf") return id == "sheep" || id == "rabbit" || id == "fox" || id == "skeleton" || id == "stray" || id == "bogged" || id == "wither_skeleton";
    if (hunter == "fox") return id == "chicken" || id == "rabbit" || id == "cod" || id == "salmon" || id == "tropical_fish";
    if (hunter == "cat") return id == "rabbit";
    if (hunter == "ocelot") return id == "chicken";
    return false;
}

bool walksOnSnow(std::string_view id) { return id == "rabbit" || id == "endermite" || id == "silverfish" || id == "fox"; }

struct MobBrain {
    Mobs& mobs;
    Mob& m;
    const MobTick& in;
    const Level& level;
    double dx, dy, dz, distSq;  // to the player's feet

    MobBrain(Mobs& mobs_, Mob& m_, const MobTick& in_) : mobs(mobs_), m(m_), in(in_), level(*in_.level) {
        dx = in.player[0] - m.x;
        dy = in.player[1] - m.y;
        dz = in.player[2] - m.z;
        distSq = dx * dx + dy * dy + dz * dz;
    }
    [[nodiscard]] const MobSpecies& sp() const { return *m.species; }
    [[nodiscard]] bool has(std::uint32_t trait) const { return (sp().traits & trait) != 0; }

    [[nodiscard]] bool canSeePlayer() const {
        return lineClear(level, m.x, m.eyeY(), m.z, in.player[0], in.playerEyeY, in.player[2]);
    }

    // Mob.isWithinMeleeAttackRange: its box (with what it rides) grown to the sides by 0.828, a spear's by 1.0 to 2.25, meets the target's;
    // never above its head or below its feet.
    [[nodiscard]] bool reaches(const Aabb& who) const {
        Aabb own = m.box();
        if (const Mob* v = m.vehicle > 0 ? mobs.find(m.vehicle) : nullptr; v != nullptr) {
            const Aabb seat = v->box();
            own.minX = std::min(own.minX, seat.minX), own.maxX = std::max(own.maxX, seat.maxX), own.minZ = std::min(own.minZ, seat.minZ), own.maxZ = std::max(own.maxZ, seat.maxZ);
        }
        const auto meets = [&](double by) {
            Aabb box = own;
            box.minX -= by, box.minZ -= by, box.maxX += by, box.maxZ += by;
            return box.intersects(who);
        };
        if (std::string_view(sp().id) == "ravager") {  // Ravager.getAttackBoundingBox
            own.minX += 0.05, own.minY += 0.05, own.minZ += 0.05, own.maxX -= 0.05, own.maxY -= 0.05, own.maxZ -= 0.05;
        }
        const bool spear = m.mainHand.ends_with("_spear");
        return meets(spear ? 2.25 : 0.8282856485126004) && !(spear && meets(1.0));
    }
    // MeleeAttackGoal.canPerformAttack, MeleeAttack: in reach and in sight.
    [[nodiscard]] bool canHit(const Mob& t) const { return reaches(t.box()) && lineClear(level, m.x, m.eyeY(), m.z, t.x, t.eyeY(), t.z); }
    [[nodiscard]] bool canHitPlayer() const { return reaches(mobs.playerBox()) && canSeePlayer(); }

    void stop() {
        m.moveSpeed = 0.0f;
        m.path.clear();
    }

    // Walks towards a cell with a path, found again now and then (a path takes some time to make: only a few are made each tick).
    // (Villagers open wooden doors; a zombie that can break them goes through on Hard: GroundPathNavigation.setCanOpenDoors.)
    [[nodiscard]] bool opensDoors() const { return std::string_view(sp().id) == "villager" || (m.breaksDoors && in.difficulty >= 3); }
    // Powder snow is no way for a walker, but a frostbite goes through it, and those of #powder_snow_walkable_mobs over it.
    [[nodiscard]] SnowWalk snowWalk() const {
        const std::string_view id = sp().id;
        return id == "frostbite" ? SnowWalk::Through : walksOnSnow(id) ? SnowWalk::Over : SnowWalk::Never;
    }
    void walkTo(double tx, double ty, double tz, float speed) {
        const std::array<int, 3> goal{fl(tx), fl(ty), fl(tz)};
        const double goalMoved = std::abs(goal[0] - m.pathGoal[0]) + std::abs(goal[1] - m.pathGoal[1]) + std::abs(goal[2] - m.pathGoal[2]);
        const bool done = m.pathIndex >= m.path.size();
        if (--m.repathTimer <= 0 || (done && goalMoved > 0) || goalMoved > 3) {
            if (mobs.pathBudget_ > 0) {
                --mobs.pathBudget_;
                m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, 260, false, opensDoors(), snowWalk());
                trimSun();
                m.pathIndex = 0;
                m.pathGoal = goal;
                m.repathTimer = 10 + mobs.randomInt(10);
            } else {
                m.repathTimer = 1;
            }
        }
        follow(speed);
        // Nothing left of the path but the goal is close: straight at it.
        if (m.pathIndex >= m.path.size() && std::abs(tx - m.x) + std::abs(tz - m.z) < 3.0) {
            const double ddx = tx - m.x, ddz = tz - m.z;
            if (ddx * ddx + ddz * ddz > 0.04) {
                m.moveSpeed = speed;
                turnBody(yawTo(ddx, ddz), 90.0f);
                if (m.horizontalCollision && m.onGround) m.wantsJump = true;
            }
        }
    }

    void follow(float speed) {
        while (m.pathIndex < m.path.size()) {
            const auto& node = m.path[m.pathIndex];
            const double nx = node[0] + 0.5, nz = node[2] + 0.5;
            const double ddx = nx - m.x, ddz = nz - m.z;
            if (ddx * ddx + ddz * ddz < 0.25 && std::abs(node[1] - m.y) < 1.1) {
                ++m.pathIndex;
                continue;
            }
            m.moveSpeed = speed;
            turnBody(yawTo(ddx, ddz), 90.0f);
            if ((node[1] > m.y + 0.5 && m.onGround) || (m.horizontalCollision && m.onGround)) m.wantsJump = true;
            return;
        }
    }

    void turnBody(float target, float maxStep) {
        const float d = std::clamp(wrapDegrees(target - m.yaw), -maxStep, maxStep);
        m.yaw += d;
    }

    // The head follows what the mob looks at (the player, or straight ahead), at most 75 degrees off the body.
    void lookAt(double tx, double ty, double tz, float speed = 30.0f) {
        const double ddx = tx - m.x, ddz = tz - m.z, ddy = ty - m.eyeY();
        const float wantYaw = std::clamp(wrapDegrees(yawTo(ddx, ddz) - m.yaw), -75.0f, 75.0f);
        const float wantPitch = std::clamp(static_cast<float>(-std::atan2(ddy, std::sqrt(ddx * ddx + ddz * ddz))) * kDegrees, -40.0f, 40.0f);
        m.headYaw += std::clamp(wantYaw - m.headYaw, -speed, speed);
        m.headPitch += std::clamp(wantPitch - m.headPitch, -20.0f, 20.0f);
    }
    void lookAhead() {
        m.headYaw *= 0.8f;
        m.headPitch *= 0.8f;
    }

    // Llama: RangedAttackGoal(1.25, 40, 20) with NearestAttackableTargetGoal<Wolf> (untamed wolves within 10): it spits (LlamaSpit: 1 damage)
    // every two seconds at one it sees within 20. FollowCaravanGoal: a llama with no lead joins the end of a caravan (a leashed llama, or
    // one following one, up to 8 long) within 9 blocks and keeps about 2 behind the one ahead.
    bool llama() {
        // TraderLlama: TraderLlamaDefendWanderingTraderGoal, the mob that last hurt the trader it is led by is its target (the player too:
        // the spit hits them); maybeDespawn, it leaves a tick before its trader, or by its own time once let go (not while the player leads it).
        if (std::string_view(sp().id) == "trader_llama") {
            const Mob* trader = m.leash == 3 ? mobs.find(m.leashHolder) : nullptr;
            if (trader != nullptr && trader->despawnDelay > 0) m.despawnDelay = trader->despawnDelay - 1;
            if (m.leash == 1) m.despawnDelay = 0;
            if (trader != nullptr && trader->lastHurtBy != 0 && trader->age - trader->lastHurtByAge < 100) {
                if (trader->lastHurtBy == -1) m.target = 1;
                else m.targetMob = trader->lastHurtBy;
            }
            if (m.target == 1 && in.playerTargetable) {  // (spitting at the player, as at a wolf below)
                const double ex = in.player[0] - m.x, ez = in.player[2] - m.z, flat = std::sqrt(ex * ex + ez * ez);
                lookAt(in.player[0], in.playerEyeY, in.player[2]);
                if (m.shootCooldown > 0) --m.shootCooldown;
                if (flat > 20.0) m.target = 0;
                else if (m.shootCooldown <= 0) {
                    m.shootCooldown = 40;
                    const double sy = m.eyeY() - 0.1, dy = in.player[1] + in.playerHeight / 3.0 - sy + flat * 0.2;
                    const double len = std::max(1.0e-6, std::sqrt(ex * ex + dy * dy + ez * ez));
                    mobs.shoot(Projectile::Kind::LlamaSpit, m.x, sy, m.z, ex / len * 1.5, dy / len * 1.5, ez / len * 1.5, 1.0f, m.id);
                    if (mobs.host_.sound) mobs.host_.sound("entity.llama.spit", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
                }
                return true;
            }
        }
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && (t->dead() || t->tamed || (t->x - m.x) * (t->x - m.x) + (t->z - m.z) * (t->z - m.z) > 400.0)) t = nullptr, m.targetMob = 0;
        if (t == nullptr && m.age % 16 == 0) {
            double best = 100.0;
            for (Mob& o : mobs.mobs_) {
                if (o.dead() || o.tamed || std::string_view(o.species->id) != "wolf") continue;
                const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                if (d < best) best = d, t = &o;
            }
            if (t != nullptr) m.targetMob = t->id;
        }
        if (t != nullptr) {
            lookAt(t->x, t->eyeY(), t->z);
            const double ex = t->x - m.x, ez = t->z - m.z, flat = std::sqrt(ex * ex + ez * ez);
            if (m.shootCooldown > 0) --m.shootCooldown;
            if (flat > 15.0) walkTo(t->x, t->y, t->z, 1.25f);
            else stop(), turnBody(yawTo(ex, ez), 30.0f);
            if (m.shootCooldown <= 0 && flat <= 20.0) {  // Llama.spit: from in front of the mouth, at the lower third of the target, 1.5 fast
                m.shootCooldown = 40;
                const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees), reach = (static_cast<double>(m.width) + 1.0) * 0.5;
                const double sx = m.x - reach * std::sin(yr), sy = m.eyeY() - 0.1, sz = m.z + reach * std::cos(yr);
                const double dx = t->x - sx, dz = t->z - sz, dy = t->y + t->height / 3.0 - sy + std::sqrt(dx * dx + dz * dz) * 0.2;
                const double len = std::max(1.0e-6, std::sqrt(dx * dx + dy * dy + dz * dz));
                mobs.shoot(Projectile::Kind::LlamaSpit, sx, sy, sz, dx / len * 1.5, dy / len * 1.5, dz / len * 1.5, 1.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.llama.spit", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
            }
            return true;
        }
        if (m.leash != 0) {
            m.caravanHead = 0;
            return false;
        }
        Mob* head = m.caravanHead != 0 ? mobs.find(m.caravanHead) : nullptr;
        const auto inCaravan = [&](const Mob& o) { return o.leash != 0 || o.caravanHead != 0; };
        if (head != nullptr && (head->dead() || !inCaravan(*head))) head = nullptr, m.caravanHead = 0;
        if (head == nullptr && m.age % 20 == 0) {
            for (Mob& o : mobs.mobs_) {
                if (&o == &m || o.dead() || !isLlama(o.species->id) || !inCaravan(o)) continue;
                if ((o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z) > 81.0) continue;
                bool taken = false;  // (someone already follows it)
                for (const Mob& b : mobs.mobs_) taken = taken || (b.caravanHead == o.id && !b.dead());
                int length = 1;
                for (const Mob* c = &o; c != nullptr && c->caravanHead != 0 && length < 9; c = mobs.find(c->caravanHead)) ++length;
                if (taken || length >= 8) continue;
                head = &o;
                m.caravanHead = o.id;
                break;
            }
        }
        if (head == nullptr) return false;
        const double d = std::sqrt((head->x - m.x) * (head->x - m.x) + (head->z - m.z) * (head->z - m.z));
        if (d > 26.0) {
            m.caravanHead = 0;
            return false;
        }
        lookAt(head->x, head->eyeY(), head->z);
        if (d > 3.0) walkTo(head->x, head->y, head->z, 2.1f);
        else stop();
        return true;
    }

    // ---- passive ----
    // PanicGoal's speed modifier, as each animal registers it.
    [[nodiscard]] float panicSpeed() const {
        const std::string_view id = sp().id;
        if (id == "cow" || id == "mooshroom" || id == "polar_bear" || id == "panda" || id == "goat" || id == "armadillo" || id == "sniffer") return 2.0f;
        if (id == "rabbit" || id == "fox") return 2.2f;
        if (id == "pig" || id == "sheep") return 1.25f;
        if (id == "horse" || id == "donkey" || id == "mule" || id == "llama" || id == "trader_llama" || id == "turtle") return 1.2f;
        if (id == "wolf" || id == "cat") return 1.5f;
        if (id == "strider") return 1.65f;
        if (id == "camel") return 4.0f;
        return 1.4f;  // (the chicken's, and the rest)
    }

    bool panicking() {
        if (m.panic <= 0) return false;
        --m.panic;
        if (m.pathIndex >= m.path.size()) {  // away: a point five to seven blocks off in a random direction
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 5.0 + static_cast<double>(mobs.random()) * 3.0;
            walkTo(m.x + std::cos(a) * r, m.y, m.z + std::sin(a) * r, panicSpeed());
        } else {
            follow(panicSpeed());
        }
        lookAhead();
        return true;
    }

    // ---- a villager (Villager's brain, much simplified) ----
    // VillagerPanicTrigger: hurt, it wakes and runs. Then the schedule
    // (villagerActivity): WORK walks to its job site and strolls by it; MEET to the bell, where it gossips; REST to its bed, and within 2
    // of it lies down in it (SleepInBed) until the rest is over (WakeUp); IDLE (and a baby's PLAY) strolls, picks up the food it wants
    // within 4 (GoToWantedItem), goes up to another villager (InteractWith) to gossip and hand over food (TradeWithVillager), and two
    // with 12 food points each make love (VillagerMakeLove): 275 to 324 ticks side by side, both eat 12, and with a free bed near there
    // is a baby that gets the bed. A monster in sight near enough (VillagerHostilesSensor, looked for once a second) is run from: it
    // wakes, and walks to a point 16 away from it at 1.5 times its pace (SetWalkTargetAwayFrom in the PANIC package), calling for a golem
    // every 5 seconds (VillagerPanicTrigger). ponytail: the point is straight away, not LandRandomPos's random one in that direction; no InsideBrownianWalk, no particles (hearts, anger).
    void wake() { mobs.wakeVillager(m); }
    void meet(Mob& o) {
        const long long now = mobs.tickCount_;
        const auto ready = [now](const Mob& v) { return now < v.lastGossip || now >= v.lastGossip + 1200; };
        if (ready(m) && ready(o)) {  // Villager.gossip
            gossipTransfer(m.gossip, o.gossip, [this](int n) { return mobs.randomInt(n); });
            m.lastGossip = o.lastGossip = now;
            callGolem(m, 5);  // (Villager.gossip: spawnGolemIfNeeded with five villagers about)
        }
        // hasExcessFood (24 points carried) to one that wantsMoreFood (under 12; a farmer gives to anyone): half of a stack, at its feet
        if (villagerFoodPoints(m) - m.foodLevel >= 24 && (m.profession == "farmer" || villagerFoodPoints(o) - o.foodLevel < 12)) {
            for (std::size_t i = 0; i < 4; ++i) {
                if (m.food[i] <= 0) continue;
                const int n = (m.food[i] + 1) / 2;
                m.food[i] -= n;
                const auto item = itemRegistry().find(kVillagerFoods[i]);
                if (item && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*item, n), o.x, o.y + 0.25, o.z);
                break;
            }
        }
    }
    // Villager.eatUntilFull and digestFood(12).
    static void eatForBreeding(Mob& v) {
        for (std::size_t i = 0; i < 4 && v.foodLevel < 12; ++i) {
            while (v.food[i] > 0 && v.foodLevel < 12) {
                --v.food[i];
                v.foodLevel += kVillagerFoodPoints[i];
            }
        }
        v.foodLevel = std::max(0, v.foodLevel - 12);
    }
    [[nodiscard]] static float villagerFleeDistance(std::string_view id) {
        if (id == "pillager") return 15.0f;
        if (id == "evoker" || id == "illusioner" || id == "ravager") return 12.0f;
        if (id == "vindicator" || id == "zoglin") return 10.0f;
        if (id == "zombie" || id == "zombie_villager" || id == "husk" || id == "drowned" || id == "frostbite" || id == "vex") return 8.0f;
        return 0.0f;
    }
    void senseHostiles() {
        if ((m.age + m.id) % 20 != 0) return;
        m.hostile = 0;
        double best = 1e30;
        for (const Mob& o : mobs.mobs_) {
            const float r = villagerFleeDistance(o.species->id);
            if (r <= 0.0f || o.dead()) continue;
            const double d2 = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
            if (d2 >= static_cast<double>(r) * r || d2 >= best || !lineClear(level, m.x, m.eyeY(), m.z, o.x, o.eyeY(), o.z)) continue;
            best = d2;
            m.hostile = o.id;
        }
    }
    bool fleeHostile() {
        const Mob* h = m.hostile != 0 ? mobs.find(m.hostile) : nullptr;
        if (h == nullptr || h->dead()) return m.hostile = 0, false;
        wake();
        m.mate = 0;
        if (mobs.tickCount_ % 100 == 0) callGolem(m);
        if (m.pathIndex >= m.path.size()) {
            double ax = m.x - h->x, az = m.z - h->z;
            const double len = std::sqrt(ax * ax + az * az);
            if (len < 1e-3) ax = 1.0, az = 0.0;
            else ax /= len, az /= len;
            walkTo(m.x + ax * 16.0, m.y, m.z + az * 16.0, 1.5f);
        } else {
            follow(1.5f);
        }
        lookAhead();
        return true;
    }
    // A farmer at work. SecondaryPoiSensor (every 40 ticks): the farmland within 4 across and 2 up or down, strolled to now and then.
    // HarvestFarmland (mob_griefing): the cells of the 3 x 3 x 3 round it with a grown crop on farmland, or air on farmland while it
    // carries seeds; one at random is walked to, and once within 1 of its middle the crop is broken (its drops are picked up) and seeds
    // planted (wheat seeds, beetroot seeds, then a carrot or potato), then the next cell 20 ticks on; it gives up after 200 ticks and
    // waits 40. WorkAtComposter at its composter (every 300 ticks): a full one emptied (its bone meal pops out, to be picked up), the seeds
    // past 10 of each kind composted (20 at most, until it is full: compostItems), then makeBread: three wheat a bread, up to three, while
    // it has 36 or fewer. UseBonemeal: with bone meal, a crop not yet grown in the same 3 x 3 x 3 is fed. Torchflower seeds and pitcher pods
    // are planted after the rest. ponytail: one behaviour walks to both kinds of cell.
    [[nodiscard]] int farmCell(int x, int y, int z) const {  // 1: a grown crop, 2: room to plant, 3: a crop to feed bone meal, 0: none
        const BlockRegistry& registry = blockRegistry();
        if (registry.type(level.block(x, y - 1, z)).name != "farmland") return 0;
        const Block b = level.block(x, y, z);
        if (registry.isAir(b)) return m.farmItems[0] + m.farmItems[1] + m.food[1] + m.food[2] + m.farmItems[4] + m.farmItems[5] > 0 ? 2 : 0;
        const std::string& name = registry.type(b).name;
        const int top = name == "beetroots" ? 3 : name == "wheat" || name == "carrots" || name == "potatoes" ? 7 : -1;
        const int age = std::atoi(std::string(registry.get(b, "age")).c_str());
        if (top >= 0 && age >= top) return 1;
        return top >= 0 && m.farmItems[3] > 0 ? 3 : 0;
    }
    bool farm() {
        if (!in.mobGriefing) return m.farmAt.reset(), false;
        const int bx = fl(m.x), by = fl(m.y + 0.5), bz = fl(m.z);
        if ((m.age + m.id) % 40 == 0) {
            m.farmland.clear();
            const BlockRegistry& registry = blockRegistry();
            for (int dy = -2; dy <= 2; ++dy) {
                for (int dz = -4; dz <= 4; ++dz) {
                    for (int dx = -4; dx <= 4; ++dx) {
                        if (m.farmland.size() < 32 && registry.type(level.block(bx + dx, by + dy, bz + dz)).name == "farmland") m.farmland.push_back({bx + dx, by + dy + 1, bz + dz});
                    }
                }
            }
        }
        if (m.jobSite && mobs.tickCount_ % 300 == m.id % 300 && m.food[0] <= 36) {  // (makeBread, at the composter)
            const auto& j = *m.jobSite;
            const double ex = j[0] + 0.5 - m.x, ey = j[1] + 0.5 - m.y, ez = j[2] + 0.5 - m.z;
            if (ex * ex + ey * ey + ez * ez < 3.0) {
                if (mobs.host_.compost) {
                    int lvl = mobs.host_.compost(j[0], j[1], j[2], nullptr);
                    int budget = 20;
                    for (int k = 0; k < 2 && lvl >= 0 && lvl < 7; ++k) {
                        static constexpr const char* kSeeds[2] = {"wheat_seeds", "beetroot_seeds"};
                        for (int n = std::min(m.farmItems[static_cast<std::size_t>(k)] - 10, budget); n > 0 && lvl >= 0 && lvl < 7; --n) {
                            --m.farmItems[static_cast<std::size_t>(k)];
                            --budget;
                            lvl = mobs.host_.compost(j[0], j[1], j[2], kSeeds[k]);
                        }
                    }
                }
                const int n = std::min(3, m.farmItems[2] / 3);
                m.farmItems[2] -= n * 3;
                m.food[0] += n;
            }
        }
        const auto next = [&] {
            if (m.farmCells.empty()) return m.farmAt.reset();
            const std::size_t k = static_cast<std::size_t>(mobs.randomInt(static_cast<int>(m.farmCells.size())));
            m.farmAt = m.farmCells[k];
        };
        if (!m.farmAt) {
            if (mobs.tickCount_ < m.farmNext || m.farmland.empty()) return false;
            m.farmCells.clear();
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dz = -1; dz <= 1; ++dz) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (farmCell(bx + dx, by + dy, bz + dz) != 0) m.farmCells.push_back({bx + dx, by + dy, bz + dz});
                    }
                }
            }
            next();
            if (!m.farmAt) return false;
            m.farmWorked = 0;
            m.farmNext = mobs.tickCount_;
        }
        if (++m.farmWorked >= 200) {
            m.farmAt.reset();
            m.farmNext = mobs.tickCount_ + 40;
            return false;
        }
        const std::array<int, 3> c = *m.farmAt;
        const double cx = c[0] + 0.5, cy = c[1] + 0.5, cz = c[2] + 0.5;
        lookAt(cx, cy, cz);
        if ((cx - m.x) * (cx - m.x) + (cy - m.y) * (cy - m.y) + (cz - m.z) * (cz - m.z) >= 1.0) {
            walkTo(cx, c[1], cz, 1.0f);
            return true;
        }
        stop();
        if (mobs.tickCount_ <= m.farmNext) return true;
        const int what = farmCell(c[0], c[1], c[2]);
        if (what == 1 && mobs.host_.villagerFarm) mobs.host_.villagerFarm(c[0], c[1], c[2], nullptr);
        if (what == 3 && mobs.host_.boneMeal && mobs.host_.boneMeal(c[0], c[1], c[2])) --m.farmItems[3];
        if (blockRegistry().isAir(level.block(c[0], c[1], c[2])) && farmCell(c[0], c[1], c[2]) == 2 && mobs.host_.villagerFarm) {
            int& seed = m.farmItems[0] > 0 ? m.farmItems[0] : m.farmItems[1] > 0 ? m.farmItems[1] : m.food[1] > 0 ? m.food[1] : m.food[2] > 0 ? m.food[2] : m.farmItems[4] > 0 ? m.farmItems[4] : m.farmItems[5];
            const char* crop = &seed == &m.farmItems[0] ? "wheat" : &seed == &m.farmItems[1] ? "beetroots" : &seed == &m.food[1] ? "carrots" : &seed == &m.food[2] ? "potatoes"
                             : &seed == &m.farmItems[4] ? "torchflower_crop" : "pitcher_crop";
            --seed;
            mobs.host_.villagerFarm(c[0], c[1], c[2], crop);
            if (mobs.host_.sound) mobs.host_.sound("item.crop.plant", c[0] + 0.5, c[1], c[2] + 0.5, 1.0f, 1.0f, false);
        }
        std::erase(m.farmCells, c);
        next();
        m.farmNext = mobs.tickCount_ + 20;
        return true;
    }
    // WanderingTrader's UseItemGoal: at night, when not invisible, it drinks a potion of invisibility (the sound, 40 ticks); by day, when
    // invisible, a bucket of milk takes it off.
    void traderDrinks() {
        const bool night = !isDay(in.dayTime);
        const bool invisible = m.effects.level("invisibility") >= 0;
        if (night && !invisible) {
            (void)m.effects.add(StatusEffect{"invisibility", 0, 9600, false});
            if (mobs.host_.sound) mobs.host_.sound("entity.wandering_trader.drink_potion", m.x, m.y, m.z, 1.0f, 1.0f, false);
        } else if (!night && invisible) {
            m.effects = StatusEffects{};
            if (mobs.host_.sound) mobs.host_.sound("entity.wandering_trader.drink_milk", m.x, m.y, m.z, 1.0f, 1.0f, false);
        }
    }

    void villager() {
        villagerDoor();
        const bool baby = m.growth < 0;
        const VillagerActivity act = villagerActivity(in.dayTime, baby);
        senseHostiles();
        if (fleeHostile()) return;
        if (m.panic > 0) {  // (hurt: it wakes and runs)
            wake();
            m.mate = 0;
            (void)panicking();
            return;
        }
        if (m.sleeping) {
            if (act == VillagerActivity::Rest && m.home) {
                stop();
                m.headYaw = m.headPitch = 0.0f;
                return;
            }
            wake();
        }
        if (act == VillagerActivity::Rest) {
            m.mate = 0;
            m.loveTimer = std::min(m.loveTimer, 0);
            if (m.home) {
                const auto& h = *m.home;
                const double hx = h[0] + 0.5, hz = h[2] + 0.5, ex = hx - m.x, ey = h[1] + 0.5 - m.y, ez = hz - m.z;
                if (ex * ex + ey * ey + ez * ez < 4.0) {
                    if (mobs.tickCount_ - m.wokenAt < 100 || (in.playerSleeping && in.bedHead == h)) {  // SleepInBed.checkExtraStartConditions
                        stop();
                        return;
                    }
                    if (!mobs.host_.setBedOccupied || mobs.host_.setBedOccupied(h[0], h[1], h[2], true)) {
                        stop();
                        m.sleeping = true;
                        m.x = m.xo = hx, m.z = m.zo = hz, m.y = m.yo = h[1] + 0.6875;
                        m.vx = m.vy = m.vz = 0.0;
                    } else {
                        m.home.reset();  // (the bed is gone)
                    }
                    return;
                }
                walkTo(hx, h[1], hz, 1.0f);
                lookAhead();
                return;
            }
            stop();
            lookAhead();
            return;
        }
        // GiveGiftToHero: with a hero near, now and then it walks up to five blocks and throws a present of its trade.
        if (in.playerHero && distSq < 256.0) {
            if (m.giftWait > 0) {
                --m.giftWait;
            } else {
                lookAt(in.player[0], in.playerEyeY, in.player[2]);
                if (distSq > 25.0) {
                    walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
                } else {
                    stop();
                    if (++m.giftTicks >= 20) {
                        const std::string who = baby ? "baby" : m.profession.empty() || m.profession == "nitwit" ? "unemployed" : m.profession;
                        const double len = std::max(1.0, std::sqrt(dx * dx + dz * dz));
                        if (mobs.host_.dropLoot) mobs.host_.dropLoot("gameplay/hero_of_the_village/" + who + "_gift", m.x + dx / len, m.eyeY() - 0.3, m.z + dz / len);
                        m.giftTicks = 0;
                        m.giftWait = 600 + mobs.randomInt(6001);
                    }
                }
                return;
            }
        } else {
            m.giftTicks = 0;
        }
        // The food, seeds and wheat it wants (Villager.WANTED_ITEMS), within 4 (looked for twice a second).
        if (mobs.host_.findItem && mobs.host_.takeItem && m.age % 10 == 0) {
            static constexpr const char* kFarmItems[6] = {"wheat_seeds", "beetroot_seeds", "wheat", "bone_meal", "torchflower_seeds", "pitcher_pod"};
            for (std::size_t i = 0; i < 10; ++i) {
                if (i == 7 && m.profession != "farmer") continue;  // (bone meal: a farmer's requested item)
                const auto item = mobs.host_.findItem(i < 4 ? kVillagerFoods[i] : kFarmItems[i - 4], m.x, m.y, m.z, 4.0);
                if (!item) continue;
                const double ix = (*item)[0] - m.x, iz = (*item)[2] - m.z;
                if (ix * ix + iz * iz < 1.0 && std::abs((*item)[1] - m.y) < 1.5) {
                    (i < 4 ? m.food[i] : m.farmItems[i - 4]) += mobs.host_.takeItem(static_cast<int>((*item)[3]));
                } else {
                    walkTo((*item)[0], (*item)[1], (*item)[2], 1.0f);
                    return;
                }
            }
        }
        if (m.workWait > 0) --m.workWait;
        if (act == VillagerActivity::Work && m.jobSite && m.workWait == 0) {  // WorkAtPoi: at its site, every 15 seconds at most and then one time in two
            const auto& j = *m.jobSite;
            const double ex = j[0] + 0.5 - m.x, ey = j[1] + 0.5 - m.y, ez = j[2] + 0.5 - m.z;
            if (ex * ex + ey * ey + ez * ez < 1.73 * 1.73) {
                m.workWait = 300;
                if (mobs.randomInt(2) == 0) {
                    lookAt(j[0] + 0.5, j[1] + 0.5, j[2] + 0.5);
                    if (mobs.host_.villagerWorks) mobs.host_.villagerWorks(m);
                    if (m.profession == "farmer") m.workWait = 1200;  // (then it is off to its field for a while)
                }
            } else if (m.profession == "farmer") {
                if (m.farmAt) m.farmAt.reset();
                walkTo(j[0] + 0.5, j[1], j[2] + 0.5, 1.0f);
                lookAhead();
                if (++m.jobCandidateTicks > 600) m.jobCandidateTicks = 0, m.workWait = 1200;  // (no way there: back to the field)
                return;
            }
        }
        if (act == VillagerActivity::Work && m.profession == "farmer" && farm()) return;
        if (act != VillagerActivity::Work) m.farmAt.reset();
        if (act != VillagerActivity::Rest && !m.jobSite && m.jobCandidate) {  // (GoToPotentialJobSite)
            const auto& j = *m.jobCandidate;
            walkTo(j[0] + 0.5, j[1], j[2] + 0.5, 1.0f);
            lookAhead();
            return;
        }
        if (act == VillagerActivity::Work && m.jobSite) {
            const auto& j = *m.jobSite;
            const double ex = j[0] + 0.5 - m.x, ez = j[2] + 0.5 - m.z;
            if (ex * ex + ez * ez > (m.workWait == 0 ? 2.3 : 9.0)) {
                walkTo(j[0] + 0.5, j[1], j[2] + 0.5, 1.0f);
                lookAhead();
                return;
            }
        }
        if (act == VillagerActivity::Meet && m.meetingPoint) {
            const auto& b = *m.meetingPoint;
            const double ex = b[0] + 0.5 - m.x, ez = b[2] + 0.5 - m.z;
            if (ex * ex + ez * ez > 16.0) {
                walkTo(b[0] + 0.5, b[1], b[2] + 0.5, 1.0f);
                lookAhead();
                return;
            }
        }
        // InteractWith / VillagerMakeLove (not while working).
        if (m.loveTimer < 0) ++m.loveTimer;
        Mob* o = m.mate != 0 ? mobs.find(m.mate) : nullptr;
        if (o != nullptr && (o->dead() || o->sleeping || std::string_view(o->species->id) != "villager" || std::abs(o->x - m.x) > 16.0 || std::abs(o->z - m.z) > 16.0)) o = nullptr;
        if (o == nullptr) m.mate = 0, m.loveTimer = std::min(m.loveTimer, 0);
        if (o != nullptr && o->mate == m.id && o->loveTimer > 0) {  // (its partner runs the love)
            stop();
            lookAt(o->x, o->eyeY(), o->z);
            return;
        }
        const auto willing = [](const Mob& v) { return v.growth == 0 && villagerFoodPoints(v) >= 12 && v.loveTimer >= 0; };
        if (o == nullptr && act != VillagerActivity::Work && mobs.randomInt(willing(m) ? 20 : 200) == 0) {
            double best = 8.0 * 8.0;
            for (Mob& v : mobs.mobs_) {
                if (&v == &m || v.dead() || v.sleeping || std::string_view(v.species->id) != "villager" || (v.mate != 0 && v.mate != m.id)) continue;
                if (willing(m) && !willing(v)) continue;
                const double d2 = (v.x - m.x) * (v.x - m.x) + (v.y - m.y) * (v.y - m.y) + (v.z - m.z) * (v.z - m.z);
                if (d2 < best) best = d2, o = &v;
            }
            if (o != nullptr) m.mate = o->id;
        }
        if (o != nullptr) {
            lookAt(o->x, o->eyeY(), o->z);
            const double d2 = (o->x - m.x) * (o->x - m.x) + (o->y - m.y) * (o->y - m.y) + (o->z - m.z) * (o->z - m.z);
            if (m.loveTimer > 0) {
                stop();
                if (--m.loveTimer > 0) return;
                if (d2 <= 5.0) {  // VillagerMakeLove.tryToGiveBirth
                    eatForBreeding(m);
                    eatForBreeding(*o);
                    const auto bed = mobs.host_.freeBed ? mobs.host_.freeBed(fl(m.x), fl(m.y), fl(m.z)) : std::nullopt;
                    if (bed) {
                        m.growth = o->growth = 6000;
                        // Villager.getBreedOffspring: the biome's kind half the time, else one parent's or the other's
                        const float roll = mobs.random();
                        const std::string variant = roll < 0.5f && mobs.host_.villagerTypeAt ? mobs.host_.villagerTypeAt(fl(m.x), fl(m.y), fl(m.z)) : roll < 0.75f ? m.variant : o->variant;
                        const std::array<int, 3> home = *bed;
                        mobs.pending_.push_back({"villager", m.x, m.y, m.z, 0, [variant, home](Mob& b) {
                                                     b.growth = -24000;
                                                     b.fitSize();
                                                     b.variant = variant;
                                                     b.home = home;
                                                 }});
                        if (mobs.host_.sound) mobs.host_.sound("entity.villager.celebrate", m.x, m.y, m.z, 1.0f, 1.5f, false);
                    }
                }
                m.mate = o->mate = 0;
                return;
            }
            if (d2 > 4.0) {
                walkTo(o->x, o->y, o->z, 1.0f);
                return;
            }
            meet(*o);
            if (willing(m) && willing(*o) && !baby) {
                m.loveTimer = 275 + mobs.randomInt(50);
                o->mate = m.id;
                return;
            }
            // TradeWithVillager: with food to spare (24 points or more) half of each food goes to one that wants more (under 12), or to anyone
            // from a farmer; a farmer with over 32 wheat throws half of it. (Thrown at the other's feet; it picks them up as villagers do.)
            if (mobs.host_.dropItem) {
                const auto give = [&](const char* id, int& count) {
                    const int half = count / 2;
                    if (half <= 0) return;
                    if (const auto item = itemRegistry().find(id)) mobs.host_.dropItem(ItemStack(*item, half), o->x, o->y + 0.5, o->z);
                    count -= half;
                };
                if (villagerFoodPoints(m) >= 24 && (m.profession == "farmer" || villagerFoodPoints(*o) < 12)) {
                    for (std::size_t i = 0; i < 4; ++i) give(kVillagerFoods[i], m.food[i]);
                }
                if (m.profession == "farmer" && m.farmItems[2] > 32) give("wheat", m.farmItems[2]);
            }
            m.mate = 0;
        }
        if (act == VillagerActivity::Work && m.jobSite && m.pathIndex >= m.path.size() && mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {  // (StrollAroundPoi)
            const auto& j = *m.jobSite;
            --mobs.pathBudget_;
            std::array<int, 3> goal{j[0] + mobs.randomInt(9) - 4, j[1], j[2] + mobs.randomInt(9) - 4};
            if (!m.farmland.empty() && mobs.randomInt(2) == 0) goal = m.farmland[static_cast<std::size_t>(mobs.randomInt(static_cast<int>(m.farmland.size())))];  // (StrollToPoiList: the farmland)
            m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, goal, m.width, m.height, 200, false, opensDoors(), snowWalk());
            m.pathIndex = 0;
        }
        wander();
    }

    // CopperGolemAi's transport (TransportItemsBetweenContainers): an empty golem takes up to 16 of the first stack from the nearest copper
    // chest that holds something; one carrying a stack puts it into the nearest chest. It searches every second, and at the chest it does the
    // take or put at once, then waits 60 ticks. ponytail: no queuing behind another golem, no 60-tick lid opening or sound, no visited or
    // unreachable chests, a full chest is tried again; what it carries is not drawn, saved or dropped.
    void copperGolem() {
        if (m.transportCooldown > 0) --m.transportCooldown;
        if (m.transportCooldown == 0 && mobs.host_.findChest && mobs.host_.takeFromChest && mobs.host_.putInChest) {
            if (!m.chestTarget && m.age % 20 == 0) m.chestTarget = mobs.host_.findChest(m.x, m.y, m.z, m.carried.isEmpty(), m.fullChests);
            if (m.chestTarget) {
                const auto c = *m.chestTarget;
                const double ex = c[0] + 0.5 - m.x, ez = c[2] + 0.5 - m.z;
                if (ex * ex + ez * ez > 2.25 || std::abs(c[1] - m.y) > 1.5) {  // (within 1.5 blocks of it)
                    m.transportAt = 0;
                    walkTo(c[0] + 0.5, c[1], c[2] + 0.5, 1.0f);
                    return;
                }
                stop();
                if (++m.transportAt < 60) return;  // (it stands at the chest a second first)
                m.transportAt = 0;
                if (m.carried.isEmpty()) {
                    m.carried = mobs.host_.takeFromChest(c[0], c[1], c[2]);
                    m.fullChests.clear();
                } else {
                    mobs.host_.putInChest(c[0], c[1], c[2], m.carried);
                    if (m.carried.isEmpty()) m.fullChests.clear();
                    else m.fullChests.push_back(c);  // (it would not take the rest: another chest next time)
                }
                m.chestTarget.reset();
                m.transportCooldown = 60;
                return;
            }
        }
        passive();
    }

    // BreedGoal: in love, it goes to the nearest adult of its kind that is in love too (within 8 blocks); three seconds beside it and there is a baby.
    // (The horse family: tamed and at full health (AbstractHorse.canParent); a horse and a donkey make a mule.) `go`: how a swimmer or a flyer gets there.
    bool breedGoal(const std::function<void(const Mob&)>& go = {}) {
        if (m.inLove <= 0) return false;
        Mob* mate = nullptr;
        double best = 64.0;
        for (Mob& o : mobs.mobs_) {
            if (&o == &m || o.dead() || !canMate(m, o) || o.inLove <= 0 || o.growth != 0) continue;
            const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
            if (d < best) best = d, mate = &o;
        }
        if (mate == nullptr) return false;
        lookAt(mate->x, mate->eyeY(), mate->z);
        if (go) go(*mate);
        else walkTo(mate->x, mate->y, mate->z, 1.0f);
        if (best < 9.0 && ++m.breedTimer >= 60) mobs.breed(m, *mate);
        return true;
    }

    // CamelAi.RandomSitting: now and then, 20 seconds or more after the last time, one with nobody at the reins sits down or gets up.
    bool camelRests() {
        if (m.poseTicks >= 400 && m.pathIndex >= m.path.size() && m.onGround && !m.inWater && m.leash == 0 && mobs.randomInt(150) == 0) mobs.camelPose(m, !m.camelSits);
        if (!camelStays(m)) return false;
        stop();
        idleLook(6.0);
        return true;
    }

    void passive() {
        const std::string_view id = sp().id;
        if (id == "armadillo") {
            shedScute();
            if (rollUp()) return;
        }
        if (id == "frog" && m.tongue > 0) --m.tongue;
        if (m.leaping && (m.onGround || m.inWater || m.inLava)) landLeap(id == "goat");  // (whatever it does next)
        if (id == "fox" && foxSleep()) return;
        if (panicking()) return;
        if (camelKind(id) && camelRests()) return;
        if (id == "panda" && m.angry > 0) return hostile();  // (PandaHurtByTargetGoal: once its panic is over it turns on who hit it)
        if (id == "panda" && panda()) return;
        if (id == "fox" && foxAvoid()) return;
        if (isLlama(sp().id) && llama()) return;
        if (breedGoal()) return;
        if (id == "turtle" && turtleHome()) return;
        if (id == "strider" && m.cold && striderToLava()) return;
        if ((id == "frog" || id == "turtle") && layEggs(id == "frog")) return;
        // TemptGoal: a player within ten blocks holding its food draws it near (to two and a half blocks).
        if (!in.playerHolding.empty() && isFoodOf(sp().id, in.playerHolding) && distSq < 100.0) {
            if (id == "cat" && !m.tamed && m.age % 100 == 0) mobs.sayAs(m, mobSound(m, "beg_for_food"), false);  // (Cat.tick)
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            if (distSq > 6.25) walkTo(in.player[0], in.player[1], in.player[2], std::string(sp().id) == "cow" ? 1.25f : std::string(sp().id) == "pig" ? 1.2f : std::string(sp().id) == "sheep" ? 1.1f : 1.0f);
            else stop();
            return;
        }
        // NonTameRandomTargetGoal / NearestAttackableTargetGoal: a fox hunts chickens, rabbits and fish, a cat rabbits, an ocelot chickens
        // (each baby turtles too); the search is one tick in ten (MobBrain::mobTarget).
        if (m.growth >= 0 && id == "fox" && foxStalk()) return;
        if (m.growth >= 0 && (id == "fox" || id == "cat" || id == "ocelot") && fightMobs()) return;
        if (id == "fox" && foxItems()) return;
        if (sp().id == std::string_view("rabbit") && raidGarden()) return;
        if (sp().id == std::string_view("goat") && !m.leaping && m.leapCrouch == 0 && ram()) return;
        if (sp().id == std::string_view("frog") && !m.leaping && m.leapCrouch == 0 && frogEats()) return;
        if ((id == "goat" || id == "frog") && leap(id == "goat")) return;
        if (sp().id == std::string_view("sniffer") && dig()) return;
        // FollowParentGoal: a baby keeps within three blocks of the nearest adult of its kind (within 8 across, 4 up and down; looked for
        // every 10 ticks). ponytail: between looks it follows its path at 1.0, not the goal's 1.1 (1.25 for a calf).
        if (m.growth < 0 && m.age % 10 == 0) {
            const Mob* parent = nullptr;
            double best = 64.0;
            for (const Mob& o : mobs.mobs_) {
                if (o.species != m.species || o.dead() || o.growth < 0 || std::abs(o.y - m.y) > 4.0) continue;
                const double d = (o.x - m.x) * (o.x - m.x) + (o.z - m.z) * (o.z - m.z);
                if (d < best) best = d, parent = &o;
            }
            if (parent != nullptr && best >= 9.0) walkTo(parent->x, parent->y, parent->z, sp().id == std::string_view("cow") || sp().id == std::string_view("mooshroom") ? 1.25f : 1.1f);
        }
        if (m.pathIndex < m.path.size()) {
            follow(1.0f);
            if (++m.stuckTimer > 100) stop();
        } else {
            m.stuckTimer = 0;
            // RandomStrollGoal: now and then one random place within ten blocks.
            if (mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {
                const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
                if (level.isLoaded(tx, tz)) {
                    --mobs.pathBudget_;
                    m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, {tx, fl(m.y), tz}, m.width, m.height, 200, false, opensDoors(), snowWalk());
                    m.pathIndex = 0;
                    m.pathGoal = {tx, fl(m.y), tz};
                }
            }
        }
        idleLook(6.0);
        // EatBlockGoal (a sheep): now and then it eats the grass it stands on; a shorn one grows its wool back, a lamb grows a minute
        if (std::string(sp().id) == "sheep" && mobs.randomInt(m.growth < 0 ? 50 : 1000) == 0 && mobs.host_.eatGrass && mobs.host_.eatGrass(fl(m.x), fl(m.y), fl(m.z))) {
            m.sheared = false;
            if (m.growth < 0) m.growth = std::min(0, m.growth + 60 * 20);
        }
        if (has(kMobLaysEggs) && --m.eggTimer <= 0) {
            m.eggTimer = 6000 + mobs.randomInt(6000);
            if (mobs.host_.sound) mobs.host_.sound("entity.chicken.egg", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
            const auto egg = itemRegistry().find(m.variant == "warm" ? "brown_egg" : m.variant == "cold" ? "blue_egg" : "egg");  // (ChickenVariant's egg)
            if (egg && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*egg, 1), m.x, m.y + 0.1, m.z);
        }
    }

    // ---- who it hunts ----
    bool wantsPlayer() {
        if (!in.playerTargetable || in.difficulty == 0) return false;
        const float follow = sp().follow;
        if (distSq > static_cast<double>(follow) * static_cast<double>(follow)) return false;
        if (m.angry > 0) return true;
        if (std::string_view(sp().id) == "piglin" && (in.playerWearsGold || m.admire > 0)) return false;  // (PiglinAi.isWearingSafeArmor)
        if (has(kMobAngryWhenLookedAt)) {  // EnderMan.isLookingAtMe: the player's view is on its head and it can be seen
            const double ddx = m.x - in.player[0], ddy = m.eyeY() - in.playerEyeY, ddz = m.z - in.player[2];
            const double length = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
            if (length < 1.0e-6) return false;
            const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees), pitchRad = static_cast<double>(in.playerPitch) / static_cast<double>(kDegrees);
            const double lx = -std::sin(yawRad) * std::cos(pitchRad), ly = -std::sin(pitchRad), lz = std::cos(yawRad) * std::cos(pitchRad);
            const double dot = (lx * ddx + ly * ddy + lz * ddz) / length;
            if (dot > 1.0 - 0.025 / length && canSeePlayer()) {
                if (mobs.host_.sound) mobs.host_.sound("entity.enderman.stare", m.x, m.eyeY(), m.z, 2.5f, 1.0f, true);
                m.angry = 600;
                return true;
            }
            return false;
        }
        if (std::string_view(sp().id) == "polar_bear" && m.growth >= 0) {  // PolarBearAttackPlayersGoal: an adult with a cub within 8 (4 up or down)
            for (const Mob& o : mobs.mobs_) {
                if (o.species == m.species && o.growth < 0 && !o.dead() && std::abs(o.x - m.x) < 8.0 && std::abs(o.z - m.z) < 8.0 && std::abs(o.y - m.y) < 4.0)
                    return m.target != 0 || canSeePlayer();
            }
        }
        if (has(kMobAngryWhenHurt)) return false;
        if (has(kMobNeutralInDaylight)) {  // a spider only hunts where it is dim (or once it was hit)
            int sky = 0, block = 0;
            if (mobs.host_.light) mobs.host_.light(fl(m.x), fl(m.y + 0.5), fl(m.z), sky, block);
            const float brightness = static_cast<float>(std::max(block, static_cast<int>(std::max(0.0f, static_cast<float>(sky) - in.darkSteps)))) / 15.0f;
            if (brightness > 0.5f && mobs.randomInt(100) != 0) return false;
        }
        return m.target != 0 || canSeePlayer();
    }

    // ---- hostile and neutral ----
    // TamableAnimal: sitting (SitWhenOrderedToGoal) it stays; a wolf goes for the mob it was set on (MeleeAttackGoal); otherwise it
    // follows the player from ten blocks off to two (FollowOwnerGoal), and from twelve it is put beside them (teleportToOwner).
    void pet() {
        if (m.sitting) {
            stop();
            return;
        }
        if (m.targetMob != 0) {
            Mob* t = mobs.find(m.targetMob);
            if (t == nullptr || t->dead() || std::abs(t->x - m.x) > 24.0 || std::abs(t->z - m.z) > 24.0) {
                m.targetMob = 0;
            } else {
                lookAt(t->x, t->eyeY(), t->z);
                walkTo(t->x, t->y, t->z, 1.0f);
                if (m.attackCooldown > 0) --m.attackCooldown;
                if (m.attackCooldown <= 0 && canHit(*t)) {
                    m.attackCooldown = 20;
                    mobs.hurt(t->id, sp().attack, m.x, m.z, 0.4f, false, false, m.id);
                }
                return;
            }
        }
        const double dist = std::sqrt(distSq);
        if (in.playerSleeping && dist < 10.0 && std::string_view(sp().id) == "cat") {  // CatRelaxOnOwnerGoal: to the foot of the bed, where it settles and lies down
            const auto& bed = in.bedFoot;
            const bool taken = std::any_of(mobs.mobs_.begin(), mobs.mobs_.end(), [&](const Mob& o) { return o.id != m.id && (o.lying || o.bedTicks > 0) && std::abs(o.x - bed[0] - 0.5) < 2.0 && std::abs(o.z - bed[2] - 0.5) < 2.0 && std::abs(o.y - bed[1]) < 2.0; });
            if (!taken) {
                const double ex = bed[0] + 0.5 - m.x, ey = bed[1] + 0.5 - m.y, ez = bed[2] + 0.5 - m.z;
                m.lying = false;
                if (ex * ex + ey * ey + ez * ez >= 2.5) {
                    m.bedTicks = 0;
                    walkTo(bed[0] + 0.5, bed[1] + 1.0, bed[2] + 0.5, 1.1f);
                } else {
                    stop();
                    m.lying = ++m.bedTicks > 16;
                    if (!m.lying) lookAt(in.player[0], in.playerEyeY, in.player[2], 45.0f);
                }
                return;
            }
        }
        if (dist >= 12.0 && in.playerTargetable) {
            for (int i = 0; i < 10; ++i) {  // a free spot near the player (two to three blocks away)
                const int tx = fl(in.player[0]) + mobs.randomInt(7) - 3, tz = fl(in.player[2]) + mobs.randomInt(7) - 3;
                if (std::abs(tx - fl(in.player[0])) < 2 && std::abs(tz - fl(in.player[2])) < 2) continue;
                const int ty = fl(in.player[1]);
                if (!mobBlocks(level.block(tx, ty - 1, tz)) || mobBlocks(level.block(tx, ty, tz)) || mobBlocks(level.block(tx, ty + 1, tz))) continue;
                m.x = m.xo = tx + 0.5;
                m.y = m.yo = ty;
                m.z = m.zo = tz + 0.5;
                stop();
                return;
            }
        }
        if (dist > 10.0 || (dist > 2.0 && m.pathIndex < m.path.size())) {
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
            return;
        }
        if (dist <= 2.0) stop();
        wander();
    }

    // Slime: SlimeMoveControl hops (a new one every 10 to 30 ticks, a third of that when it chases), turning towards the player when it
    // has them (SlimeAttackGoal) or to a new way now and then (SlimeRandomDirectionGoal); it hurts by touching (Slime.dealDamage).
    // SulfurCube: a lit fuse counts down and blows the cube up (SulfurCube.tickFuse: power 3, blocks broken; the cube goes with no drop and no
    // split, as a fish in a bucket does). An adult with nothing inside turns to the swallowable item it is after (SearchForItemsGoal, within 8)
    // and takes it in on touching it (pickUpItem: one of the stack, the rest lies there). A held block keeps it still, squared to a quarter turn.
    // ponytail: it steers by turning only, with its hops left to the wander.
    bool sulfurCube() {
        if (m.heldTicks > 0) --m.heldTicks;  // (the pickup timer a shear sets: 100 ticks, no swallowing meanwhile)
        if (m.cartFuse > 0) --m.cartFuse;
        if (m.cartFuse == 0) {  // (the fuse runs out on this tick)
            m.cartFuse = -1;
            const CubeKind* kind = mobs.cubeKind(m);
            const float blast = kind != nullptr && kind->blast > 0.0f ? kind->blast : 3.0f;
            m.health = 0.0f;  // (dead first, so its own blast does not hurt it; gone with no drop and no split, as a bucketed fish is)
            m.deathTime = 100;
            if (mobs.host_.explode) mobs.host_.explode(m.x, m.y + 0.0625, m.z, blast, in.mobGriefing, false);
            return true;
        }
        if (const CubeKind* kind = mobs.cubeKind(m)) {
            if (kind->blast > 0.0f && m.cartFuse < 0 && (m.burn > 0 || (mobs.host_.powered && mobs.host_.powered(fl(m.x), fl(m.y), fl(m.z))))) (void)mobs.primeCube(m, false);
            if (kind->freezes && m.onGround && mobs.host_.setBlock && (m.age % 10 == 0 || fl(m.x) != fl(m.xo) || fl(m.z) != fl(m.zo))) {  // (as Frost Walker's boots: the still water round it, 3 across)
                static const auto ice = blockRegistry().find("frosted_ice");
                const int y = fl(m.y) - 1;
                for (const auto& [x, z] : frostWalkerCells(m.x, m.z, 1)) {
                    const Block b = level.block(x, y, z);
                    if (!ice || blockRegistry().type(b).name != "water" || blockRegistry().state(b).fluidLevel != 0 || !blockRegistry().isAir(level.block(x, y + 1, z))) continue;
                    if (!mobs.occupied({static_cast<double>(x), static_cast<double>(y), static_cast<double>(z), x + 1.0, y + 1.0, z + 1.0})) mobs.host_.setBlock(x, y, z, *ice);
                }
            }
        }
        if (!m.body.isEmpty()) {
            m.moveSpeed = 0.0f;
            m.wantsJump = false;
            m.yaw = std::round(m.yaw / 90.0f) * 90.0f;
            return true;
        }
        if (m.growth < 0 || m.heldTicks > 0 || !in.mobGriefing || !mobs.host_.findItem || !mobs.host_.grabItem) return false;
        const auto at = mobs.host_.findItem("#sulfur_cube_swallowable", m.x, m.y, m.z, 8.0);
        if (!at) return false;
        const double ex = (*at)[0] - m.x, ez = (*at)[2] - m.z;
        if (ex * ex + ez * ez >= 1.5) {
            turnBody(yawTo(ex, ez), 10.0f);
            return false;
        }
        ItemStack s = mobs.host_.grabItem(static_cast<int>((*at)[3]));
        if (s.isEmpty()) return false;
        if (s.count > 1 && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(s.item, s.count - 1), m.x, m.y + 0.2, m.z);
        s.count = 1;
        m.body = s;
        mobs.tell("thrown_item_picked_up_by_entity", m, s.type().name);
        if (mobs.host_.sound) mobs.host_.sound("entity.sulfur_cube.absorb", m.x, m.y, m.z, 1.0f, 1.0f, false);
        return true;
    }

    void slime() {
        const bool sulfur = std::string_view(sp().id) == "sulfur_cube";
        if (sulfur && sulfurCube()) return;
        // (SulfurCubeTemptGoal: within 8 blocks, a player holding a slime ball. ponytail: Horizon also takes whatever an adult can swallow)
        const bool wants = sulfur ? in.playerTargetable && in.playerHolding == "slime_ball" && distSq <= 64.0 : wantsPlayer();
        if (wants) m.target = 1;
        else if (m.target != 0 && (distSq > 16.0 * 16.0 || !in.playerTargetable)) m.target = 0;
        const bool magma = has(kMobFireImmune);
        if (m.target != 0) {
            turnBody(yawTo(dx, dz), 10.0f);
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else if (mobs.randomInt(m.wanderTimer > 0 ? 1000 : 1) == 0 && --m.wanderTimer <= 0) {
            m.wanderTimer = 40 + mobs.randomInt(60);
            m.yaw = static_cast<float>(mobs.randomInt(360));
        }
        const float speed = (0.2f + 0.1f * static_cast<float>(m.size)) / sp().speed;  // (its speed attribute, by size)
        if (m.onGround) {
            if (--m.jumpDelay <= 0) {
                m.jumpDelay = mobs.randomInt(20) + 10;
                if (m.target != 0) m.jumpDelay /= 3;
                m.wantsJump = true;
                m.moveSpeed = speed;
                if (magma) m.vy = 0.42 + 0.1 * m.size;  // MagmaCube.jumpFromGround: higher by its size
                if (mobs.host_.sound) mobs.host_.sound(sulfur ? mobSound(m, "jump") : magma ? std::string("entity.magma_cube.jump") : std::string(m.size > 1 ? "entity.slime.jump" : "entity.slime.jump_small"), m.x, m.y, m.z, 0.4f * m.size, 1.0f, !sulfur);
            }
        } else {
            m.moveSpeed = speed;
        }
        // Slime.dealDamage: touching the player (the smallest slime does no harm; a magma cube always does, 2 more)
        if (!sulfur && (m.size > 1 || magma) && m.attackCooldown <= 0 && in.playerTargetable) {
            if (canHitPlayer()) {
                m.attackCooldown = 10;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(static_cast<float>(m.size) + (magma ? 2.0f : 0.0f), in.difficulty), m.x, m.z, 0.4f);
                mobs.ownerFight(m.id);
            }
        }
        if (m.attackCooldown > 0) --m.attackCooldown;
    }

    // The mobs a hostile one goes for when it has no player to (NearestAttackableTargetGoal): zombies, drowned, illagers and ravagers the
    // villagers, wandering traders and iron golems; skeletons the iron golems; and whatever hit it (HurtByTargetGoal, Mob.targetMob from
    // Mobs::hurt). Looked for one tick in ten. ponytail: no line of sight asked for.
    bool zombieKind() const {
        const std::string_view id = sp().id;
        return id == "zombie" || id == "husk" || id == "drowned" || id == "zombie_villager" || id == "frostbite";
    }
    bool fightMobs() {
        Mob* t = mobTarget();
        if (t == nullptr) return false;
        strike(*t, zombieKind());
        return true;
    }
    Mob* mobTarget() {
        const std::string_view id = sp().id;
        const bool zombie = zombieKind();
        const bool raider = id == "vindicator" || id == "pillager" || id == "ravager" || id == "evoker";
        const bool skeleton = id == "skeleton" || id == "stray" || id == "bogged" || id == "wither_skeleton";
        const bool zoglin = id == "zoglin";  // (Zoglin.isTargetable: any living thing but a zoglin or a creeper)
        const bool hunter = id == "wolf" || id == "fox" || id == "cat" || id == "ocelot";
        const double reach2 = static_cast<double>(sp().follow) * static_cast<double>(sp().follow);
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && (t->dead() || (t->x - m.x) * (t->x - m.x) + (t->z - m.z) * (t->z - m.z) > reach2 * 1.2)) t = nullptr;
        if (t == nullptr) {
            m.targetMob = 0;
            if ((!zombie && !raider && !skeleton && !zoglin && !hunter) || mobs.randomInt(10) != 0) return nullptr;
            double best = reach2;
            for (Mob& o : mobs.mobs_) {
                const std::string_view oid = o.species->id;
                const bool villager = oid == "villager" || oid == "wandering_trader";
                if (o.dead() || &o == &m) continue;
                if (hunter) {
                    if (!isPrey(id, o)) continue;
                } else if (zoglin ? (oid == "zoglin" || oid == "creeper" || (o.species->traits & (kMobCart | kMobBoat | kMobCushion | kMobCrystal)) != 0)
                           : !(oid == "iron_golem" || (villager && !skeleton))) continue;
                const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                if (d < best) best = d, t = &o;
            }
            if (t == nullptr) return nullptr;
            m.targetMob = t->id;
        }
        return t;
    }

    // The effects a blow or a shot gives (CaveSpider / WitherSkeleton / Husk.doHurtTarget: poison 7 s on normal and 15 on hard, wither
    // 10 s, hunger 7 s times the effective difficulty with an empty hand; Stray / Bogged.getArrow: slowness 30 s, poison 5 s on the arrow).
    StatusEffect blowEffect() const {
        const std::string_view id = sp().id;
        if (id == "cave_spider" && in.difficulty >= 2) return {"poison", 0, in.difficulty >= 3 ? 300 : 140, true};
        if (id == "wither_skeleton") return {"wither", 0, 200, true};
        if (id == "frostbite") return {"freezing", 0, 60, true};
        if (id == "husk" && m.mainHand.empty()) return {"hunger", 0, 140 * static_cast<int>(mobs.effectiveDifficulty(m.x, m.z)), true};
        return {};
    }
    StatusEffect arrowEffect() const {
        const std::string_view id = sp().id;
        if (id == "stray") return {"slowness", 0, 600, true};
        if (id == "bogged") return {"poison", 0, 100, true};
        if (id == "parched") return {"weakness", 0, 600, true};
        return {};
    }
    void blowEffects(int target) {  // (target 0: the player)
        const StatusEffect e = blowEffect();
        if (e.id.empty() || e.duration <= 0) return;
        if (target != 0) (void)mobs.addEffect(target, e);
        else if (mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer(e.id, e.amplifier, e.duration);
    }
    // Strength and weakness on the attack damage attribute: +3 and -4 a level.
    float effectAttack() const {
        float bonus = m.attackBonus;
        if (const int s = m.effects.level("strength"); s >= 0) bonus += 3.0f * static_cast<float>(s + 1);
        if (const int s = m.effects.level("weakness"); s >= 0) bonus -= 4.0f * static_cast<float>(s + 1);
        return bonus;
    }

    // RangedZombie.shouldDoRangedAttack and RangedAttackGoal, for a frostbite with an ice ball: from 5 blocks off (3 once it has begun) up to
    // 16, or at one out of its reach that no path leads to, it walks on and throws one every 1 to 2 seconds the farther the longer (easy:
    // 3; hard: 0.75 to 1.5), at a third of the target's height, 1.6 fast. False: it goes for a blow.
    bool throwIce(double tx, double ty, double tz, float height, bool near, bool sees) {
        const double ex = tx - m.x, ez = tz - m.z, up = ty - m.y, d2 = ex * ex + up * up + ez * ez;
        const bool stranded = !m.path.empty() && (std::abs(m.path.back()[0] - fl(tx)) > 1 || std::abs(m.path.back()[1] - fl(ty)) > 1 || std::abs(m.path.back()[2] - fl(tz)) > 1);
        if (m.mainHand != "ice_ball" || d2 > 16.0 * 16.0 || (d2 < (m.throwing ? 9.0 : 25.0) && (near || !stranded))) {
            if (m.throwing) m.throwing = false, m.shootCooldown = 0;
            return false;
        }
        m.throwing = true;
        walkTo(tx, ty, tz, 1.0f);
        const float from = in.difficulty == 1 ? 60.0f : in.difficulty >= 3 ? 15.0f : 20.0f, to = in.difficulty == 1 ? 60.0f : in.difficulty >= 3 ? 30.0f : 40.0f;
        const int wait = static_cast<int>(from + (to - from) * static_cast<float>(std::sqrt(d2)) / 16.0f);
        if (m.shootCooldown <= 0) {
            m.shootCooldown = wait;
        } else if (--m.shootCooldown == 0 && sees) {
            m.shootCooldown = wait;
            m.armSwing = 6;
            const double sy = m.eyeY() - 0.1, ey = ty + static_cast<double>(height) / 3.0 - sy + std::sqrt(ex * ex + ez * ez) * 0.12;
            const double len = std::max(1.0e-6, std::sqrt(ex * ex + ey * ey + ez * ez));
            const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15 * 0.0075 * (14.0 - in.difficulty * 4.0); };
            mobs.shoot(Projectile::Kind::IceBall, m.x, sy, m.z, (ex / len + gauss()) * 1.6, (ey / len + gauss()) * 1.6, (ez / len + gauss()) * 1.6, 0.0f, m.id);
            if (mobs.host_.sound) mobs.host_.sound("entity.frostbite.throw", m.x, m.y, m.z, 1.0f, 0.4f / (mobs.random() * 0.4f + 0.8f), true);
        }
        return true;
    }

    // At a mob: an archer (or a crossbow holder) shoots from up to 15 blocks (AbstractSkeleton.performRangedAttack: at a third of its
    // height, a fifth of the distance higher), the rest chase it and hit (MeleeAttackGoal: mob damage is not scaled by the difficulty).
    // A villager a zombie kills on normal (one in two) or hard turns into a zombie villager (Zombie.killedEntity).
    // The ticks from one blow to the next (MeleeAttackGoal; MeleeAttack.create in HoglinAi and Zoglin).
    [[nodiscard]] int blowWait() const {
        const std::string_view id = sp().id;
        return id == "frostbite" ? 30 : id == "hoglin" || id == "zoglin" ? (m.growth < 0 ? 15 : 40) : 20;
    }

    void strike(Mob& t, bool zombie) {
        lookAt(t.x, t.eyeY(), t.z);
        if (m.attackCooldown > 0) --m.attackCooldown;
        const double ex = t.x - m.x, ey = t.y + static_cast<double>(t.height) / 3.0 - (m.eyeY() - 0.1), ez = t.z - m.z;
        const double flat2 = ex * ex + ez * ez;
        const int target = t.id;
        if (std::string_view(sp().id) == "illusioner" && illusionerSpell(target)) return;
        if (has(kMobArcher) || m.mainHand == "crossbow") {
            if (flat2 > 14.0 * 14.0) {
                walkTo(t.x, t.y, t.z, 1.0f);
            } else {
                stop();
                turnBody(yawTo(ex, ez), 30.0f);
            }
            if (m.shootCooldown > 0) --m.shootCooldown;
            if (flat2 < 15.0 * 15.0 && m.shootCooldown <= 0) {
                m.shootCooldown = in.difficulty >= 3 ? 20 : 40;
                const double dirY = ey + std::sqrt(flat2) * 0.2, len = std::sqrt(flat2 + dirY * dirY);
                if (len > 1.0e-6) {
                    const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15 * 0.0075 * (14.0 - in.difficulty * 4.0); };
                    mobs.shoot(Projectile::Kind::Arrow, m.x, m.eyeY() - 0.1, m.z, (ex / len + gauss()) * 1.6, (dirY / len + gauss()) * 1.6, (ez / len + gauss()) * 1.6, 2.0f, m.id);
                    mobs.lastShot().effect = arrowEffect();
                    mobs.lastShot().crossbow = m.mainHand == "crossbow";
                    if (mobs.host_.sound) mobs.host_.sound(m.mainHand == "crossbow" ? "item.crossbow.shoot" : "entity.skeleton.shoot", m.x, m.eyeY(), m.z, 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f), true);
                }
            }
            return;
        }
        if (throwIce(t.x, t.y, t.z, t.height, reaches(t.box()), m.mainHand == "ice_ball" && lineClear(level, m.x, m.eyeY(), m.z, t.x, t.eyeY(), t.z))) return;
        walkTo(t.x, t.y, t.z, 1.0f);
        if (m.attackCooldown > 0 || !canHit(t)) return;
        m.attackCooldown = blowWait();
        m.armSwing = 6;
        const bool villager = std::string_view(t.species->id) == "villager";
        if (villager) callGolem(t);
        if (mobs.hurt(target, std::max(0.0f, static_cast<float>(wornValue(m, Attribute::AttackDamage, sp().attack)) + effectAttack()), m.x, m.z, 0.4f, false, false, m.id)) blowEffects(target);
        if (Mob* hit = mobs.find(target); hit != nullptr && hit->dead() && zombie && villager && (in.difficulty >= 3 || (in.difficulty == 2 && mobs.randomInt(2) == 0))) {
            hit->deathTime = 100;  // (gone at once: the zombie villager stands in its place, with its profession, kind, level, offers and gossip)
            mobs.pending_.push_back({"zombie_villager", hit->x, hit->y, hit->z, 0, [v = *hit](Mob& z) {
                                         z.profession = v.profession, z.variant = v.variant, z.villagerLevel = v.villagerLevel, z.villagerXp = v.villagerXp;
                                         z.trades = v.trades, z.gossip = v.gossip;
                                         if (v.growth < 0) z.growth = -24000, z.fitSize();
                                     }});
            if (mobs.host_.sound) mobs.host_.sound("entity.zombie.infect", m.x, m.y, m.z, 2.0f, 1.0f, true);
        }
    }

    // Villager.spawnGolemIfNeeded from VillagerPanicTrigger: a villager under attack with no iron golem about (GolemSensor: within 16) and
    // three villagers within 10 (it among them) that want one makes an iron golem on the ground within 8 (6 up or down; SpawnUtil, ten
    // tries, not on leaves); villagers gossiping call one with five about. ponytail: the 600-tick memory of a golem seen is "one is about now".
    void callGolem(const Mob& v, int wanted = 3) {
        int villagers = 0;
        for (const Mob& o : mobs.mobs_) {
            if (o.dead()) continue;
            const double ox = o.x - v.x, oy = o.y - v.y, oz = o.z - v.z;
            const std::string_view oid = o.species->id;
            if (oid == "iron_golem" && ox * ox + oz * oz < 16.0 * 16.0 && std::abs(oy) < 16.0) return;
            if (oid == "villager" && std::abs(ox) <= 10.0 && std::abs(oy) <= 10.0 && std::abs(oz) <= 10.0) ++villagers;
        }
        if (villagers < wanted) return;
        for (const Mobs::Pending& p : mobs.pending_) {
            if (p.type == "iron_golem") return;
        }
        const BlockRegistry& registry = blockRegistry();
        for (int attempt = 0; attempt < 10; ++attempt) {
            const int x = fl(v.x) + mobs.randomInt(17) - 8, z = fl(v.z) + mobs.randomInt(17) - 8;
            if (!level.isLoaded(x, z)) continue;
            for (int y = fl(v.y) + 6; y >= fl(v.y) - 6; --y) {
                const Block below = level.block(x, y - 1, z);
                if (!mobBlocks(below) || registry.type(below).name.ends_with("_leaves")) continue;
                if (mobBlocks(level.block(x, y, z)) || mobBlocks(level.block(x, y + 1, z)) || mobBlocks(level.block(x, y + 2, z))) continue;
                mobs.pending_.push_back({"iron_golem", x + 0.5, static_cast<double>(y), z + 0.5});
                return;
            }
        }
    }

    // IronGolem: goes for the monsters within 16 but creepers (NearestAttackableTargetGoal<Mob>, one tick in five) and for a player who hit
    // it while it is angry (NeutralMob, 20 to 39 s); a blow of 7.5 to 21.5 (half its damage plus up to all of it) that throws the target up
    // (IronGolem.doHurtTarget; the arms swing up for the ten ticks after: attackCooldown above 10, MobRenderer); otherwise it strolls.
    // It patrols the villagers (patrol) and turns on a player the village hates (DefendVillageTargetGoal).
    // GolemRandomStrollInVillageGoal / MoveBackToVillageGoal: an iron golem strolls to a spot within 5 of a villager within 32 now and
    // then (a village golem keeps to its village), else wanders as any mob.
    void patrol() {
        if (m.pathIndex >= m.path.size() && mobs.randomInt(240) == 0 && mobs.pathBudget_ > 0) {
            std::vector<const Mob*> near;
            for (const Mob& o : mobs.mobs_) {
                if (!o.dead() && std::string_view(o.species->id) == "villager" && (o.x - m.x) * (o.x - m.x) + (o.z - m.z) * (o.z - m.z) < 32.0 * 32.0) near.push_back(&o);
            }
            if (!near.empty()) {
                const Mob& v = *near[static_cast<std::size_t>(mobs.randomInt(static_cast<int>(near.size())))];
                const int tx = fl(v.x) + mobs.randomInt(11) - 5;
                const int tz = fl(v.z) + mobs.randomInt(11) - 5;
                --mobs.pathBudget_;
                m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, {tx, fl(v.y), tz}, m.width, m.height, 200, false, opensDoors(), snowWalk());
                m.pathIndex = 0;
            }
        }
        wander();
    }

    void ironGolem() {
        if (m.attackCooldown > 0) --m.attackCooldown;
        // DefendVillageTargetGoal: a player in its box grown by 10, 8, 10 whom a villager in the same box thinks -100 of or worse.
        if (m.angry <= 0 && in.playerTargetable && in.difficulty > 0 && mobs.randomInt(10) == 0 && std::abs(dx) <= 10.0 + m.width && std::abs(dz) <= 10.0 + m.width && dy >= -8.0 && dy <= 8.0 + m.height) {
            for (const Mob& o : mobs.mobs_) {
                if (!o.dead() && std::string_view(o.species->id) == "villager" && std::abs(o.x - m.x) <= 10.0 + m.width && std::abs(o.z - m.z) <= 10.0 + m.width &&
                    o.y - m.y >= -8.0 && o.y - m.y <= 8.0 + m.height && gossipReputation(o.gossip) <= -100) {
                    m.angry = 400 + mobs.randomInt(380);
                    break;
                }
            }
        }
        const auto blow = [&] { return sp().attack / 2.0f + static_cast<float>(mobs.randomInt(static_cast<int>(sp().attack))); };
        if (m.angry > 0 && (!in.playerTargetable || in.difficulty == 0 || distSq > 24.0 * 24.0)) m.angry = 0;
        if (m.angry > 0) {
            --m.angry;
            m.offerFlower = 0;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
            if (m.attackCooldown <= 0 && canHitPlayer()) {
                m.attackCooldown = 20;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(blow(), in.difficulty), m.x, m.z, 0.4f);
                if (mobs.host_.sound) mobs.host_.sound("entity.iron_golem.attack", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
            return;
        }
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && (t->dead() || (t->x - m.x) * (t->x - m.x) + (t->z - m.z) * (t->z - m.z) > 16.0 * 16.0 * 1.2)) t = nullptr;
        if (t == nullptr) {
            m.targetMob = 0;
            if (mobs.randomInt(5) == 0) {
                double best = 16.0 * 16.0;
                for (Mob& o : mobs.mobs_) {
                    if (o.dead() || o.species->kind != MobKind::Hostile || (o.species->traits & kMobCreeper) != 0) continue;
                    const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                    if (d < best) best = d, t = &o;
                }
                if (t != nullptr) m.targetMob = t->id;
            }
        }
        if (t == nullptr) {
            // OfferFlowerGoal: by day, one tick in 8000, a poppy held out for 20 s to the nearest villager within 6 (2 up or down).
            if (m.offerFlower <= 0 && isDay(in.dayTime) && mobs.randomInt(8000) == 0) {
                double best = 6.0 * 6.0;
                for (const Mob& o : mobs.mobs_) {
                    const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                    if (!o.dead() && (std::string_view(o.species->id) == "villager" || std::string_view(o.species->id) == "copper_golem") && std::abs(o.y - m.y) <= 2.0 + static_cast<double>(m.height) && d <= best) best = d, m.offerTo = o.id, m.offerFlower = 400;
                }
            }
            Mob* v = m.offerFlower > 0 ? mobs.find(m.offerTo) : nullptr;
            if (v == nullptr || v->dead()) {
                m.offerFlower = 0;
                patrol();
                return;
            }
            if (--m.offerFlower == 0 && std::string_view(v->species->id) == "copper_golem" && std::abs(v->x - m.x) < 7.0 && std::abs(v->z - m.z) < 7.0) v->poppy = true;  // (OfferFlowerGoal.stop: onto its antenna)
            stop();
            turnBody(yawTo(v->x - m.x, v->z - m.z), 30.0f);
            lookAt(v->x, v->eyeY(), v->z);
            return;
        }
        m.offerFlower = 0;
        lookAt(t->x, t->eyeY(), t->z);
        walkTo(t->x, t->y, t->z, 1.0f);
        if (m.attackCooldown > 0 || !canHit(*t)) return;
        m.attackCooldown = 20;
        const int target = t->id;
        mobs.hurt(target, blow(), m.x, m.z, 0.0f, false, false, m.id);
        if (Mob* hit = mobs.find(target); hit != nullptr && !hit->dead()) hit->vy += 0.4;
        if (mobs.host_.sound) mobs.host_.sound("entity.iron_golem.attack", m.x, m.y, m.z, 1.0f, 1.0f, false);
    }

    // SnowGolem: snowballs at the monsters within 10 (RangedAttackGoal(1.25, 20 ticks, 10): at the eyes less 1.1, a fifth of the distance
    // higher, 1.6 fast, 12 off), a trail of snow layers under its four corners (with mob_griefing), hurt by water. In the Nether and the warm
    // biomes (gameplay/snow_golem_melts) it burns, 1 a tick (the half second after a blow lets one in ten through); the trail is laid
    // there too (SnowGolem.aiStep asks only canSurvive). Shears take its pumpkin (Mobs::interact); rain hurts it (kMobHurtByWater).
    void snowGolem() {
        if (in.heat || (mobs.host_.meltsSnowGolems && mobs.host_.meltsSnowGolems(fl(m.x), fl(m.y), fl(m.z)))) {
            mobs.hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
            if (m.dead()) return;
        }
        if (in.mobGriefing && mobs.host_.placeSnow && m.onGround) {
            for (int i = 0; i < 4; ++i) mobs.host_.placeSnow(fl(m.x + ((i % 2) * 2 - 1) * 0.25), fl(m.y), fl(m.z + ((i / 2 % 2) * 2 - 1) * 0.25));
        }
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && (t->dead() || (t->x - m.x) * (t->x - m.x) + (t->z - m.z) * (t->z - m.z) > 16.0 * 16.0)) t = nullptr;
        if (t == nullptr) {
            m.targetMob = 0;
            if (mobs.randomInt(10) == 0) {
                double best = 10.0 * 10.0;
                for (Mob& o : mobs.mobs_) {
                    if (o.dead() || o.species->kind != MobKind::Hostile) continue;
                    const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                    if (d < best) best = d, t = &o;
                }
                if (t != nullptr) m.targetMob = t->id;
            }
        }
        if (t == nullptr) {
            wander();
            return;
        }
        lookAt(t->x, t->eyeY(), t->z);
        const double ex = t->x - m.x, ez = t->z - m.z, flat = std::sqrt(ex * ex + ez * ez);
        if (flat > 10.0) {
            walkTo(t->x, t->y, t->z, 1.25f);
        } else {
            stop();
            turnBody(yawTo(ex, ez), 30.0f);
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (flat > 10.0 || m.shootCooldown > 0) return;
        m.shootCooldown = 20;
        const double sy = m.eyeY() - 0.1, ey = t->eyeY() - 1.1 - sy + flat * 0.2;
        const double len = std::sqrt(ex * ex + ey * ey + ez * ez);
        if (len < 1.0e-6) return;
        const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15 * 0.0075 * 12.0; };
        mobs.shoot(Projectile::Kind::Snowball, m.x, sy, m.z, (ex / len + gauss()) * 1.6, (ey / len + gauss()) * 1.6, (ez / len + gauss()) * 1.6, 0.0f, m.id);
        if (mobs.host_.sound) mobs.host_.sound("entity.snow_golem.shoot", m.x, m.y, m.z, 1.0f, 0.4f / (mobs.random() * 0.4f + 0.8f), false);
    }

    // PiglinAi: one admiring gold stands still for 119 ticks with it in hand, then throws its barter (gameplay/piglin_bartering) toward the
    // player; it walks to a gold ingot lying within 9 and takes it to admire (only when not fighting). Anger: see Mobs::hurt.
    bool piglin() {
        if (m.admire > 0 || m.offHand == "gold_ingot") {
            stop();
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            if (--m.admire <= 0) {
                m.admire = 0;
                setGear(m, 5, {});
                if (mobs.host_.dropLoot && m.growth >= 0) {
                    const double ddx = in.player[0] - m.x, ddz = in.player[2] - m.z, len = std::max(1.0, std::sqrt(ddx * ddx + ddz * ddz));
                    mobs.host_.dropLoot("gameplay/piglin_bartering", m.x + ddx / len, m.eyeY() - 0.3, m.z + ddz / len);
                }
            }
            return true;
        }
        if (m.angry <= 0 && m.target == 0 && m.growth >= 0 && mobs.host_.findItem && mobs.host_.takeItem && m.age % 10 == 0) {
            if (const auto item = mobs.host_.findItem("gold_ingot", m.x, m.y, m.z, 9.0)) {
                const double ix = (*item)[0] - m.x, iz = (*item)[2] - m.z;
                if (ix * ix + iz * iz < 2.0 && std::abs((*item)[1] - m.y) < 1.5) {
                    if (mobs.host_.takeItem(static_cast<int>((*item)[3])) > 0) mobs.tell("thrown_item_picked_up_by_entity", m, "gold_ingot"), mobs.startAdmiring(m);
                } else {
                    walkTo((*item)[0], (*item)[1], (*item)[2], 1.0f);
                }
                return true;
            }
        }
        return false;
    }

    // HoglinSpecificSensor and PiglinSpecificSensor: every 20 ticks the nearest of its repellent blocks within 8 across and 4 up or down.
    // ponytail: the two tags' blocks by name.
    void senseRepellent(bool hoglin) {
        if ((m.age + m.id) % 20 != 0) return;
        m.repellent.reset();
        const BlockRegistry& registry = blockRegistry();
        static const auto indexes = [&registry](std::initializer_list<const char*> names) {
            std::vector<int> out;
            for (const char* n : names) {
                if (const auto b = registry.find(n)) out.push_back(registry.state(*b).block);
            }
            return out;
        };
        static const std::vector<int> kHoglin = indexes({"warped_fungus", "potted_warped_fungus", "nether_portal", "respawn_anchor"});
        static const std::vector<int> kPiglin = indexes({"soul_fire", "soul_torch", "soul_wall_torch", "soul_lantern", "soul_campfire"});
        const std::vector<int>& wanted = hoglin ? kHoglin : kPiglin;
        const int cx = fl(m.x), cy = fl(m.y), cz = fl(m.z);
        int best = std::numeric_limits<int>::max();
        for (int x = -8; x <= 8; ++x) {
            for (int y = -4; y <= 4; ++y) {
                for (int z = -8; z <= 8; ++z) {
                    const int d = x * x + y * y + z * z;
                    if (d >= best) continue;
                    const Block b = level.block(cx + x, cy + y, cz + z);
                    if (std::find(wanted.begin(), wanted.end(), static_cast<int>(registry.state(b).block)) == wanted.end() || registry.get(b, "lit") == "false") continue;
                    best = d;
                    m.repellent = {cx + x, cy + y, cz + z};
                }
            }
        }
    }
    // SetWalkTargetAwayFrom: off, while within 8 of it. ponytail: straight away, not LandRandomPos.getPosAway.
    bool leaveRepellent() {
        if (!m.repellent) return false;
        const double ax = m.x - ((*m.repellent)[0] + 0.5), az = m.z - ((*m.repellent)[2] + 0.5), ay = m.y - (*m.repellent)[1];
        const double len = std::max(1.0e-3, std::sqrt(ax * ax + az * az));
        if (ax * ax + ay * ay + az * az >= 64.0) return false;
        walkTo(m.x + ax / len * 8.0, m.y, m.z + az / len * 8.0, 1.0f);
        lookAhead();
        return true;
    }

    // HoglinAi: with a repellent known it is pacified for 200 ticks (no hunting, no blows).
    bool hoglinRepelled() {
        if (m.pacified > 0) --m.pacified;
        senseRepellent(true);
        if (m.pacified == 0 && m.repellent) m.pacified = 200;
        if (m.pacified == 0) return false;
        m.target = 0;
        m.targetMob = 0;
        if (leaveRepellent()) return true;
        wander();
        return true;
    }

    void hostile() {
        if (std::string_view(sp().id) == "piglin" && piglin()) return;
        if (std::string_view(sp().id) == "hoglin" && (hoglinRepelled() || breedGoal())) return;  // (HoglinAi: one that is breeding does not attack)
        const bool wants = wantsPlayer();
        if (wants) {
            m.target = 1;
            m.unseen = 0;
        } else if (m.target != 0) {
            if (distSq > static_cast<double>(sp().follow) * static_cast<double>(sp().follow) * 1.2 || !in.playerTargetable || ++m.unseen > 60) m.target = 0;
        }
        if (m.angry > 0) --m.angry;
        if (avoid()) return;
        if (m.target == 0) {
            if (has(kMobCreeper)) m.fuseDir = -1;
            if (fleeSun()) return;
            if (fightMobs()) return;
            if (std::string_view(sp().id) == "piglin") {  // (PiglinAi: soul fire keeps an idle one off; a brute does not mind)
                senseRepellent(false);
                if (leaveRepellent()) return;
            }
            if (zombieKind() && stompEggs()) return;
            if (raidMove() || patrolMove()) return;
            wander();
            return;
        }
        m.targetMob = 0;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        const double dist = std::sqrt(distSq);
        if (has(kMobCreeper)) return creeper(dist);
        if (has(kMobArcher) || m.mainHand == "crossbow") return archer(dist);
        if (has(kMobPotions)) return witch(dist);
        if (has(kMobFireballs)) return;  // (the flying brains steer themselves)
        // Melee: along a path to the player, and a blow when it is near enough (MeleeAttackGoal).
        if (throwIce(in.player[0], in.player[1], in.player[2], static_cast<float>(in.playerHeight), reaches(mobs.playerBox()), m.mainHand == "ice_ball" && canSeePlayer())) return;
        if (zombieKind()) breakDoor();
        walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (m.attackCooldown <= 0 && !camelKind(sp().id) && canHitPlayer()) {
            m.attackCooldown = blowWait();
            m.armSwing = 6;
            if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(std::max(0.0f, static_cast<float>(wornValue(m, Attribute::AttackDamage, sp().attack)) + effectAttack()), in.difficulty), m.x, m.z, 0.4f);
            blowEffects(0);
            mobs.ownerFight(m.id);
            if (std::string_view(sp().id) == "panda" && pandaGene(m) != "aggressive") m.angry = 0, m.target = 0;  // (one bite: didBite)
        }
        if (has(kMobLeaps) && m.onGround && dist > 2.0 && dist < 4.0 && std::abs(dy) < 1.5 && mobs.randomInt(10) == 0) {  // LeapAtTargetGoal
            m.vx += dx / dist * 0.4 + m.vx * 0.2;
            m.vz += dz / dist * 0.4 + m.vz * 0.2;
            m.vy = 0.4;
        }
        if (has(kMobTeleports)) enderman(dist);
    }

    // Raider.ObtainRaidLeaderBannerGoal: while no captain is left in the raid, one that can be it takes up an ominous banner lying near.
    bool takeBanner() {
        const std::string_view id = sp().id;
        if (m.captain || id == "witch" || id == "ravager" || (m.age + m.id) % 10 != 0 || !mobs.host_.findItem || !mobs.host_.grabItem) return false;
        if (std::any_of(mobs.mobs_.begin(), mobs.mobs_.end(), [](const Mob& o) { return o.inRaid && o.captain && !o.dead(); })) return false;
        const auto at = mobs.host_.findItem("ominous_banner", m.x, m.y, m.z, 16.0);
        if (!at) return false;
        if (std::hypot((*at)[0] - m.x, (*at)[1] - m.y, (*at)[2] - m.z) > 1.414) {
            walkTo((*at)[0], (*at)[1], (*at)[2], 1.15f);
            return true;
        }
        if (mobs.host_.grabItem(static_cast<int>((*at)[3])).isEmpty()) return false;
        makeCaptain(m);
        return true;
    }

    // PathfindToRaidGoal and RaiderMoveThroughVillageGoal: a raider with nobody to fight walks to the raid's middle, 15 blocks at a time, and once
    // within 32 of it to a villager's bed within 48, then to another one.
    bool raidMove() {
        if (!m.inRaid || !in.raidCentre || m.vehicle != 0) return false;
        if (takeBanner()) return true;
        if (m.pathIndex < m.path.size()) {
            follow(1.0f);
            if (++m.stuckTimer > 200) stop();
            lookAhead();
            return true;
        }
        m.stuckTimer = 0;
        if (mobs.pathBudget_ <= 0 || mobs.randomInt(10) != 0) return false;
        const auto& c = *in.raidCentre;
        const double cx = c[0] - m.x, cz = c[2] - m.z, away = std::sqrt(cx * cx + cz * cz);
        std::array<int, 3> to{};
        if (away > 32.0) {
            to[0] = fl(m.x + cx / away * 15.0) + mobs.randomInt(9) - 4, to[2] = fl(m.z + cz / away * 15.0) + mobs.randomInt(9) - 4;
            if (!level.isLoaded(to[0], to[2])) return false;
            to[1] = mobs.host_.surfaceY ? mobs.host_.surfaceY(to[0], to[2]) + 1 : fl(m.y);
        } else {
            std::vector<std::array<int, 3>> beds;
            for (const Mob& o : mobs.mobs_) {
                if (o.home && !o.dead() && *o.home != m.pathGoal && std::hypot((*o.home)[0] - m.x, (*o.home)[1] - m.y, (*o.home)[2] - m.z) < 48.0) beds.push_back(*o.home);
            }
            if (beds.empty()) return false;
            to = beds[static_cast<std::size_t>(mobs.randomInt(static_cast<int>(beds.size())))];
        }
        --mobs.pathBudget_;
        m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, to, m.width, m.height, 400, false, opensDoors(), snowWalk());
        m.pathIndex = 0;
        m.pathGoal = to;
        return true;
    }

    // LongDistancePatrolGoal: a patrol makes for its place, ten blocks at a time and a little to the side, the captain ahead at 0.595 and the others
    // after it at 0.7; near it the captain picks the next, up to 500 off. One left alone (no other within 16) stops patrolling.
    bool patrolMove() {
        if (!m.patrolTo || m.inRaid || m.vehicle != 0) return false;
        if (m.pathIndex < m.path.size()) {
            follow(m.captain ? 0.595f : 0.7f);
            if (++m.stuckTimer > 200) stop();
            lookAhead();
            return true;
        }
        m.stuckTimer = 0;
        if (mobs.pathBudget_ <= 0 || mobs.randomInt(10) != 0) return false;
        bool company = false;
        for (const Mob& o : mobs.mobs_) company = company || (&o != &m && o.patrolTo && !o.dead() && std::abs(o.x - m.x) < 16.0 && std::abs(o.z - m.z) < 16.0);
        if (!company) return m.patrolTo.reset(), false;
        double dx = (*m.patrolTo)[0] + 0.5 - m.x, dz = (*m.patrolTo)[1] + 0.5 - m.z;
        if (m.captain && dx * dx + dz * dz < 100.0) {
            const int nx = fl(m.x) - 500 + mobs.randomInt(1000), nz = fl(m.z) - 500 + mobs.randomInt(1000);
            m.patrolTo = std::array<int, 2>{nx, nz};
            return false;
        }
        const double sx = dx - dz * 0.4, sz = dz + dx * 0.4, len = std::max(1.0, std::sqrt(sx * sx + sz * sz));
        std::array<int, 3> to = {fl(m.x + sx / len * 10.0), 0, fl(m.z + sz / len * 10.0)};
        if (!level.isLoaded(to[0], to[2])) return false;
        to[1] = mobs.host_.surfaceY ? mobs.host_.surfaceY(to[0], to[2]) + 1 : fl(m.y);
        --mobs.pathBudget_;
        m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, to, m.width, m.height, 300, false, opensDoors(), snowWalk());
        m.pathIndex = 0;
        if (m.captain && !m.path.empty()) {
            for (Mob& o : mobs.mobs_) {
                if (&o != &m && o.patrolTo && std::abs(o.x - m.x) < 16.0 && std::abs(o.z - m.z) < 16.0) o.patrolTo = std::array<int, 2>{to[0], to[2]};
            }
        }
        return true;
    }

    void wander() {
        // (WaterAvoidingRandomStrollGoal's speed: 0.8 for the creeper and the spiders, 0.6 for the illagers, 1.0 for the rest)
        const std::string_view id = sp().id;
        const float stroll = id == "creeper" || id == "spider" || id == "cave_spider" ? 0.8f
                             : id == "pillager" || id == "vindicator" || id == "evoker" || id == "illusioner" ? 0.6f : 1.0f;
        if (m.pathIndex < m.path.size()) {
            follow(stroll);
            if (++m.stuckTimer > 100) stop();
        } else {
            m.stuckTimer = 0;
            if (mobs.randomInt(120) == 0 && mobs.pathBudget_ > 0) {  // (RandomStrollGoal)
                const int tx = fl(m.x) + mobs.randomInt(21) - 10, tz = fl(m.z) + mobs.randomInt(21) - 10;
                if (level.isLoaded(tx, tz)) {
                    --mobs.pathBudget_;
                    m.path = findMobPath(level, {fl(m.x), fl(m.y + 0.05), fl(m.z)}, {tx, fl(m.y), tz}, m.width, m.height, 200, false, opensDoors(), snowWalk());
                    trimSun();
                    m.pathIndex = 0;
                }
            }
        }
        idleLook(8.0);
    }

    // LookAtPlayerGoal (within range: 8 for monsters, 6 for animals; 2 % a tick, for 40 to 80 ticks) and RandomLookAroundGoal (2 % a
    // tick, a random way for 20 to 40 ticks); otherwise the head turns back to the way it walks.
    void idleLook(double range) {
        if (m.lookTimer <= 0) {
            if (in.playerPushable && distSq < range * range && mobs.random() < 0.02f) {
                m.lookTimer = 40 + mobs.randomInt(40);
                m.lookYaw = std::numeric_limits<float>::quiet_NaN();
            } else if (mobs.random() < 0.02f) {
                m.lookTimer = 20 + mobs.randomInt(20);
                m.lookYaw = mobs.random() * 360.0f;
            }
        }
        if (m.lookTimer <= 0) return lookAhead();
        --m.lookTimer;
        // (LookControl at the mob's head turn speed: 10 degrees a tick)
        if (std::isnan(m.lookYaw)) return lookAt(in.player[0], in.playerEyeY, in.player[2], 10.0f);
        const double a = static_cast<double>(m.lookYaw) / static_cast<double>(kDegrees);
        lookAt(m.x - std::sin(a), m.eyeY(), m.z + std::cos(a), 10.0f);
    }

    // A skeleton by day without a helmet (RestrictSunGoal: GroundPathNavigation.avoidSun): its path ends before the first cell under the
    // open sky, unless it already stands in the sun.
    [[nodiscard]] bool shunsSun() const { return has(kMobBurnsInDaylight) && has(kMobArcher) && in.daylightBurns && isDay(in.dayTime) && m.armor[0].empty() && mobs.host_.light; }
    [[nodiscard]] bool sunAt(int x, int y, int z) const {
        int sky = 0, block = 0;
        mobs.host_.light(x, y, z, sky, block);
        return sky >= 15;
    }
    void trimSun() {
        if (!shunsSun() || sunAt(fl(m.x), fl(m.y), fl(m.z))) return;
        for (std::size_t i = 0; i < m.path.size(); ++i) {
            if (sunAt(m.path[i][0], m.path[i][1], m.path[i][2])) {
                m.path.resize(i);
                return;
            }
        }
    }
    // FleeSunGoal: burning in the sun with no target, it walks to a shaded cell (ten tries within 10 across and 3 up or down).
    bool fleeSun() {
        if (!shunsSun() || m.burn <= 0 || !sunAt(fl(m.x), fl(m.y), fl(m.z))) return false;
        if (m.pathIndex < m.path.size()) {
            follow(1.0f);
            lookAhead();
            return true;
        }
        for (int i = 0; i < 10; ++i) {
            const int tx = fl(m.x) + mobs.randomInt(20) - 10, ty = fl(m.y) + mobs.randomInt(6) - 3, tz = fl(m.z) + mobs.randomInt(20) - 10;
            if (!level.isLoaded(tx, tz) || sunAt(tx, ty, tz) || !mobBlocks(level.block(tx, ty - 1, tz)) || mobBlocks(level.block(tx, ty, tz))) continue;
            walkTo(tx + 0.5, ty, tz + 0.5, 1.0f);
            return true;
        }
        return false;
    }
    // AvoidEntityGoal: a creeper keeps away from cats and ocelots, a skeleton (any kind) from wolves: one within six blocks is run from,
    // twelve blocks straight away, at 1.2. ponytail: no line of sight asked, and the way is straight away, not DefaultRandomPos.getPosAway.
    bool avoid() {
        static const MobSpecies* const cat = mobSpecies("cat");
        static const MobSpecies* const ocelot = mobSpecies("ocelot");
        static const MobSpecies* const wolf = mobSpecies("wolf");
        const std::string_view id = sp().id;
        const bool creeper = has(kMobCreeper), skeleton = id == "skeleton" || id == "stray" || id == "bogged" || id == "wither_skeleton";
        if ((!creeper && !skeleton) || (creeper && m.fuse > 0)) return false;
        const Mob* threat = nullptr;
        double best = 36.0;
        for (const Mob& o : mobs.mobs_) {
            if (o.dead() || (creeper ? o.species != cat && o.species != ocelot : o.species != wolf)) continue;
            const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
            if (d < best) best = d, threat = &o;
        }
        if (threat == nullptr) return false;
        const double ax = m.x - threat->x, az = m.z - threat->z, len = std::max(1.0e-3, std::sqrt(ax * ax + az * az));
        walkTo(m.x + ax / len * 12.0, m.y, m.z + az / len * 12.0, 1.2f);
        lookAhead();
        if (creeper) m.fuseDir = -1;
        return true;
    }

    void creeper(double dist) {
        // Swell.Goal: within three blocks (or already swelling and within seven, in sight) it swells, otherwise it calms.
        const bool swell = dist < 3.0 || (m.fuse > 0 && dist < 7.0 && canSeePlayer());
        const int before = m.fuseDir;
        m.fuseDir = swell ? 1 : -1;
        if (swell) {
            m.moveSpeed = 0.0f;
            m.path.clear();
            if (before < 0 && mobs.host_.sound) mobs.host_.sound("entity.creeper.primed", m.x, m.y, m.z, 1.0f, 0.5f, true);
        } else {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        }
    }

    // SpellcasterIllager.SpellcasterUseSpellGoal for the illusioner's two: mirror images (every 340 ticks while it can be seen: 60 s of invisibility), and
    // where the local difficulty is over 2, blindness for 20 s on a target it has not blinded yet (every 180). It raises its arms for 20 ticks, and the
    // spell works at their end. `target`: -1 the player, else a mob. True while it casts.
    bool illusionerSpell(int target) {
        if (!m.mirror) m.mirror = std::make_shared<MirrorImages>();
        MirrorImages& s = *m.mirror;
        const auto say = [&](const char* event) {
            if (mobs.host_.sound) mobs.host_.sound(event, m.x, m.y, m.z, 1.0f, 1.0f, true);
        };
        if (m.casting <= 0) {
            const bool mirror = m.age >= s.nextMirror && m.effects.level("invisibility") < 0;
            if (!mirror && (m.age < s.nextBlindness || target == s.lastBlinded || mobs.effectiveDifficulty(m.x, m.z) <= 2.0f)) return false;
            s.blinding = !mirror;
            if (mirror) s.nextMirror = m.age + 340;
            else s.nextBlindness = m.age + 180, s.lastBlinded = target;
            s.warmup = m.casting = 20;
            m.castColor = mirror ? 0x4D4DCC : 0x1A1A33;
            say(mirror ? "entity.illusioner.prepare_mirror" : "entity.illusioner.prepare_blindness");
        }
        --m.casting;
        stop();
        if (mobs.host_.spellParticles) mobs.host_.spellParticles(m, m.castColor);
        if (s.warmup > 0 && --s.warmup == 0) {
            const StatusEffect blind{"blindness", 0, 400, true};
            if (!s.blinding) (void)m.effects.add(StatusEffect{"invisibility", 0, 1200, true});
            else if (target > 0) (void)mobs.addEffect(target, blind);
            else if (mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer(blind.id, blind.amplifier, blind.duration);
            say("entity.illusioner.cast_spell");
        }
        return true;
    }

    void archer(double dist) {
        const bool sees = canSeePlayer();
        if (std::string_view(sp().id) == "illusioner" && illusionerSpell(-1)) return;
        if (m.mainHand == "bow") return bow(sees);
        if (m.mainHand == "crossbow") return crossbow(sees);
        if (dist > 14.0 || !sees) {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        } else {
            m.moveSpeed = 0.0f;
            m.path.clear();
            turnBody(yawTo(dx, dz), 30.0f);
            if (dist < 5.0 && m.onGround) {  // too close: back off
                m.moveSpeed = 0.6f;
                m.yaw = yawTo(-dx, -dz);
            }
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (sees && dist < 15.0 && m.shootCooldown <= 0) {
            m.shootCooldown = in.difficulty >= 3 ? 20 : 40;
            shootArrow();
        }
    }

    // RangedBowAttackGoal (radius 15, speed 1.0): to the player until it has been in sight a second, then strafing round it (a side and a
    // way that may flip every second, backing off inside a quarter of the radius squared, closing in beyond three quarters), the bow drawn
    // for a second, loosed, and drawn again after the attack interval (AbstractSkeleton.reassessWeaponGoal: 20 on hard, else 40; the
    // bogged's 50 and 70).
    void bow(bool sees) {
        constexpr double kRadiusSq = 15.0 * 15.0;
        if (sees != (m.seeTime > 0)) m.seeTime = 0;
        m.seeTime += sees ? 1 : -1;
        if (distSq <= kRadiusSq && m.seeTime >= 20) {
            m.path.clear();
            ++m.strafeTime;
        } else {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
            m.strafeTime = -1;
        }
        if (m.strafeTime >= 20) {
            if (mobs.random() < 0.3f) m.strafeClockwise = !m.strafeClockwise;
            if (mobs.random() < 0.3f) m.strafeBackwards = !m.strafeBackwards;
            m.strafeTime = 0;
        }
        if (m.strafeTime > -1) {
            if (distSq > kRadiusSq * 0.75) m.strafeBackwards = false;
            else if (distSq < kRadiusSq * 0.25) m.strafeBackwards = true;
            // MoveControl.strafe(+-0.5, +-0.5) at speed modifier 0.25: the input (0.5, 0.5) scaled to the speed, half a right angle off its facing.
            const float forward = m.strafeBackwards ? -0.5f : 0.5f, right = m.strafeClockwise ? 0.5f : -0.5f;
            m.moveSpeed = 0.25f * std::sqrt(forward * forward + right * right);
            m.moveAngle = std::atan2(-right, forward) * static_cast<float>(kDegrees);
            turnBody(yawTo(dx, dz), 30.0f);
        }
        const bool bogged = std::string_view(sp().id) == "bogged";
        if (m.drawTicks >= 0) {
            if (!sees && m.seeTime < -60) {
                m.drawTicks = -1;
            } else if (sees && ++m.drawTicks >= 20) {
                m.drawTicks = -1;
                shootArrow();
                m.shootCooldown = in.difficulty >= 3 ? (bogged ? 50 : 20) : (bogged ? 70 : 40);
            }
        } else if (--m.shootCooldown <= 0 && m.seeTime >= -60) {
            m.drawTicks = 0;
        }
    }

    // RangedCrossbowAttackGoal (speed 1.0, radius 8): to the player until within 8 and in sight five ticks (half speed once loaded), the
    // crossbow drawn for 25 ticks (CrossbowItem charge time), held 20 to 39 more, then loosed once the player is in sight.
    // (drawTicks: -1 unloaded, 0..24 drawing, 1000 loaded; shootCooldown: the wait once loaded)
    void crossbow(bool sees) {
        if (sees != (m.seeTime > 0)) m.seeTime = 0;
        m.seeTime += sees ? 1 : -1;
        const bool loaded = m.drawTicks >= 1000;
        const bool approach = (distSq > 64.0 || m.seeTime < 5) && !(loaded && m.shootCooldown > 0);
        if (approach) {
            walkTo(in.player[0], in.player[1], in.player[2], loaded ? 0.5f : 1.0f);
        } else {
            stop();
            turnBody(yawTo(dx, dz), 30.0f);
        }
        if (m.drawTicks < 0) {
            if (!approach) m.drawTicks = 0;
        } else if (!loaded) {
            if (++m.drawTicks >= 25) {
                m.drawTicks = 1000;
                m.shootCooldown = 20 + mobs.randomInt(20);
                if (mobs.host_.sound) mobs.host_.sound("item.crossbow.loading_end", m.x, m.y, m.z, 1.0f, 1.0f, true);
            }
        } else if (m.shootCooldown > 0) {
            --m.shootCooldown;
        } else if (sees) {
            shootArrow();
            m.drawTicks = -1;
        }
    }

    // GoatAi's ram: every 600 to 6000 ticks (a baby's ram is weaker) it picks the nearest living thing it sees within 16 (the player
    // outside creative, or any mob but a goat), walks at 1.25 to a cell 4 to 7 blocks straight north, east, south or west of it, lowers
    // its head for 20 ticks and charges at 3.0; what it runs into takes its attack damage (2, no anger) and a 2.5 knockback (1 for a baby).
    // A screaming goat rams every 100 to 300 ticks. Into a #snaps_goat_horn block a horn comes off (snapHorn).
    // ponytail: the start is straight out along the axis away from it, no path test.
    [[nodiscard]] int ramWait() { return m.screaming ? 100 + mobs.randomInt(201) : 600 + mobs.randomInt(5400); }
    bool ram() {
        if (m.ramCooldown < 0) m.ramCooldown = ramWait();
        if (m.ramStage == 0) {
            if (m.ramCooldown > 0) return --m.ramCooldown, false;
            double best = 256.0;
            const Mob* target = nullptr;
            for (const Mob& o : mobs.mobs_) {
                if (&o == &m || o.dead() || o.species == m.species || (o.species->traits & (kMobCart | kMobBoat | kMobCushion | kMobCrystal | kMobFangs)) != 0) continue;
                const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                if (d < best && lineClear(level, m.x, m.eyeY(), m.z, o.x, o.eyeY(), o.z)) best = d, target = &o;
            }
            const bool player = in.playerTargetable && distSq < best && canSeePlayer();
            if (!player && target == nullptr) return m.ramCooldown = 20, false;
            const double tx = player ? in.player[0] : target->x, tz = player ? in.player[2] : target->z, ty = player ? in.player[1] : target->y;
            const double ax = m.x - tx, az = m.z - tz;
            const int sx = std::abs(ax) >= std::abs(az) ? (ax >= 0 ? 1 : -1) : 0, sz = sx == 0 ? (az >= 0 ? 1 : -1) : 0;
            const int reach = 4 + mobs.randomInt(4);
            m.ramStart = {fl(tx) + sx * reach, fl(ty), fl(tz) + sz * reach};
            m.target = player ? 1 : 0;
            m.targetMob = player ? 0 : target->id;
            m.ramStage = 1;
            m.ramTicks = 0;
        }
        const Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        const bool player = m.target == 1;
        if ((!player && (t == nullptr || t->dead())) || (player && !in.playerTargetable)) return endRam(), false;
        const double tx = player ? in.player[0] : t->x, ty = player ? in.player[1] : t->y, tz = player ? in.player[2] : t->z;
        const double tw = player ? static_cast<double>(in.playerWidth) : static_cast<double>(t->width);
        ++m.ramTicks;
        if (m.ramStage == 1) {
            lookAt(tx, ty + 1.0, tz);
            if (m.ramTicks > 160) return endRam(), false;  // (PREPARE_TIME_OUT)
            const double ex = m.ramStart[0] + 0.5 - m.x, ez = m.ramStart[2] + 0.5 - m.z;
            if (ex * ex + ez * ez > 0.5) {
                walkTo(m.ramStart[0] + 0.5, m.ramStart[1], m.ramStart[2] + 0.5, 1.25f);
                m.flyTimer = 0;
                return true;
            }
            stop();
            turnBody(yawTo(tx - m.x, tz - m.z), 30.0f);
            if (++m.flyTimer < 20) return true;  // (head down)
            m.ramYaw = yawTo(tx - m.x, tz - m.z);
            m.ramStage = 2;
            m.ramTicks = 0;
            if (mobs.host_.sound) mobs.host_.sound(m.screaming ? "entity.goat.screaming.prepare_ram" : "entity.goat.prepare_ram", m.x, m.y, m.z, 1.0f, 1.0f, false);
            return true;
        }
        m.path.clear();
        m.yaw = m.ramYaw;
        m.moveSpeed = 3.0f;
        const double reach = (static_cast<double>(m.width) + tw) * 0.5 + 0.2;
        if (std::abs(tx - m.x) < reach && std::abs(tz - m.z) < reach && std::abs(ty - m.y) < 1.5) {
            const float damage = m.growth < 0 ? 1.0f : 2.0f, push = m.growth < 0 ? 1.0f : 2.5f;
            const double yr = static_cast<double>(m.ramYaw) / static_cast<double>(kDegrees);
            const double fromX = tx + std::sin(yr), fromZ = tz - std::cos(yr);  // (pushed along the charge)
            if (player) {
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(damage, fromX, fromZ, push);
            } else {
                (void)mobs.hurt(t->id, damage, fromX, fromZ, push, false, false, 0);
            }
            if (mobs.host_.sound) mobs.host_.sound(m.screaming ? "entity.goat.screaming.ram_impact" : "entity.goat.ram_impact", m.x, m.y, m.z, 1.0f, 1.0f, false);
            return endRam(), true;
        }
        if (m.horizontalCollision || m.ramTicks > 200) {  // (into a wall, or RAM_TIME_OUT)
            if (m.horizontalCollision && mobs.host_.sound) mobs.host_.sound(m.screaming ? "entity.goat.screaming.ram_impact" : "entity.goat.ram_impact", m.x, m.y, m.z, 1.0f, 1.0f, false);
            if (m.horizontalCollision) snapHorn();
            return endRam(), true;
        }
        return true;
    }
    void endRam() {
        m.ramStage = 0;
        m.ramCooldown = ramWait();
        m.target = m.targetMob = 0;
        m.flyTimer = 0;
        stop();
    }

    // Frog: FrogAttackablesSensor and ShootTongue: a slime or magma cube of the smallest size within 10 (not in water) is walked to and, within
    // 3.25 blocks, taken with the tongue: a slime dies as it would, a magma cube leaves the froglight of the frog's kind (temperate: ochre,
    // warm: pearlescent, cold: verdant). ponytail: looked for every 10 ticks; eaten as the tongue goes out, not as it comes back.
    bool frogEats() {
        static const MobSpecies* const slime = mobSpecies("slime");
        static const MobSpecies* const magma = mobSpecies("magma_cube");
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && (t->dead() || t->size != 1 || t->inWater)) t = nullptr, m.targetMob = 0;
        if (t == nullptr && (m.age + m.id) % 10 == 0) {
            double best = 100.0;
            for (Mob& o : mobs.mobs_) {
                if (o.dead() || o.size != 1 || o.inWater || (o.species != slime && o.species != magma)) continue;
                const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                if (d < best) best = d, t = &o;
            }
            if (t != nullptr) m.targetMob = t->id;
        }
        if (t == nullptr) return false;
        lookAt(t->x, t->y + t->height * 0.5, t->z);
        const double ex = t->x - m.x, ey = t->y - m.y, ez = t->z - m.z;
        if (ex * ex + ey * ey + ez * ez > 3.25 * 3.25) {
            walkTo(t->x, t->y, t->z, 2.0f);
            return true;
        }
        stop();
        if (mobs.host_.sound) mobs.host_.sound("entity.frog.tongue", m.x, m.y, m.z, 2.0f, 1.0f, false);
        m.tongue = 10;  // (FrogAnimation.FROG_TONGUE: half a second)
        const bool isMagma = t->species == magma;
        const double fx = t->x, fy = t->y, fz = t->z;
        t->invulnerable = 0;
        (void)mobs.hurt(t->id, 1000.0f, m.x, m.z, 0.0f, false, true, m.id);
        if (isMagma && mobs.host_.dropItem) {
            const char* light = m.variant == "warm" ? "pearlescent_froglight" : m.variant == "cold" ? "verdant_froglight" : "ochre_froglight";
            if (const auto item = itemRegistry().find(light)) mobs.host_.dropItem(ItemStack(*item, 1), fx, fy, fz);
        }
        if (mobs.host_.sound) mobs.host_.sound("entity.frog.eat", m.x, m.y, m.z, 2.0f, 1.0f, false);
        m.targetMob = 0;
        return true;
    }

    // LongJumpToRandomPos and LongJumpMidJump: every 30 to 60 seconds (a frog: 5 to 7) one with nothing else to do picks a spot within 5 blocks (4, and 2
    // up or down) that a throw of itself can reach, the far ones likelier, crouches 2 seconds and flies there without drag, 1.5 blocks a tick at
    // most. Up to 20 spots are tried, at 65 to 80 degrees. ponytail: a frog's liking for lily pads and big dripleaves is one try in two.
    void landLeap(bool goat) {
        m.leaping = false;
        m.leapWait = goat ? 600 + mobs.randomInt(601) : 100 + mobs.randomInt(41);
        m.vx *= 0.1, m.vz *= 0.1;
        if (mobs.host_.sound && !m.inWater) mobs.host_.sound(goat ? "entity.goat.step" : "entity.frog.step", m.x, m.y, m.z, 2.0f, 1.0f, false);
    }
    // Whether the body, thrown at (vx, vy, vz), gets `reach` blocks far without meeting anything.
    bool leapClear(double vx, double vy, double vz, double reach) const {
        double x = m.x, y = m.y, z = m.z;
        const int ticks = static_cast<int>(reach / std::max(1.0e-6, std::hypot(vx, vz))) - 1;  // (the last step is the landing)
        const double h = static_cast<double>(m.width) * 0.35;  // (the box of the pose LONG_JUMPING: 0.7 of its own)
        for (int i = 0; i < ticks; ++i) {
            x += vx, y += vy, z += vz;
            vy -= 0.08;
            for (const double ox : {-h, h})
                for (const double oz : {-h, h})
                    for (const double oy : {0.05, static_cast<double>(m.height) * 0.7})
                        if (mobBlocks(level.block(fl(x + ox), fl(y + oy), fl(z + oz)))) return false;
        }
        return true;
    }
    bool leap(bool goat) {
        if (m.leaping) return m.path.clear(), m.moveSpeed = 0.0f, true;
        if (m.leapCrouch > 0) {
            stop();
            const float way = yawTo(m.leapPush[0], m.leapPush[2]);
            turnBody(way, 30.0f);
            if (!m.onGround) return m.leapCrouch = 0, m.leapWait = 100, false;
            if (--m.leapCrouch > 0) return true;
            m.yaw = way;
            m.vx = m.leapPush[0], m.vy = m.leapPush[1], m.vz = m.leapPush[2];
            m.onGround = false;
            m.leaping = true;
            if (mobs.host_.sound) mobs.host_.sound(goat ? mobSound(m, "long_jump") : std::string("entity.frog.long_jump"), m.x, m.y, m.z, 1.0f, 1.0f, false);
            return true;
        }
        if (m.leapWait < 0) m.leapWait = goat ? 600 + mobs.randomInt(601) : 100 + mobs.randomInt(41);
        if (m.leapWait > 0) return --m.leapWait, false;
        if (!m.onGround || m.inWater || m.inLava || m.pathIndex < m.path.size() || m.growth < 0 || m.leash != 0 || m.vehicle != 0 || m.controlled) return m.leapWait = 20, false;
        const int wide = goat ? 5 : 4, high = goat ? 5 : 2, bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
        for (int tries = 0; tries < 20; ++tries) {
            const int ox = mobs.randomInt(2 * wide + 1) - wide, oy = mobs.randomInt(2 * high + 1) - high, oz = mobs.randomInt(2 * wide + 1) - wide;
            if ((ox == 0 && oz == 0) || mobs.randomInt(2 * wide * wide + high * high) >= ox * ox + oy * oy + oz * oz) continue;  // (weighed by the distance squared)
            const int x = bx + ox, y = by + oy, z = bz + oz;
            if (!level.isLoaded(x, z) || !mobBlocks(level.block(x, y - 1, z)) || mobBlocks(level.block(x, y, z)) || blockRegistry().state(level.block(x, y, z)).has(kStateWater)) continue;
            if (!goat && mobs.randomInt(2) == 0) {
                const std::string& on = blockRegistry().type(level.block(x, y - 1, z)).name;
                if (on != "lily_pad" && on != "big_dripleaf") continue;
            }
            const double flat = std::hypot(x + 0.5 - m.x, z + 0.5 - m.z), dx = (x + 0.5 - m.x) / flat, dz = (z + 0.5 - m.z) / flat;
            const double reach = flat - 0.5, rise = y - m.y;  // (half a block short of the middle)
            if (reach <= 0.0) continue;
            const int first = mobs.randomInt(4);
            for (int k = 0; k < 4; ++k) {
                const double angle = (65.0 + 5.0 * ((first + k) % 4)) * 3.14159265358979 / 180.0;
                // thrown at that angle it comes down on the spot at the speed v with v^2 = g d^2 / (2 cos^2 a (d tan a - rise))
                const double under = 2.0 * std::cos(angle) * std::cos(angle) * (reach * std::tan(angle) - rise);
                if (under <= 0.0) continue;
                const double v = std::sqrt(0.08 * reach * reach / under);
                if (v > 1.5) continue;
                const std::array<double, 3> push{dx * v * std::cos(angle), v * std::sin(angle), dz * v * std::cos(angle)};
                if (!leapClear(push[0], push[1], push[2], reach)) continue;
                m.leapPush = {push[0] * 0.95, push[1] * 0.95, push[2] * 0.95};
                m.leapCrouch = 40;
                return true;
            }
        }
        m.leapWait = goat ? 300 + mobs.randomInt(301) : 50 + mobs.randomInt(21);  // (nowhere to go: half the wait)
        return false;
    }

    // SnifferAi's dig: once its 9600-tick wait is over, now and then where it stands on a block it can dig in (#sniffer_diggable_block) it
    // stops, sniffs and digs for 160 ticks (SnifferAnimation.SNIFFER_DIG), and up comes gameplay/sniffer_digging (a torchflower seed or a pitcher pod).
    // ponytail: no searching walk to a far spot, no remembered dug cells.
    bool dig() {
        if (m.digCooldown > 0) --m.digCooldown;
        if (m.digTicks > 0) {
            stop();
            lookAhead();
            if (m.digTicks % 20 == 0 && mobs.host_.sound) mobs.host_.sound("entity.sniffer.digging", m.x, m.y, m.z, 1.0f, 1.0f, false);
            if (--m.digTicks == 0) {
                const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
                const double hx = m.x - std::sin(yr) * 2.25, hz = m.z + std::cos(yr) * 2.25;  // (at its nose)
                if (mobs.host_.dropLoot) mobs.host_.dropLoot("gameplay/sniffer_digging", hx, m.y + 0.2, hz);
                if (mobs.host_.sound) mobs.host_.sound("entity.sniffer.drop_seed", m.x, m.y, m.z, 1.0f, 1.0f, false);
                m.digCooldown = 9600;
            }
            return true;
        }
        if (m.digCooldown > 0 || !m.onGround || m.growth < 0 || mobs.randomInt(200) != 0) return false;
        static const char* const kDiggable[] = {"dirt", "grass_block", "podzol", "coarse_dirt", "rooted_dirt", "moss_block", "pale_moss_block", "mud", "muddy_mangrove_roots"};
        const std::string& below = blockRegistry().type(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).name;
        if (std::none_of(std::begin(kDiggable), std::end(kDiggable), [&](const char* n) { return below == n; })) return false;
        m.digTicks = 160;
        if (mobs.host_.sound) mobs.host_.sound("entity.sniffer.sniffing", m.x, m.y, m.z, 1.0f, 1.0f, false);
        return true;
    }

    // Armadillo: hurt, or with an undead mob or a sprinting (or riding) player within 7, it rolls up and stays put; it unrolls once nothing
    // has scared it for 60 ticks (ArmadilloAi / Armadillo.isScaredBy). Rolled up it takes (damage - 1) / 2 (Mobs::hurt).
    // Out of it again it unrolls over 30 ticks (UNROLLING) before it moves. With the danger still there it peeks out
    // now and then (every 150 to 450 ticks: ArmadilloBallUp.pickNextPeekTimer).
    bool rollUp() {
        bool scared = m.panic > 0;
        if (!scared && distSq < 49.0 && in.playerPushable && (in.playerSprinting || in.mount != 0)) scared = true;
        if (!scared && (m.age + m.id) % 5 == 0) {
            for (const Mob& o : mobs.mobs_) {
                if (o.dead() || (o.species->traits & kMobBurnsInDaylight) == 0) continue;  // (the undead: they burn by day; ponytail for #undead)
                if ((o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z) < 49.0) {
                    scared = true;
                    break;
                }
            }
        }
        if (scared) {
            if (m.rolled <= 0) {
                if (mobs.host_.sound) mobs.host_.sound("entity.armadillo.roll", m.x, m.y, m.z, 1.0f, 1.0f, false);
                m.shellTicks = 0;
            }
            if (m.rolled < 55) m.peekWait = 150 + mobs.randomInt(301);  // (the danger is new, or back)
            m.rolled = 60;
            m.panic = 0;
        } else if (m.rolled > 0 && --m.rolled == 0) {
            m.rolled = -30;
            if (mobs.host_.sound) mobs.host_.sound("entity.armadillo.unroll_start", m.x, m.y, m.z, 1.0f, 1.0f, false);
        } else if (m.rolled < 0 && ++m.rolled == 0 && mobs.host_.sound) {
            mobs.host_.sound("entity.armadillo.unroll_finish", m.x, m.y, m.z, 1.0f, 1.0f, false);
        }
        if (m.rolled > 0) ++m.shellTicks;
        if (m.peekTime > 0) --m.peekTime;
        if (m.rolled >= 55 && --m.peekWait <= 0 && m.onGround) {
            m.peekWait = 150 + mobs.randomInt(301);
            m.peekTime = 50;  // (ArmadilloAnimation.ARMADILLO_PEEK: two and a half seconds)
            if (mobs.host_.sound) mobs.host_.sound("entity.armadillo.peek", m.x, m.y, m.z, 1.0f, 1.0f, false);
        }
        if (m.rolled == 0) return false;
        stop();
        lookAhead();
        return true;
    }

    // Armadillo.scuteTime: an adult sheds a scute every 6000 to 11999 ticks.
    void shedScute() {
        if (m.growth < 0) return;
        if (m.scuteTicks <= 0) {
            m.scuteTicks = 6000 + mobs.randomInt(6000);
            return;
        }
        if (--m.scuteTicks > 0) return;
        if (mobs.host_.sound) mobs.host_.sound("entity.armadillo.scute_drop", m.x, m.y, m.z, 1.0f, 1.0f + (mobs.random() - mobs.random()) * 0.2f, false);
        if (const auto scute = itemRegistry().find("armadillo_scute"); scute && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*scute, 1), m.x, m.y + 0.2, m.z);
    }

    // Goat.dropHorn (RamTarget into a #snaps_goat_horn block ahead: the overworld's logs, stone, packed ice, iron, coal, copper and emerald
    // ore): one horn it still has comes off, a goat horn of a regular or a screaming instrument. ponytail: the tag written out.
    void snapHorn() {
        if (m.horns == 0 || !mobs.host_.dropItem) return;
        const double yr = static_cast<double>(m.ramYaw) / static_cast<double>(kDegrees);
        const int ax = fl(m.x - std::sin(yr) * (m.width * 0.5 + 0.5)), az = fl(m.z + std::cos(yr) * (m.width * 0.5 + 0.5));
        bool snaps = false;
        for (int dy = 0; dy <= 1 && !snaps; ++dy) {
            const std::string& n = blockRegistry().type(level.block(ax, fl(m.y) + dy, az)).name;
            snaps = (n.ends_with("_log") && !n.starts_with("stripped_") && n != "crimson_stem") || n == "stone" || n == "packed_ice" || n == "iron_ore" || n == "coal_ore" ||
                    n == "copper_ore" || n == "emerald_ore";
        }
        if (!snaps) return;
        const int which = m.horns == 3 ? 1 + mobs.randomInt(2) : m.horns;
        m.horns &= ~which;
        static const char* const kRegular[4] = {"ponder", "sing", "seek", "feel"};
        static const char* const kScreaming[4] = {"admire", "call", "yearn", "dream"};
        if (const auto horn = itemRegistry().find("goat_horn")) {
            ItemStack s(*horn, 1);
            s.components = std::string("[instrument=\"minecraft:") + (m.screaming ? kScreaming : kRegular)[mobs.randomInt(4)] + "_goat_horn\"]";
            mobs.host_.dropItem(s, m.x, m.y + 0.5, m.z);
        }
        if (mobs.host_.sound) mobs.host_.sound(m.screaming ? "entity.goat.screaming.horn_break" : "entity.goat.horn_break", m.x, m.y, m.z, 1.0f, 1.0f, false);
    }

    // FrogAi's LAY_SPAWN (TryLaySpawnOnWaterNearLand) and TurtleLayEggGoal: carrying spawn, a frog goes to still water with air over it within 8
    // and lays frogspawn on it; carrying eggs, a turtle goes to sand with air over it, digs for 200 ticks and lays one to four turtle eggs.
    // Both then hatch by the block's random ticks (BlockPhysics). ponytail: the nearest such place, not the turtle's home beach; one search a second.
    // TurtleGoHomeGoal: a turtle carrying eggs, or (one time in 350 a tick) one more than 64 from home, goes back to the spot it was
    // spawned at until it is within 7; TurtleLayEggGoal then lays them on sand near there (only with home within 9).
    bool turtleHome() {
        if (!m.home || m.growth < 0) return false;
        const auto [hx, hy, hz] = *m.home;
        const double ex = hx + 0.5 - m.x, ey = hy - m.y, ez = hz + 0.5 - m.z, d = ex * ex + ey * ey + ez * ez;
        if (!m.goingHome) m.goingHome = (m.hasEgg && d > 9.0 * 9.0) || (d > 64.0 * 64.0 && mobs.randomInt(350) == 0);
        if (!m.goingHome) return false;
        if (d < 7.0 * 7.0) {
            m.goingHome = false;
            return false;
        }
        walkTo(hx + 0.5, hy, hz + 0.5, 1.0f);
        return true;
    }

    // StriderGoToLavaGoal: a strider out of lava walks to lava within 8 (looked for once a second).
    bool striderToLava() {
        if (m.farmAt && !blockRegistry().state(level.block((*m.farmAt)[0], (*m.farmAt)[1], (*m.farmAt)[2])).has(kStateLava)) m.farmAt.reset();
        if (!m.farmAt && (m.age + m.id) % 20 == 0) {
            double best = 1.0e9;
            for (int dx = -8; dx <= 8; ++dx) {
                for (int dz = -8; dz <= 8; ++dz) {
                    for (int dy = -2; dy <= 1; ++dy) {
                        const int x = fl(m.x) + dx, y = fl(m.y) + dy, z = fl(m.z) + dz;
                        const double d = dx * dx + dz * dz + dy * dy;
                        if (d < best && blockRegistry().state(level.block(x, y, z)).has(kStateLava)) best = d, m.farmAt = std::array<int, 3>{x, y, z};
                    }
                }
            }
        }
        if (!m.farmAt) return false;
        walkTo((*m.farmAt)[0] + 0.5, (*m.farmAt)[1] + 1, (*m.farmAt)[2] + 0.5, 1.0f);
        return true;
    }

    bool layEggs(bool frog) {
        if (!m.hasEgg || !mobs.host_.setBlock) return false;
        if (!frog && m.home) {  // (TurtleLayEggGoal: only with home within 9)
            const double ex = (*m.home)[0] + 0.5 - m.x, ez = (*m.home)[2] + 0.5 - m.z;
            if (ex * ex + ez * ez > 9.0 * 9.0) return false;
        }
        const BlockRegistry& registry = blockRegistry();
        const auto fits = [&](int x, int y, int z) {
            const Block b = level.block(x, y, z);
            if (!registry.state(level.block(x, y + 1, z)).has(kStateAir)) return false;
            if (frog) return registry.state(b).has(kStateWater) && registry.state(b).fluidLevel == 0;
            const std::string& n = registry.type(b).name;
            return n == "sand" || n == "red_sand" || n == "suspicious_sand";
        };
        if (m.farmAt && !fits((*m.farmAt)[0], (*m.farmAt)[1], (*m.farmAt)[2])) m.farmAt.reset();
        if (!m.farmAt && (m.age + m.id) % 20 == 0) {
            double best = 1.0e9;
            for (int dx = -8; dx <= 8; ++dx) {
                for (int dz = -8; dz <= 8; ++dz) {
                    for (int dy = -2; dy <= 1; ++dy) {
                        const int x = fl(m.x) + dx, y = fl(m.y) + dy, z = fl(m.z) + dz;
                        const double d = dx * dx + dz * dz + dy * dy;
                        if (d < best && fits(x, y, z)) best = d, m.farmAt = std::array<int, 3>{x, y, z};
                    }
                }
            }
        }
        if (!m.farmAt) return false;
        const auto [x, y, z] = *m.farmAt;
        const double ex = x + 0.5 - m.x, ez = z + 0.5 - m.z;
        if (ex * ex + ez * ez > (frog ? 4.0 : 0.5) || (!frog && std::abs(m.y - (y + 1)) > 0.5)) {
            walkTo(x + 0.5, y + 1, z + 0.5, 1.0f);
            m.layTicks = 0;
            return true;
        }
        stop();
        if (!frog && ++m.layTicks < 200) return true;  // (digging in)
        if (const auto egg = registry.find(frog ? "frogspawn" : "turtle_egg")) {
            mobs.host_.setBlock(x, y + 1, z, frog ? *egg : registry.with(*egg, "eggs", std::to_string(1 + mobs.randomInt(4))));
            if (mobs.host_.sound) mobs.host_.sound(frog ? "entity.frog.lay_spawn" : "entity.turtle.lay_egg", m.x, m.y, m.z, frog ? 1.0f : 0.3f, 0.9f + mobs.random() * 0.2f, false);
        }
        m.hasEgg = false;
        m.layTicks = 0;
        m.farmAt.reset();
        if (!frog) m.inLove = 600;
        return true;
    }

    // ---- a fox (Fox's goals) ----
    // SleepGoal: by day, under cover (no sky above it), with nothing to watch out for (a player not sneaking, or a monster, within 12 across and
    // 6 up or down), it lies down until night, a threat or a blow; then 0 to 139 ticks before it may again. ponytail: "no sky" is any block
    // above it within 32, not the sky light.
    bool foxSleep() {
        const auto threat = [&] {
            if (in.playerPushable && !in.playerSneaking && std::abs(dx) < 12.0 && std::abs(dz) < 12.0 && std::abs(dy) < 6.0) return true;
            for (const Mob& o : mobs.mobs_) {
                if (!o.dead() && o.species->kind == MobKind::Hostile && std::abs(o.x - m.x) < 12.0 && std::abs(o.z - m.z) < 12.0 && std::abs(o.y - m.y) < 6.0) return true;
            }
            return false;
        };
        const auto covered = [&] {
            for (int y = fl(m.y + m.height); y < fl(m.y) + 32; ++y) {
                if (!blockRegistry().state(level.block(fl(m.x), y, fl(m.z))).has(kStateAir)) return true;
            }
            return false;
        };
        if (m.foxSleeping) {
            if (in.night || ((m.age + m.id) % 10 == 0 && threat())) {
                m.foxSleeping = false;
                m.cooldown = mobs.randomInt(140);
                return false;
            }
            stop();
            return true;
        }
        if (m.cooldown > 0) return --m.cooldown, false;
        if (in.night || in.thundering || !m.onGround || m.inWater || (m.age + m.id) % 10 != 0 || !covered() || threat()) return false;
        m.foxSleeping = true;
        m.crouch = 0.0f;
        stop();
        return true;
    }
    // AvoidEntityGoal: from a player who is not sneaking (16), a wild wolf or a polar bear (8), in sight: away at 1.4, at 1.6 within 7.
    bool foxAvoid() {
        static const MobSpecies* const wolf = mobSpecies("wolf");
        static const MobSpecies* const bear = mobSpecies("polar_bear");
        double tx = 0.0, tz = 0.0, best = 1.0e9;
        if (in.playerTargetable && !in.playerSneaking && distSq < 256.0 && canSeePlayer()) best = distSq, tx = in.player[0], tz = in.player[2];
        for (const Mob& o : mobs.mobs_) {
            if (o.dead() || (o.species != bear && (o.species != wolf || o.tamed))) continue;
            const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
            if (d < 64.0 && d < best) best = d, tx = o.x, tz = o.z;
        }
        if (best > 1.0e8) return false;
        const double ax = m.x - tx, az = m.z - tz, len = std::max(1.0e-3, std::sqrt(ax * ax + az * az));
        if (m.pathIndex >= m.path.size() || m.age % 20 == 0) walkTo(m.x + ax / len * 10.0, m.y, m.z + az / len * 10.0, best < 49.0 ? 1.6f : 1.4f);
        else follow(best < 49.0 ? 1.6f : 1.4f);
        lookAhead();
        return true;
    }
    // StalkPreyGoal and FoxPounceGoal: a chicken or rabbit it hunts, once within 6, it crouches (0.2 a tick, to 3) and holds still; fully crouched it
    // pounces (0.8 toward it, 0.9 up); after landing the chase goes on (MeleeAttackGoal). Fish it just chases.
    bool foxStalk() {
        if (m.pouncing) {
            if (m.onGround && m.vy <= 0.0) m.pouncing = false, m.crouch = 0.0f;
            return m.pouncing;
        }
        Mob* t = mobTarget();
        const std::string_view tid = t != nullptr ? std::string_view(t->species->id) : std::string_view();
        if (tid != "chicken" && tid != "rabbit") return m.crouch = 0.0f, false;
        const double ex = t->x - m.x, ez = t->z - m.z, d2 = ex * ex + ez * ez;
        if (d2 > 36.0 && m.crouch <= 0.0f) return false;
        stop();
        lookAt(t->x, t->eyeY(), t->z);
        turnBody(yawTo(ex, ez), 30.0f);
        m.crouch = std::min(3.0f, m.crouch + 0.2f);
        if (m.crouch >= 3.0f && m.onGround) {
            const double len = std::max(1.0e-3, std::sqrt(d2 + (t->y - m.y) * (t->y - m.y)));
            m.vx += ex / len * 0.8;
            m.vy = 0.9;
            m.vz += ez / len * 0.8;
            m.pouncing = true;
        }
        return true;
    }
    // SearchForItemsGoal and Fox.pickUpItem: with its mouth empty (or holding something it cannot eat, and food lies there), nothing to hunt, now
    // and then it goes to an item within 8 and takes one of it in its mouth. Fox.tick: food held 600 ticks after it last ate is eaten.
    // FoxEatBerriesGoal: a ripe sweet berry bush within 12 is picked (back to age 1): one to two berries (three when it was full), one in its mouth.
    bool foxItems() {
        ++m.heldTicks;
        const auto edible = [](const std::string& name) {
            const auto it = itemRegistry().find(name);
            return it && itemRegistry().item(*it).food.has_value();
        };
        if (!m.mainHand.empty() && edible(m.mainHand) && m.heldTicks > 600 && m.onGround && m.targetMob == 0) {
            if (mobs.host_.sound) mobs.host_.sound("entity.fox.eat", m.x, m.y, m.z, 1.0f, 1.0f, false);
            m.mainHand.clear();
            m.keepsGear[4] = false;
            m.heldTicks = 0;
            m.health = std::min(m.maxHealth > 0.0f ? m.maxHealth : sp().health, m.health + 1.0f);
            return false;
        }
        if (m.targetMob != 0) return false;
        if (m.mainHand.empty() && mobs.host_.findItem && mobs.host_.grabItem) {
            if (const auto at = mobs.host_.findItem("", m.x, m.y, m.z, 8.0)) {
                const double ex = (*at)[0] - m.x, ez = (*at)[2] - m.z;
                if (ex * ex + ez * ez < 1.5) {
                    ItemStack s = mobs.host_.grabItem(static_cast<int>((*at)[3]));
                    if (s.isEmpty()) return false;
                    setGear(m, 4, s.copyWithCount(1));
                    m.keepsGear[4] = true;
                    if (s.count > 1 && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(s.item, s.count - 1), m.x, m.y + 0.2, m.z);
                    return false;
                }
                if (mobs.randomInt(10) == 0 || m.pathIndex < m.path.size()) {
                    if (m.pathIndex >= m.path.size()) walkTo((*at)[0], (*at)[1], (*at)[2], 1.2f);
                    else follow(1.2f);
                    return true;
                }
            }
        }
        if (!in.mobGriefing || !mobs.host_.setBlock) return false;
        const BlockRegistry& registry = blockRegistry();
        const auto ripe = [&](int x, int y, int z) {
            const Block b = level.block(x, y, z);
            return registry.type(b).name == "sweet_berry_bush" && std::atoi(std::string(registry.get(b, "age")).c_str()) >= 2;
        };
        if (m.farmAt && !ripe((*m.farmAt)[0], (*m.farmAt)[1], (*m.farmAt)[2])) m.farmAt.reset();
        if (!m.farmAt && mobs.randomInt(300) == 0) {
            for (int r = 1; r <= 12 && !m.farmAt; ++r) {
                for (int x = -r; x <= r && !m.farmAt; ++x) {
                    for (int z = -r; z <= r && !m.farmAt; ++z) {
                        if (std::abs(x) != r && std::abs(z) != r) continue;
                        for (int y = -1; y <= 1 && !m.farmAt; ++y) {
                            if (ripe(fl(m.x) + x, fl(m.y) + y, fl(m.z) + z)) m.farmAt = std::array<int, 3>{fl(m.x) + x, fl(m.y) + y, fl(m.z) + z};
                        }
                    }
                }
            }
        }
        if (!m.farmAt) return false;
        const auto [bx, by, bz] = *m.farmAt;
        const double ex = bx + 0.5 - m.x, ez = bz + 0.5 - m.z;
        if (ex * ex + ez * ez > 2.0) {
            if (m.pathIndex >= m.path.size()) walkTo(bx + 0.5, by, bz + 0.5, 1.2f);
            else follow(1.2f);
            return true;
        }
        const Block bush = level.block(bx, by, bz);
        const int age = std::atoi(std::string(registry.get(bush, "age")).c_str());
        int n = 1 + mobs.randomInt(2) + (age == 3 ? 1 : 0);
        if (m.mainHand.empty()) m.mainHand = "sweet_berries", m.keepsGear[4] = true, --n;
        if (const auto berries = itemRegistry().find("sweet_berries"); berries && n > 0 && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*berries, n), bx + 0.5, by + 0.5, bz + 0.5);
        if (mobs.host_.sound) mobs.host_.sound("block.sweet_berry_bush.pick_berries", bx + 0.5, by + 0.5, bz + 0.5, 1.0f, 0.8f + mobs.random() * 0.4f, false);
        mobs.host_.setBlock(bx, by, bz, registry.with(bush, "age", "1"));
        m.farmAt.reset();
        return true;
    }

    // ---- a panda (Panda's goals; its genes: pandaGene) ----
    // canPerformAction: not on its back, cowering, eating, rolling or sitting. Worried in a thunderstorm it cowers where it is; lazy, now and then
    // it lies on its back (1 in 400 a tick; up again 1 in 2000); a playful one or a cub rolls over (1 in 60, a cub 1 in 500); a cub sneezes (a
    // weak one 1 in 500, others 1 in 6000), the pandas round it jump, and one sneeze in 700 drops a slime ball. With bamboo or cake lying within 6
    // it walks over, picks it up, sits and eats (gone after 100 ticks; then 10 to 59 s before it sits again, lazy, or 10 to 159). Worried, it
    // keeps 8 from the player. In love with fewer than 8 bamboo within 8 it shakes its head and does not breed (PandaBreedGoal).
    // ponytail: no held item drawn, no eating particles.
    bool panda() {
        const std::string gene = pandaGene(m);
        if (m.unhappy > 0) --m.unhappy;
        if (m.cooldown > 0) --m.cooldown;
        if (m.sneezeTicks > 0 && ++m.sneezeTicks > 20) {
            m.sneezeTicks = 0;
            if (mobs.host_.sound) mobs.host_.sound("entity.panda.sneeze", m.x, m.y, m.z, 1.0f, 1.0f, false);
            for (Mob& o : mobs.mobs_) {
                if (o.species == m.species && &o != &m && o.growth >= 0 && o.onGround && !o.inWater && std::abs(o.x - m.x) < 10.0 && std::abs(o.z - m.z) < 10.0 && std::abs(o.y - m.y) < 10.0) o.vy = 0.42;
            }
            if (mobs.randomInt(700) == 0 && in.mobGriefing) {
                if (const auto slime = itemRegistry().find("slime_ball"); slime && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(*slime, 1), m.x, m.y + 0.5, m.z);
            }
        } else if (m.sneezeTicks == 1 && mobs.host_.sound) {
            mobs.host_.sound("entity.panda.pre_sneeze", m.x, m.y, m.z, 1.0f, 1.0f, false);
        }
        if (gene == "worried" && in.thundering && !m.inWater) {  // (Panda.isScared)
            stop();
            lookAhead();
            return true;
        }
        if (m.lieOnBack) {
            if (m.inWater || (gene != "lazy" && mobs.randomInt(600) == 1) || mobs.randomInt(2000) == 1) m.lieOnBack = false;
            else return stop(), true;
        }
        if (m.rollTicks > 0) {
            const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees), g = m.growth < 0 ? 0.1 : 0.2;
            if (m.rollTicks == 7 || m.rollTicks == 15 || m.rollTicks == 23) m.vx = 0.0, m.vz = 0.0, m.vy = m.onGround ? 0.27 : m.vy;
            else m.vx = -std::sin(yr) * g, m.vz = std::cos(yr) * g;
            if (m.rollTicks == 1) m.vy = 0.27;
            if (++m.rollTicks > 32) m.rollTicks = 0;
            m.path.clear();
            m.moveSpeed = 0.0f;
            return true;
        }
        if (m.sitTicks > 0) {
            stop();
            ++m.sitTicks;
            if (m.sitTicks % 20 == 0 && !m.mainHand.empty() && mobs.host_.sound) mobs.host_.sound("entity.panda.eat", m.x, m.y, m.z, 1.0f, 1.0f, false);
            if (m.sitTicks > 100 && (m.mainHand.empty() || mobs.randomInt(20) == 1)) {
                m.mainHand.clear();
                m.keepsGear[4] = false;
                m.sitTicks = 0;
                m.cooldown = (gene == "lazy" ? 10 + mobs.randomInt(50) : 10 + mobs.randomInt(150)) * 20;
            }
            return true;
        }
        const bool free = m.sneezeTicks == 0 && m.onGround;
        if (free && m.growth < 0 && mobs.randomInt(gene == "weak" ? 500 : 6000) == 1) m.sneezeTicks = 1;
        if (free && gene == "lazy" && mobs.randomInt(400) == 1) return m.lieOnBack = true, stop(), true;
        if (free && (m.growth < 0 || gene == "playful") && mobs.randomInt(gene == "playful" ? 60 : 500) == 1) return m.rollTicks = 1, true;
        if (m.growth >= 0 && !m.inWater && m.cooldown <= 0 && m.unhappy == 0) {
            if (!m.mainHand.empty()) return m.sitTicks = 1, true;
            if (mobs.host_.findItem && mobs.host_.grabItem && (m.age + m.id) % 10 == 0) {
                auto at = mobs.host_.findItem("bamboo", m.x, m.y, m.z, 6.0);
                if (!at) at = mobs.host_.findItem("cake", m.x, m.y, m.z, 6.0);
                if (at) {
                    const double ex = (*at)[0] - m.x, ez = (*at)[2] - m.z;
                    if (ex * ex + ez * ez < 2.0) {
                        ItemStack s = mobs.host_.grabItem(static_cast<int>((*at)[3]));
                        if (!s.isEmpty()) {
                            setGear(m, 4, s.copyWithCount(1));
                            m.keepsGear[4] = true;
                            if (s.count > 1 && mobs.host_.dropItem) mobs.host_.dropItem(ItemStack(s.item, s.count - 1), m.x, m.y + 0.2, m.z);
                            m.sitTicks = 1;
                            return true;
                        }
                    } else {
                        walkTo((*at)[0], (*at)[1], (*at)[2], 1.2f);
                        return true;
                    }
                }
            }
        }
        if (m.inLove > 0 && m.unhappy == 0 && (m.age + m.id) % 20 == 0) {
            int bamboo = 0;
            for (int x = -8; x <= 8 && bamboo < 8; ++x) {
                for (int z = -8; z <= 8 && bamboo < 8; ++z) {
                    for (int y = -1; y <= 1; ++y) bamboo += blockRegistry().type(level.block(fl(m.x) + x, fl(m.y) + y, fl(m.z) + z)).name == "bamboo" ? 1 : 0;
                }
            }
            if (bamboo < 8) m.unhappy = 32;
        }
        if (m.unhappy > 0) return stop(), true;
        if (gene == "worried" && in.playerTargetable && distSq < 64.0 && canSeePlayer()) {
            const double ax = m.x - in.player[0], az = m.z - in.player[2], len = std::max(1.0e-3, std::sqrt(ax * ax + az * az));
            if (m.pathIndex >= m.path.size()) walkTo(m.x + ax / len * 8.0, m.y, m.z + az / len * 8.0, 2.0f);
            else follow(2.0f);
            return true;
        }
        return false;
    }

    // ---- zombies (BreakDoorGoal, ZombieAttackTurtleEggGoal) ----
    // A zombie that can (one in ten times the special multiplier at spawn; not a drowned), on Hard, pressed against a closed wooden door, beats on
    // it (the sound one tick in 20) and after 240 ticks the door is gone. ponytail: the door just ahead at its feet or head, not its path's next node.
    void breakDoor() {
        if (!m.breaksDoors || in.difficulty < 3 || !m.horizontalCollision || !mobs.host_.setBlock) {
            m.doorTicks = 0;
            return;
        }
        const BlockRegistry& registry = blockRegistry();
        const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        const int ax = fl(m.x - std::sin(yr) * 0.8), az = fl(m.z + std::cos(yr) * 0.8);
        for (int dy = 0; dy <= 1; ++dy) {
            const int y = fl(m.y) + dy;
            const Block b = level.block(ax, y, az);
            const std::string& n = registry.type(b).name;
            if (!n.ends_with("_door") || n == "iron_door" || registry.get(b, "open") == "true") continue;
            if (mobs.randomInt(20) == 0 && mobs.host_.sound) mobs.host_.sound("entity.zombie.attack_wooden_door", ax + 0.5, y + 0.5, az + 0.5, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            if (++m.doorTicks < 240) return;
            const int low = registry.get(b, "half") == "upper" ? y - 1 : y;
            const Block air = registry.find("air").value_or(Block::Air);
            mobs.host_.setBlock(ax, low + 1, az, air);
            mobs.host_.setBlock(ax, low, az, air);
            if (mobs.host_.sound) mobs.host_.sound("entity.zombie.break_wooden_door", ax + 0.5, low + 0.5, az + 0.5, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            m.doorTicks = 0;
            return;
        }
        m.doorTicks = 0;
    }
    // With nothing to chase it goes to a turtle egg within 24 (3 up or down), stamps on it 60 ticks and it breaks (mob_griefing).
    // ponytail: looked for one tick in 200, nearest first by rings.
    bool stompEggs() {
        if (!in.mobGriefing || !mobs.host_.setBlock) return false;
        const BlockRegistry& registry = blockRegistry();
        const BlockType* seen = nullptr;  // (the kind asked last: the search looks at 17,000 blocks, most of a few kinds)
        bool seenEgg = false;
        const auto egg = [&](int x, int y, int z) {
            const BlockType& type = registry.type(level.block(x, y, z));
            if (&type != seen) seen = &type, seenEgg = type.name == "turtle_egg";
            return seenEgg;
        };
        if (m.farmAt && !egg((*m.farmAt)[0], (*m.farmAt)[1], (*m.farmAt)[2])) m.farmAt.reset(), m.layTicks = 0;
        if (!m.farmAt && mobs.randomInt(200) == 0) {
            bool any = false;  // (nearly never: a look at the sections' palettes says so)
            const int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
            level.find(bx - 24, by - 3, bz - 24, bx + 24, by + 3, bz + 24, [&](Block b) { return b != Block::Air && registry.type(b).name == "turtle_egg"; }, [&](int, int, int, Block) { any = true; });
            for (int r = 0; any && r <= 24 && !m.farmAt; ++r) {
                for (int x = -r; x <= r && !m.farmAt; ++x) {
                    for (int z = -r; z <= r && !m.farmAt; ++z) {
                        if (std::abs(x) != r && std::abs(z) != r) continue;
                        for (int y = -3; y <= 3 && !m.farmAt; ++y) {
                            if (egg(fl(m.x) + x, fl(m.y) + y, fl(m.z) + z)) m.farmAt = std::array<int, 3>{fl(m.x) + x, fl(m.y) + y, fl(m.z) + z};
                        }
                    }
                }
            }
        }
        if (!m.farmAt) return false;
        const auto [x, y, z] = *m.farmAt;
        const double ex = x + 0.5 - m.x, ez = z + 0.5 - m.z;
        if (ex * ex + ez * ez > 1.5 || std::abs(m.y - y) > 1.5) {
            if (m.pathIndex >= m.path.size()) walkTo(x + 0.5, y, z + 0.5, 1.0f);
            else follow(1.0f);
            m.layTicks = 0;
            return true;
        }
        stop();
        if (++m.layTicks % 2 == 0 && mobs.host_.sound) mobs.host_.sound("entity.zombie.destroy_egg", x + 0.5, y, z + 0.5, 0.5f, 0.9f + mobs.random() * 0.2f, true);
        if (m.layTicks > 60) {
            mobs.host_.setBlock(x, y, z, registry.find("air").value_or(Block::Air));
            if (mobs.host_.sound) mobs.host_.sound("entity.turtle.egg_break", x + 0.5, y, z + 0.5, 0.7f, 0.9f + mobs.random() * 0.2f, true);
            m.farmAt.reset();
            m.layTicks = 0;
        }
        return true;
    }

    // InteractWithDoor: a villager pressed against a closed wooden door opens it, and shuts it once it is two blocks past.
    void villagerDoor() {
        const BlockRegistry& registry = blockRegistry();
        if (!mobs.host_.setBlock) return;
        if (m.openedDoor) {
            const auto [x, y, z] = *m.openedDoor;
            if ((x + 0.5 - m.x) * (x + 0.5 - m.x) + (z + 0.5 - m.z) * (z + 0.5 - m.z) > 4.0) {
                const Block b = level.block(x, y, z);
                if (registry.type(b).name.ends_with("_door") && registry.get(b, "open") == "true") {
                    mobs.host_.setBlock(x, y, z, registry.with(b, "open", "false"));
                    const Block top = level.block(x, y + 1, z);
                    if (registry.type(top).name == registry.type(b).name) mobs.host_.setBlock(x, y + 1, z, registry.with(top, "open", "false"));
                    if (mobs.host_.sound) mobs.host_.sound("block.wooden_door.close", x + 0.5, y + 0.5, z + 0.5, 1.0f, 0.9f + mobs.random() * 0.1f, false);
                }
                m.openedDoor.reset();
            }
            return;
        }
        if (!m.horizontalCollision) return;
        const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        const int ax = fl(m.x - std::sin(yr) * 0.8), az = fl(m.z + std::cos(yr) * 0.8), y = fl(m.y);
        const Block b = level.block(ax, y, az);
        const std::string& n = registry.type(b).name;
        if (!n.ends_with("_door") || n == "iron_door" || registry.get(b, "half") != "lower" || registry.get(b, "open") == "true") return;
        mobs.host_.setBlock(ax, y, az, registry.with(b, "open", "true"));
        const Block top = level.block(ax, y + 1, az);
        if (registry.type(top).name == n) mobs.host_.setBlock(ax, y + 1, az, registry.with(top, "open", "true"));
        if (mobs.host_.sound) mobs.host_.sound("block.wooden_door.open", ax + 0.5, y + 0.5, az + 0.5, 1.0f, 0.9f + mobs.random() * 0.1f, false);
        m.openedDoor = std::array<int, 3>{ax, y, az};
    }

    // RaidGardenGoal (mob_griefing): a rabbit that wants a carrot (none eaten for 40 ticks) goes to a grown carrot crop within 16 (one up
    // or down) and bites it down an age (gone at age 0). ponytail: looked for one tick in 200, not MoveToBlockGoal's search.
    bool raidGarden() {
        if (m.moreCarrotTicks > 0) --m.moreCarrotTicks;
        if (!in.mobGriefing || !mobs.host_.setBlock || m.moreCarrotTicks > 0) return m.farmAt.reset(), false;
        const BlockRegistry& registry = blockRegistry();
        const auto grownCarrot = [&](int x, int y, int z) {
            const Block b = level.block(x, y, z);
            return registry.type(b).name == "carrots" && registry.type(level.block(x, y - 1, z)).name == "farmland" && registry.get(b, "age") == "7";
        };
        if (!m.farmAt && mobs.randomInt(200) == 0) {
            for (int r = 1; r <= 16 && !m.farmAt; ++r) {
                for (int x = -r; x <= r && !m.farmAt; ++x) {
                    for (int z = -r; z <= r && !m.farmAt; ++z) {
                        if (std::abs(x) != r && std::abs(z) != r) continue;
                        for (int y = -1; y <= 1; ++y) {
                            if (grownCarrot(fl(m.x) + x, fl(m.y) + y, fl(m.z) + z)) {
                                m.farmAt = std::array<int, 3>{fl(m.x) + x, fl(m.y) + y, fl(m.z) + z};
                                break;
                            }
                        }
                    }
                }
            }
        }
        if (!m.farmAt) return false;
        const auto c = *m.farmAt;
        if (!grownCarrot(c[0], c[1], c[2])) return m.farmAt.reset(), false;
        const double ex = c[0] + 0.5 - m.x, ez = c[2] + 0.5 - m.z;
        lookAt(c[0] + 0.5, c[1] + 0.5, c[2] + 0.5);
        if (ex * ex + ez * ez > 1.0) {
            walkTo(c[0] + 0.5, c[1], c[2] + 0.5, 1.0f);
            return true;
        }
        const Block b = level.block(c[0], c[1], c[2]);
        const int age = std::atoi(std::string(registry.get(b, "age")).c_str());
        mobs.host_.setBlock(c[0], c[1], c[2], age > 0 ? registry.with(b, "age", std::to_string(age - 1)) : Block::Air);
        if (mobs.host_.sound) mobs.host_.sound("entity.rabbit.ambient", m.x, m.y, m.z, 1.0f, 1.0f, false);
        m.moreCarrotTicks = 40;
        m.farmAt.reset();
        return true;
    }

    // AbstractSkeleton.performRangedAttack (and the illagers'): at the eyes less a fifth, a fifth of the distance higher, 1.6, spread by difficulty.
    void shootArrow() {
        {
            const double ax = in.player[0] - m.x, az = in.player[2] - m.z;
            const double ay = (in.playerEyeY - 0.2) - (m.eyeY() - 0.1);
            const double horizontal = std::sqrt(ax * ax + az * az);
            const double inaccuracy = static_cast<double>(14 - in.difficulty * 4);
            const double dirY = ay + horizontal * 0.2;
            const double len = std::sqrt(ax * ax + dirY * dirY + az * az);
            const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15; };
            const double speed = 1.6;
            mobs.shoot(Projectile::Kind::Arrow, m.x, m.eyeY() - 0.1, m.z, (ax / len + gauss() * 0.0075 * inaccuracy) * speed, (dirY / len + gauss() * 0.0075 * inaccuracy) * speed,
                       (az / len + gauss() * 0.0075 * inaccuracy) * speed, 2.0f, m.id);
            mobs.lastShot().effect = arrowEffect();
            mobs.lastShot().crossbow = m.mainHand == "crossbow";
            if (mobs.host_.sound) mobs.host_.sound(m.mainHand == "crossbow" ? "item.crossbow.shoot" : "entity.skeleton.shoot", m.x, m.eyeY(), m.z, 1.0f, 1.0f / (mobs.random() * 0.4f + 0.8f), true);
        }
    }

    // Witch.aiStep: she drinks what she needs (water breathing under water, fire resistance on fire, healing when hurt, speed when the player
    // is beyond 11 blocks), standing for the 32 ticks it takes with the bottle in her hand; true while she does.
    bool witchDrinks() {
        if (m.drinking != nullptr) {
            stop();
            if (--m.drinkTicks > 0) return true;
            const std::string potion = m.drinking;
            m.drinking = nullptr;
            m.mainHand.clear();
            mobs.potionOnMob(m.id, potion, 1.0, 1.0, false, false);
            return true;
        }
        if (m.mainHand == "potion") m.mainHand.clear();  // (the world was left while she drank)
        const auto has = [&](const char* effect) { return m.effects.level(effect) >= 0; };
        const char* want = nullptr;
        if (mobs.random() < 0.15f && blockRegistry().state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateWater) && !has("water_breathing")) want = "water_breathing";
        else if (mobs.random() < 0.15f && (m.burn > 0 || m.inLava) && !has("fire_resistance")) want = "fire_resistance";
        else if (mobs.random() < 0.05f && m.health < m.topHealth()) want = "healing";
        else if (mobs.random() < 0.5f && m.target != 0 && !has("speed") && distSq > 121.0) want = "swiftness";
        if (want == nullptr) return false;
        m.drinking = want;
        m.drinkTicks = 32;
        m.mainHand = "potion";
        if (mobs.host_.sound) mobs.host_.sound("entity.witch.drink", m.x, m.y, m.z, 1.0f, 0.8f + mobs.random() * 0.4f, true);
        stop();
        return true;
    }

    // Ravager.aiStep: stunned for 40 ticks by a shield it stands still, then it roars for 20 (6 damage at the middle of it to all within 4 but
    // ravagers and illagers, and they are thrown); held up by leaves, it breaks them. True while it does nothing else.
    bool ravager() {
        if (m.horizontalCollision && in.mobGriefing && mobs.host_.witherBreak) {
            const Aabb box = m.box().deflated(-0.2);
            for (int x = fl(box.minX); x <= fl(box.maxX); ++x) {
                for (int y = fl(box.minY); y <= fl(box.maxY); ++y) {
                    for (int z = fl(box.minZ); z <= fl(box.maxZ); ++z) {
                        if (blockRegistry().type(level.block(x, y, z)).name.ends_with("_leaves")) mobs.host_.witherBreak(x, y, z);
                    }
                }
            }
        }
        if (m.stunned > 0) {
            stop();
            if (--m.stunned == 0) {
                m.roaring = 20;
                if (mobs.host_.sound) mobs.host_.sound("entity.ravager.roar", m.x, m.y, m.z, 1.0f, 1.0f, true);
            }
            return true;
        }
        if (m.roaring <= 0) return false;
        stop();
        if (--m.roaring != 10) return true;
        const Aabb box = m.box().deflated(-4.0);
        if (mobs.host_.mobParticles) mobs.host_.mobParticles("poof", m, 40);
        const Aabb player{in.player[0] - in.playerWidth / 2.0, in.player[1], in.player[2] - in.playerWidth / 2.0, in.player[0] + in.playerWidth / 2.0, in.player[1] + in.playerHeight, in.player[2] + in.playerWidth / 2.0};
        if (in.playerTargetable && box.intersects(player)) {
            if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(6.0f, in.difficulty), m.x, m.z, 0.0f);
            mobs.flingPlayerFrom(m);
        }
        std::vector<int> near;
        for (const Mob& o : mobs.mobs_) {
            if (&o != &m && !o.dead() && o.species != m.species && o.vehicle != m.id && box.intersects(o.box())) near.push_back(o.id);
        }
        for (const int id : near) {
            Mob* o = mobs.find(id);
            const std::string_view oid = o->species->id;
            const bool illager = oid == "pillager" || oid == "vindicator" || oid == "evoker" || oid == "illusioner";
            const double ex = o->x - m.x, ez = o->z - m.z, d2 = std::max(ex * ex + ez * ez, 0.001);
            o->vx += ex / d2 * 4.0, o->vy += 0.2, o->vz += ez / d2 * 4.0;
            if (!illager) (void)mobs.hurt(id, 6.0f, m.x, m.z, 0.0f, false, false, m.id);
        }
        return true;
    }

    // RangedAttackGoal(1.0, 60 ticks, 10 blocks) and Witch.performRangedAttack: slowness from 8 blocks on, else poison while the player has
    // 8 health or more, else weakness (close, a time in four), else harming; thrown at the eyes less 1.1, a fifth of the distance higher.
    // ponytail: the player's movement is not led.
    void witch(double dist) {
        const bool sees = canSeePlayer();
        if (dist > 10.0 || !sees) {
            walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        } else {
            m.moveSpeed = 0.0f;
            m.path.clear();
            turnBody(yawTo(dx, dz), 30.0f);
        }
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (!sees || dist > 10.0 || m.shootCooldown > 0) return;
        m.shootCooldown = 60;
        const double xd = in.player[0] - m.x, zd = in.player[2] - m.z;
        const double yd = in.playerEyeY - 1.1 - m.y;
        const double flat = std::sqrt(xd * xd + zd * zd);
        const char* potion = "harming";
        if (flat >= 8.0 && (in.playerEffects & 1) == 0) potion = "slowness";
        else if (in.playerHealth >= 8.0f && (in.playerEffects & 2) == 0) potion = "poison";
        else if (flat <= 3.0 && (in.playerEffects & 4) == 0 && mobs.random() < 0.25f) potion = "weakness";
        const double vy = yd + flat * 0.2;
        const double len = std::sqrt(xd * xd + vy * vy + zd * zd);
        if (len < 1e-6) return;
        const auto gauss = [&] { return static_cast<double>(mobs.random() + mobs.random() + mobs.random() - 1.5f) * 1.15; };
        const double vx0 = (xd / len + gauss() * 0.0075 * 8.0) * 0.75;
        const double vy0 = (vy / len + gauss() * 0.0075 * 8.0) * 0.75;
        const double vz0 = (zd / len + gauss() * 0.0075 * 8.0) * 0.75;
        mobs.throwPotion(potion, m.x, m.eyeY() - 0.1, m.z, vx0, vy0, vz0, m.id);
        if (mobs.host_.sound) mobs.host_.sound("entity.witch.throw", m.x, m.y, m.z, 1.0f, 0.8f + mobs.random() * 0.4f, true);
    }

    void enderman(double dist) {
        // EndermanLookForPlayerGoal.tick: stared at from close by, it steps away; far off, it appears beside the player.
        if (++m.teleportTimer >= 30 && dist > 16.0 && wantsLookTeleport()) {
            m.teleportTimer = 0;
            teleportNear(in.player[0], in.player[1], in.player[2]);
        } else if (dist < 4.0 && m.teleportTimer > 40 && mobs.randomInt(30) == 0) {
            m.teleportTimer = 0;
            teleportRandom();
        }
    }
    // EndermanTakeBlockGoal and EndermanLeaveBlockGoal (mob_griefing), whatever else it is doing: with empty hands, one tick in 20 it takes an
    // #enderman_holdable block near it that nothing solid hides from it; with a block, one tick in 2000 it puts it down on a full block.
    void endermanBlock() {
        if (!in.mobGriefing || !mobs.host_.setBlock || !mobs.host_.blockInTag) return;
        const BlockRegistry& registry = blockRegistry();
        const auto near = [&](double from, double span) { return fl(from + static_cast<double>(mobs.random()) * span); };
        if (m.carried.isEmpty()) {
            if (mobs.randomInt(20) != 0) return;
            const int x = near(m.x - 2.0, 4.0), y = near(m.y, 3.0), z = near(m.z - 2.0, 4.0);
            if (!level.isLoaded(x, z)) return;
            const Block b = level.block(x, y, z);
            if (registry.isAir(b) || !mobs.host_.blockInTag("enderman_holdable", b)) return;
            std::array<int, 3> cell{};
            const double t = clipBlocks(level, {fl(m.x) + 0.5, y + 0.5, fl(m.z) + 0.5}, {x + 0.5, y + 0.5, z + 0.5}, cell);
            if (t <= 1.0 && cell != std::array<int, 3>{x, y, z}) return;
            const Item item = itemRegistry().itemOfBlock(registry.state(b).block);
            if (item == Item::Air) return;
            mobs.host_.setBlock(x, y, z, Block::Air);
            m.carried = ItemStack(item, 1);
            return;
        }
        if (mobs.randomInt(2000) != 0) return;
        const int x = near(m.x - 1.0, 2.0), y = near(m.y, 2.0), z = near(m.z - 1.0, 2.0);
        if (!level.isLoaded(x, z) || !registry.isAir(level.block(x, y, z)) || m.carried.type().blockIndex < 0) return;
        const Block below = level.block(x, y - 1, z), held = registry.defaultState(m.carried.type().blockIndex);
        if (!registry.state(below).has(kStateFullCollision) || registry.type(below).name == "bedrock" || (mobs.host_.canStay && !mobs.host_.canStay(x, y, z, held))) return;
        const Aabb cell{static_cast<double>(x), static_cast<double>(y), static_cast<double>(z), x + 1.0, y + 1.0, z + 1.0};
        for (const Mob& o : mobs.mobs_) {
            if (!o.dead() && o.box().intersects(cell)) return;
        }
        if (std::abs(in.player[0] - x - 0.5) < 0.8 && std::abs(in.player[2] - z - 0.5) < 0.8 && in.player[1] < y + 1.0 && in.player[1] + 1.8 > y) return;
        mobs.host_.setBlock(x, y, z, held);
        m.carried = ItemStack();
    }
    bool wantsLookTeleport() { return mobs.randomInt(3) == 0; }

    bool teleportTo(double x, double y, double z) {
        // EnderMan.teleport: down to the ground, in a place with room and no water.
        int by = fl(y);
        const int bx = fl(x), bz = fl(z);
        if (!level.isLoaded(bx, bz)) return false;
        while (by > kMinY && !mobBlocks(level.block(bx, by - 1, bz))) --by;
        const BlockRegistry& registry = blockRegistry();
        for (int i = 0; i < 3; ++i) {
            if (mobBlocks(level.block(bx, by + i, bz)) || registry.state(level.block(bx, by + i, bz)).has(kStateLiquid)) return false;
        }
        if (registry.state(level.block(bx, by - 1, bz)).has(kStateLiquid)) return false;
        const double ox = m.x, oy = m.y, oz = m.z;
        m.x = bx + 0.5;
        m.y = by;
        m.z = bz + 0.5;
        m.path.clear();
        m.vx = m.vz = 0.0;
        m.vy = 0.0;
        if (mobs.host_.sound) {
            mobs.host_.sound("entity.enderman.teleport", ox, oy, oz, 1.0f, 1.0f, true);
            mobs.host_.sound("entity.enderman.teleport", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        return true;
    }
    bool teleportRandom() {
        for (int tries = 0; tries < 6; ++tries) {
            if (teleportTo(m.x + (static_cast<double>(mobs.random()) - 0.5) * 64.0, m.y + static_cast<double>(mobs.randomInt(64)) - 32.0, m.z + (static_cast<double>(mobs.random()) - 0.5) * 64.0)) return true;
        }
        return false;
    }
    bool teleportNear(double px, double py, double pz) {
        for (int tries = 0; tries < 6; ++tries) {
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = 3.0 + static_cast<double>(mobs.random()) * 3.0;
            if (teleportTo(px + std::cos(a) * r, py + 1.0, pz + std::sin(a) * r)) return true;
        }
        return false;
    }

    // ---- the Ender Dragon (its phases: the holding pattern, the charge at the player, the strafe with dragon fireballs, and the landing:
    // the approach to the portal, sitting there scanning, breathing on the player, and the take-off) ----
    // The 24 points it flies between are worked out once for a dragon, as in the game: far from the island each height is made by the generator
    // (24 of them took the Wii 113 ms).
    void placeDragonPoints(Mobs::DragonRoute& route) {
        if (route.placed) return;
        route.points = dragonNodes([&](int x, int z) {
            if (in.level->isLoaded(x, z)) {
                for (int y = 127; y > 0; --y) {
                    if (blockRegistry().state(in.level->block(x, y, z)).has(kStateFullCollision)) return y + 1;
                }
                return 0;
            }
            return mobs.host_.surfaceY ? mobs.host_.surfaceY(x, z) : 0;
        });
        route.placed = true;
    }

    // One tick of the phase the dragon is in (m.burst: 0 the holding pattern, 1 the charge, 2 the strafe, 3 the approach to the portal, 7 the
    // landing itself, 4 sitting there, 5 the take-off, 6 the last flight). It sets where it flies to, or puts it in another phase.
    void dragonPhase(Mobs::DragonRoute& route, bool hasPlayer, double perchY) {
        if (route.phase != m.burst) {  // (DragonPhaseInstance.begin)
            route.phase = m.burst;
            route.path.clear();
            route.planned = route.flying = false;
            route.count = 0;
            m.flyTimer = 0;
        }
        const auto to = [&](double x, double y, double z) { route.target = {x, y, z}, route.flying = true; };
        const auto far2 = [&](double x, double y, double z) { return (m.x - x) * (m.x - x) + (m.y - y) * (m.y - y) + (m.z - z) * (m.z - z); };
        const double away = route.flying ? far2(route.target[0], route.target[1], route.target[2]) : 0.0;
        const bool there = away < 100.0 || away > 22500.0;
        int crystals = 0;
        for (const Mob& o : mobs.mobs_) crystals += (o.species->traits & kMobCrystal) != 0 && !o.dead() ? 1 : 0;
        const int first = crystals == 0 ? 12 : 0;  // (with no crystal left it keeps to the inner points)
        // EnderDragon.findClosestNode, and findPath: from the point nearest the dragon to `goal`, and on to `end` if there is one.
        const auto closest = [&](double x, double y, double z) {
            placeDragonPoints(route);
            int at = first;
            double best = 1.0e18;
            for (int i = first; i < 24; ++i) {
                const auto& n = route.points[static_cast<std::size_t>(i)];
                const double d = (n[0] - x) * (n[0] - x) + (n[1] - y) * (n[1] - y) + (n[2] - z) * (n[2] - z);
                if (d < best) best = d, at = i;
            }
            return at;
        };
        const auto plan = [&](int from, int goal, std::optional<std::array<int, 3>> end) {
            route.path.clear();
            for (const int n : dragonPath(route.points, from, goal, first)) {
                const auto& at = route.points[static_cast<std::size_t>(n)];
                route.path.push_back({static_cast<int>(at[0]), static_cast<int>(at[1]), static_cast<int>(at[2])});
            }
            if (end) route.path.push_back(*end);
            route.planned = true;
        };
        const auto next = [&] {  // navigateToNextPathNode: the next point, up to 20 blocks over it
            if (route.path.empty()) return;
            const std::array<int, 3> at = route.path.front();
            route.path.erase(route.path.begin());
            to(at[0], at[1] + static_cast<double>(mobs.random()) * 20.0, at[2]);
        };
        // A neighbour of the nearest point, now and then across and the other way round.
        const auto round = [&](int from, bool holding) {
            int goal = from;
            if (mobs.randomInt(8) == 0) route.clockwise = !route.clockwise, goal += 6;
            goal += route.clockwise ? 1 : -1;
            return holding || crystals > 0 ? (goal + 12) % 12 : ((goal - 12) & 7) + 12;
        };
        const auto overPlayer = [&] { return in.player[1] + std::min(0.4 + std::sqrt(dx * dx + dz * dz) / 80.0 - 1.0, 10.0); };
        const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees), lx = -std::sin(yr), lz = std::cos(yr);

        if (m.burst == 6) {  // DragonDeathPhase: with its last health to the portal; it dies within 10 blocks of it
            to(0.5, perchY, 0.5);
            const double d2 = far2(0.5, perchY, 0.5);
            if (d2 < 100.0 || d2 > 22500.0 || m.flyTimer > 600) {
                m.vx = m.vy = m.vz = 0.0;
                m.lastHurt = -1.0f;
                mobs.die(m);
            }
        } else if (m.burst == 3) {  // DragonLandingApproachPhase: round by the points to the side of the portal away from the player, then to it
            if (!there) return;
            if (!route.planned || route.path.empty()) {
                const int from = closest(m.x, m.y, m.z);
                int goal;
                if (const double l = std::hypot(in.player[0], in.player[2]); hasPlayer && l > 1.0e-4) goal = closest(-in.player[0] / l * 40.0, 105.0, -in.player[2] / l * 40.0);
                else goal = hasPlayer ? closest(0.0, 105.0, 0.0) : closest(40.0, perchY, 0.0);
                plan(from, goal, std::array<int, 3>{0, static_cast<int>(perchY), 0});
            }
            next();
            if (route.path.empty()) m.burst = 7;
        } else if (m.burst == 7) {  // DragonLandingPhase: down onto the portal, breathing before it
            to(0.5, perchY, 0.5);
            for (int i = 0; i < 8 && mobs.host_.breathPuff; ++i) {
                const double sx = m.x + lx * 6.5 + (mobs.random() - 0.5f) * 2.0;
                const double sy = m.y + 0.5 + (mobs.random() - 0.5f) * 2.0;
                const double sz = m.z + lz * 6.5 + (mobs.random() - 0.5f) * 2.0;
                mobs.host_.breathPuff(sx, sy, sz, m.vx * 0.92, m.vy * 0.7, m.vz * 0.92);
            }
            if (far2(0.5, perchY, 0.5) < 1.0) {
                m.burst = 4;
                m.flames = 0;
                m.sitHurt = 0.0f;
            }
        } else if (m.burst == 5) {  // DragonTakeoffPhase: to the point ahead of it, and once 10 blocks from the portal round again
            if (!route.planned) {
                const int from = closest(m.x, m.y, m.z);
                const int goal = closest(lx * 28.28, 105.0, lz * 28.28);  // (its look is 45 degrees down as it leaves)
                plan(from, crystals > 0 ? goal % 12 : ((goal - 12) & 7) + 12, std::nullopt);
                next();
            } else if (far2(0.5, perchY + 0.5, 0.5) >= 100.0) {
                m.burst = 0;
            }
        } else if (m.burst == 1) {  // DragonChargePlayerPhase: at where the player was; 10 ticks after it gets there it goes round again
            if (!route.flying) {
                if (!hasPlayer) m.burst = 0;
                else to(in.player[0], in.player[1], in.player[2]);
            } else if (route.count > 0 && route.count++ >= 10) {
                m.burst = 0;
            } else if (there) {
                ++route.count;
            }
        } else if (m.burst == 2) {  // DragonStrafePlayerPhase: by the points to the player, until it has had them before it long enough to spit
            if (!hasPlayer) {
                m.burst = 0;
                return;
            }
            if (!route.planned) {
                const int from = closest(m.x, m.y, m.z);
                const int goal = closest(in.player[0], in.player[1], in.player[2]);
                plan(from, goal, std::array<int, 3>{fl(in.player[0]), fl(overPlayer()), fl(in.player[2])});
                next();
                return;
            }
            double left = away;
            if (route.path.empty()) {
                to(in.player[0], overPlayer(), in.player[2]);
                left = far2(route.target[0], route.target[1], route.target[2]);
            }
            if (left < 100.0 || left > 22500.0) {
                if (route.path.empty()) {
                    const int from = closest(m.x, m.y, m.z);
                    plan(from, round(from, false), std::nullopt);
                }
                next();
            }
            if (distSq < 64.0 * 64.0 && canSeePlayer()) {
                ++route.count;
                const double flat = std::sqrt(dx * dx + dz * dz);
                const double facing = flat < 1.0e-4 ? 0.0 : (dx * lx + dz * lz) / flat;
                if (route.count >= 5 && std::acos(std::clamp(facing, -1.0, 1.0)) * static_cast<double>(kDegrees) + 0.5 < 10.0) {
                    const Aabb head = dragonPartBox(m, 0);
                    const double hx = (head.minX + head.maxX) / 2.0 + lx, hy = head.minY + 1.0, hz = (head.minZ + head.maxZ) / 2.0 + lz;
                    const double vx = in.player[0] - hx, vy = in.player[1] + in.playerHeight * 0.5 - hy, vz = in.player[2] - hz;
                    const double l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
                    if (mobs.host_.sound) {
                        const float high = mobs.random(), low = mobs.random();
                        mobs.host_.sound("entity.ender_dragon.shoot", m.x, m.y, m.z, 10.0f, (high - low) * 0.2f + 1.0f, true);
                    }
                    mobs.shoot(Projectile::Kind::DragonFireball, hx, hy, hz, vx / l, vy / l, vz / l, 6.0f, m.id);
                    m.burst = 0;
                }
            } else if (route.count > 0) {
                --route.count;
            }
        } else if (m.burst == 0) {  // DragonHoldingPatternPhase: from point to point round the island
            if (!there) return;
            if (route.planned && route.path.empty()) {
                // At the end of its way: it lands one time in (crystals + 3), whoever is there; else it goes for a player it may attack, the
                // likelier the nearer the portal they are.
                if (mobs.randomInt(crystals + 3) == 0) {
                    m.burst = 3;
                    return;
                }
                if (hasPlayer) {
                    const double px = in.player[0] - 0.5, py = in.player[1] - perchY, pz = in.player[2] - 0.5;
                    const int far = static_cast<int>(std::min(1.0e6, (px * px + py * py + pz * pz) / 512.0)) + 2;
                    if (mobs.randomInt(far) == 0 || mobs.randomInt(crystals + 2) == 0) {
                        m.burst = 2;
                        return;
                    }
                }
            }
            if (!route.planned || route.path.empty()) {
                const int from = closest(m.x, m.y, m.z);
                plan(from, round(from, true), std::nullopt);
            }
            next();
        }
    }

    // On the portal. flyTimer 0 to 100 looks round (DragonSittingScanningPhase): a player within 20 for 25 ticks and it roars (101 to 141,
    // SittingAttacking) and breathes (142 to 341, SittingFlaming), four times over; nobody near by 100 and it charges the player, or takes off
    // when there is none to charge.
    void dragonSits(bool hasPlayer, double perchY) {
        m.x = 0.5;
        m.y = perchY;
        m.z = 0.5;
        m.vx = m.vy = m.vz = 0.0;
        m.headPitch = 0.0f;
        const bool near = hasPlayer && distSq < 20.0 * 20.0 && std::abs(in.player[1] - m.y) <= 10.0;
        const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees), lx = -std::sin(yr), lz = std::cos(yr);
        if (m.flyTimer <= 100) {
            if (near) turnBody(yawTo(dx, dz), 10.0f);
            if (near && m.flyTimer > 25) {
                m.flyTimer = 100;  // (101 on the next tick)
            } else if (!near && m.flyTimer >= 100) {
                m.burst = hasPlayer && distSq < 150.0 * 150.0 ? 1 : 5;
            }
        } else if (m.flyTimer == 101) {
            if (mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.growl", m.x, m.y, m.z, 2.5f, 0.8f + mobs.random() * 0.3f, true);
        } else if (m.flyTimer >= 142 && m.flyTimer < 152) {  // the stream from its mouth (the head hangs low on the portal)
            for (int i = 0; m.flyTimer % 2 == 0 && i < 8 && mobs.host_.breathPuff; ++i) {
                const double sx = m.x + lx * 6.5 + (mobs.random() - 0.5), sy = m.y - 1.0 + (mobs.random() - 0.5), sz = m.z + lz * 6.5 + (mobs.random() - 0.5);
                for (int j = 0; j < 6; ++j) mobs.host_.breathPuff(sx, sy, sz, lx * 0.08 * j, -0.12, lz * 0.08 * j);
            }
        } else if (m.flyTimer == 152) {  // the cloud where it lands, on the ground before the head
            const double bx = m.x + lx * 9.0, bz = m.z + lz * 9.0;
            int by = static_cast<int>(perchY) + 1;
            while (by > 0 && blockRegistry().isAir(in.level->block(fl(bx), by, fl(bz)))) --by;
            mobs.addCloud("dragon_breath", bx, by + 1.0, bz);
            mobs.clouds_.back().radius = 5.0f;
        } else if (m.flyTimer > 341) {
            m.flyTimer = 0;
            if (++m.flames >= 4) m.burst = 5;
        }
    }

    // EnderDragon.aiStep's touch: the wings throw who they meet (and hurt, 5, but not from the portal), the head and the neck bite, 10; not in the
    // ten ticks after a blow. ponytail: the player only; the game does it to every living thing (the endermen of the island).
    void dragonTouch(bool sitting) {
        if (m.hurtTime > 0 || !in.playerTargetable) return;
        const double half = in.playerWidth / 2.0;
        const Aabb player{in.player[0] - half, in.player[1], in.player[2] - half, in.player[0] + half, in.player[1] + in.playerHeight, in.player[2] + half};
        const auto meets = [&](const Aabb& b, double side, double up, double down) {
            return player.minX < b.maxX + side && player.maxX > b.minX - side && player.minY < b.maxY + up && player.maxY > b.minY - down && player.minZ < b.maxZ + side && player.maxZ > b.minZ - side;
        };
        for (const int wing : {3, 4}) {
            if (!meets(dragonPartBox(m, wing), 4.0, 0.0, 4.0)) continue;
            const double far = std::max(0.1, dx * dx + dz * dz);
            if (mobs.host_.flingPlayer) mobs.host_.flingPlayer(dx / far * 4.0, 0.2, dz / far * 4.0);
            if (!sitting && mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(5.0f, in.difficulty), m.x, m.z, 0.4f);
        }
        for (const int part : {0, 1}) {
            if (meets(dragonPartBox(m, part), 1.0, 1.0, 1.0) && mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(10.0f, in.difficulty), m.x, m.z, 0.4f);
        }
    }

    // EnderDragon.checkWalls: the head, the neck and the body break what they meet, but for #dragon_immune; true if something stays in the way (it
    // slows down for it).
    bool dragonWalls() {
        bool wall = false;
        for (const int part : {0, 1, 2}) {
            const Aabb b = dragonPartBox(m, part);
            bool broke = false;
            for (int x = fl(b.minX); x <= fl(b.maxX); ++x) {
                for (int z = fl(b.minZ); z <= fl(b.maxZ); ++z) {
                    if (!in.level->isLoaded(x, z)) continue;
                    for (int y = fl(b.minY); y <= fl(b.maxY); ++y) {
                        const Block block = in.level->block(x, y, z);
                        if (blockRegistry().isAir(block) || !mobs.host_.blockInTag || mobs.host_.blockInTag("dragon_transparent", block)) continue;
                        if (!in.mobGriefing || !mobs.host_.setBlock || mobs.host_.blockInTag("dragon_immune", block)) wall = true;
                        else mobs.host_.setBlock(x, y, z, Block{}), broke = true;
                    }
                }
            }
            if (broke && mobs.host_.particle) {
                const double px = b.minX + (b.maxX - b.minX) * mobs.random();
                const double py = b.minY + (b.maxY - b.minY) * mobs.random();
                const double pz = b.minZ + (b.maxZ - b.minZ) * mobs.random();
                mobs.host_.particle("explosion", px, py, pz);
            }
        }
        return wall;
    }

    void dragon() {
        const bool hasPlayer = in.playerTargetable && in.dimension == 2;
        m.target = hasPlayer ? 1 : 0;
        ++m.flyTimer;
        // The top of the portal's column, as it stands (surfaceY knows only the ground the generator made).
        double perchY = (mobs.host_.surfaceY ? static_cast<double>(mobs.host_.surfaceY(0, 0)) : 64.0) + 1.0;
        if (in.level->isLoaded(0, 0)) {
            int top = 100;
            while (top > 0 && !blockRegistry().state(in.level->block(0, top, 0)).has(kStateFullCollision)) --top;
            if (top > 0) perchY = top + 1.0;
        }
        if (m.burst == 4) {
            dragonSits(hasPlayer, perchY);
            dragonTouch(true);
            return;
        }
        Mobs::DragonRoute& route = mobs.dragonRoute(m.id);
        const int before = m.burst;
        dragonPhase(route, hasPlayer, perchY);
        if (m.dead() || m.burst == 4) return;
        if (m.burst != before) dragonPhase(route, hasPlayer, perchY);
        if (m.dead() || m.burst == 4) return;
        route.drag = 1.0;
        if (route.flying) {
            // EnderDragon.aiStep: it climbs and sinks at once, but turns slowly, and pushes itself on the way it faces.
            const double tx = route.target[0] - m.x, tz = route.target[2] - m.z;
            double ty = route.target[1] - m.y;
            const double away = tx * tx + ty * ty + tz * tz, flat = std::sqrt(tx * tx + tz * tz), l = std::sqrt(away);
            const double speed = m.burst == 1 || m.burst == 6 ? 3.0 : m.burst == 7 ? 1.5 : 0.6;
            const std::array<double, 3> aim = l < 1.0e-5 ? std::array<double, 3>{} : std::array<double, 3>{tx / l, ty / l, tz / l};
            if (flat > 0.0) ty = std::clamp(ty / flat, -speed, speed);
            m.vy += ty * 0.1;
            const auto ahead = [&] {
                const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
                return std::array<double, 2>{-std::sin(yr), std::cos(yr)};
            };
            const std::array<double, 2> f = ahead();
            const double fl3 = std::sqrt(1.0 + m.vy * m.vy);
            const std::array<double, 3> face = {f[0] / fl3, m.vy / fl3, f[1] / fl3};
            const double turn = std::max(0.0, (face[0] * aim[0] + face[1] * aim[1] + face[2] * aim[2] + 0.5) / 1.5);
            if (std::abs(tx) > 1.0e-5 || std::abs(tz) > 1.0e-5) {
                const float by = std::clamp(wrapDegrees(yawTo(tx, tz) - m.yaw), -50.0f, 50.0f);
                const float run = static_cast<float>(std::hypot(m.vx, m.vz)) + 1.0f;
                route.turning = route.turning * 0.8f + by * (m.burst == 7 ? std::min(run, 40.0f) / run : 0.7f / std::min(run, 40.0f) / run);
                m.yaw = wrapDegrees(m.yaw + route.turning * 0.1f);
            }
            const double close = 2.0 / (away + 1.0), push = 0.06 * (turn * close + (1.0 - close));
            const std::array<double, 2> g = ahead();
            m.vx += g[0] * push;
            m.vz += g[1] * push;
            const double v = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
            route.drag = 0.8 + 0.15 * ((v < 1.0e-5 ? 0.0 : (m.vx * face[0] + m.vy * face[1] + m.vz * face[2]) / v) + 1.0) / 2.0;
        }
        const double horizontal = std::sqrt(m.vx * m.vx + m.vz * m.vz);
        m.headPitch = std::clamp(static_cast<float>(-std::atan2(m.vy, std::max(horizontal, 0.05))) * kDegrees, -30.0f, 30.0f);
        route.inWall = dragonWalls();
        dragonTouch(false);
        // EnderDragon.checkCrystals: the nearest end crystal within 32 blocks is looked for one tick in ten (at random) and kept while it
        // lasts; it heals 1 every 10 ticks, and its beam is drawn to the dragon.
        if (m.healCrystal != 0) {
            const Mob* c = mobs.find(m.healCrystal);
            if (c == nullptr || c->dead()) m.healCrystal = 0;
            else if (m.age % 10 == 0 && m.health < sp().health) m.health = std::min(sp().health, m.health + 1.0f);
        }
        if (mobs.randomInt(10) == 0) {
            double best = 1.0e9;
            int found = 0;
            for (const Mob& other : mobs.mobs_) {
                if ((other.species->traits & kMobCrystal) == 0 || other.dead() || std::abs(other.x - m.x) > 32.0 || std::abs(other.y - m.y) > 32.0 || std::abs(other.z - m.z) > 32.0) continue;
                const double d = (other.x - m.x) * (other.x - m.x) + (other.y - m.y) * (other.y - m.y) + (other.z - m.z) * (other.z - m.z);
                if (d < best) best = d, found = other.id;
            }
            m.healCrystal = found;
        }
        if (m.age % 200 == 0 && mobs.host_.sound) mobs.host_.sound("entity.ender_dragon.ambient", m.x, m.y, m.z, 5.0f, 1.0f, true);
        // EnderDragon.aiStep: a flap when the wings come down past the cosine -0.3 (the wings' beat as MobRenderer draws it, f = age x 0.075 pi)
        const auto beat = [](int age) { return std::cos(static_cast<double>(age) * 0.075 * kPi); };
        if (beat(m.age - 1) <= -0.3 && beat(m.age) >= -0.3 && mobs.host_.sound)
            mobs.host_.sound("entity.ender_dragon.flap", m.x, m.y, m.z, 5.0f, 0.8f + mobs.random() * 0.3f, true);
    }

    // ---- the ones that fly ----
    // Phantom: PhantomCircleAroundAnchorGoal (round its anchor, 10 blocks out), PhantomAttackStrategyGoal (every 8 to 12 seconds the
    // anchor goes 20 to 39 blocks over the player and it sweeps), PhantomSweepAttackGoal (straight at the player; a touch bites, 6 scaled
    // by the difficulty, and it climbs back). It flies by PhantomMoveControl (the turn and speed ramp, turning back from walls), its circle's
    // height, distance and direction changing now and then.
    void phantom() {
        if (!m.anchored) {
            m.anchored = true;
            m.anchorX = m.x;
            m.anchorY = m.y + 5.0;
            m.anchorZ = m.z;
            m.attackCooldown = 20;
        }
        const bool hunting = in.playerTargetable && in.difficulty > 0 && distSq < 64.0 * 64.0;
        m.target = hunting ? 1 : 0;
        if (!hunting) m.swooping = false;
        if (m.swooping && m.age % 20 == 0) {  // PhantomSweepAttackGoal: a cat within 16 and it breaks off (with a hiss from the cat)
            static const MobSpecies* const cat = mobSpecies("cat");
            static const MobSpecies* const ocelot = mobSpecies("ocelot");
            for (const Mob& o : mobs.mobs_) {
                if (o.dead() || (o.species != cat && o.species != ocelot) || std::abs(o.x - m.x) > 16.0 || std::abs(o.y - m.y) > 16.0 || std::abs(o.z - m.z) > 16.0) continue;
                m.swooping = false;
                m.attackCooldown = 20;
                if (mobs.host_.sound) mobs.host_.sound(o.species == cat ? mobSound(o, "hiss") : std::string("entity.cat.hiss"), o.x, o.y, o.z, 1.0f, 1.0f, false);
                break;
            }
        }
        if (hunting && !m.swooping && --m.attackCooldown <= 0) {
            m.attackCooldown = (8 + mobs.randomInt(4)) * 20;
            m.anchorX = in.player[0];
            m.anchorY = in.player[1] + 20.0 + mobs.randomInt(20);
            m.anchorZ = in.player[2];
            m.swooping = true;
            if (mobs.host_.sound) mobs.host_.sound("entity.phantom.swoop", m.x, m.y, m.z, 10.0f, 0.95f + mobs.random() * 0.1f, true);
        }
        double tx, ty, tz, speed;
        if (m.swooping) {
            tx = in.player[0];
            ty = in.player[1] + static_cast<double>(in.playerHeight) * 0.5;
            tz = in.player[2];
            speed = 0.6;
            Aabb wings = m.box();
            wings.minX -= 0.2, wings.minY -= 0.2, wings.minZ -= 0.2, wings.maxX += 0.2, wings.maxY += 0.2, wings.maxZ += 0.2;
            if (wings.intersects(mobs.playerBox())) {
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack + static_cast<float>(m.phantomSize), in.difficulty), m.x, m.z, 0.2f);
                if (mobs.host_.sound) mobs.host_.sound("entity.phantom.bite", m.x, m.y, m.z, 1.0f, 1.0f, true);
                m.swooping = false;
            } else if (m.horizontalCollision || m.hurtTime > 0) {
                m.swooping = false;
            }
        } else {
            // PhantomCircleAroundAnchorGoal: now and then the height, the distance or the way round change; on reaching its point the next
            // is 15 degrees on
            if (mobs.randomInt(350) == 0) m.circleHeight = -4.0f + static_cast<float>(mobs.randomInt(9));
            if (mobs.randomInt(250) == 0) m.circleDistance = std::clamp(m.circleDistance + 1.0f, 5.0f, 15.0f);
            if (mobs.randomInt(450) == 0) m.clockwise = -m.clockwise, m.flyAngle += 3.14159265f;
            tx = m.anchorX + std::cos(m.flyAngle) * m.circleDistance;
            ty = m.anchorY + m.circleHeight;
            tz = m.anchorZ + std::sin(m.flyAngle) * m.circleDistance;
            if ((tx - m.x) * (tx - m.x) + (ty - m.y) * (ty - m.y) + (tz - m.z) * (tz - m.z) < 4.0) m.flyAngle += static_cast<float>(m.clockwise) * 15.0f * 3.14159265f / 180.0f;
            speed = 0.0;
        }
        (void)speed;
        // PhantomMoveControl: a wall turns it round (and slows it); it turns 4 degrees a tick toward the point, speeding up to 1.8 while it
        // flies straight and slowing to 0.2 as it turns; the motion eases a fifth of the way toward that each tick.
        if (m.horizontalCollision) m.yaw += 180.0f, m.flySpeed = 0.1f;
        double ex = tx - m.x, ey = ty - m.y, ez = tz - m.z;
        double flat = std::sqrt(ex * ex + ez * ez);
        if (flat > 1.0e-5) {
            const double k = 1.0 - std::abs(ey * 0.7) / flat;
            ex *= k, ez *= k;
            flat = std::sqrt(ex * ex + ez * ez);
            const double all = std::max(1.0e-6, std::sqrt(ex * ex + ez * ez + ey * ey));
            const float before = m.yaw;
            const float want = static_cast<float>(std::atan2(ez, ex) * 57.29577951308232) - 90.0f;
            float delta = std::fmod(want - m.yaw + 540.0f, 360.0f) - 180.0f;
            m.yaw += std::clamp(delta, -4.0f, 4.0f);
            delta = std::fmod(m.yaw - before + 540.0f, 360.0f) - 180.0f;
            if (std::abs(delta) < 3.0f) m.flySpeed = std::min(1.8f, m.flySpeed + 0.005f * (1.8f / m.flySpeed));
            else m.flySpeed = std::max(0.2f, m.flySpeed - 0.025f);
            const double pitch = -std::atan2(-ey, flat);
            const double yr = (static_cast<double>(m.yaw) + 90.0) / 57.29577951308232;
            const double sx = m.flySpeed * std::cos(yr) * std::abs(ex / all), sz = m.flySpeed * std::sin(yr) * std::abs(ez / all);
            const double sy = m.flySpeed * std::sin(pitch) * std::abs(ey / all);
            m.vx += (sx - m.vx) * 0.2, m.vy += (sy - m.vy) * 0.2, m.vz += (sz - m.vz) * 0.2;
        }
    }

    // Guardian (GuardianAttackGoal): in water it drifts about; a player in sight within 16 is stared at, still, for 80 ticks (an elder 60)
    // with the beam, then hurt (6, an elder 8, scaled by difficulty, plus 1 through armour); out of water it flops. An elder curses the
    // players within 50 blocks with mining fatigue III for 5 minutes every minute. A blow on it while its spikes are out (not swimming) costs
    // the hitter 2 (thorns, Mobs::hurt); it swims only to water; its spikes, tail and eye move (MobRenderer).
    void guardian() {
        const bool elder = std::string_view(sp().id) == "elder_guardian";
        // Guardian.aiStep: the tail beats faster while it swims; the spikes go in as it swims, out as it rests, and twitch out of water.
        const bool moving = m.vx * m.vx + m.vz * m.vz > 1.0e-4;
        m.spikesO = m.spikes;
        m.tailO = m.tail;
        if (m.inWater) {
            if (moving) m.tailSpeed = m.tailSpeed < 0.5f ? 4.0f : m.tailSpeed + (0.5f - m.tailSpeed) * 0.1f;
            else m.tailSpeed += (0.125f - m.tailSpeed) * 0.2f;
            m.tail += m.tailSpeed;
            m.spikes += ((moving ? 0.0f : 1.0f) - m.spikes) * (moving ? 0.25f : 0.06f);
        } else {
            m.tailSpeed = 2.0f;
            m.tail += m.tailSpeed;
            m.spikes = mobs.random();
        }
        if (elder && m.age % 1200 == 0 && distSq < 50.0 * 50.0 && in.playerTargetable) {
            if (mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer("mining_fatigue", 2, 6000);
            if (mobs.host_.sound) mobs.host_.sound("entity.elder_guardian.curse", in.player[0], in.player[1], in.player[2], 1.0f, 1.0f, true);
        }
        if (!m.inWater) {  // flopping
            if (m.onGround && mobs.randomInt(10) == 0) {
                m.vy = 0.5;
                m.vx += (mobs.random() - 0.5) * 0.4;
                m.vz += (mobs.random() - 0.5) * 0.4;
                if (mobs.host_.sound) mobs.host_.sound(elder ? "entity.elder_guardian.flop" : "entity.guardian.flop", m.x, m.y, m.z, 1.0f, 1.0f, true);
            }
            m.shootCooldown = 0;
            return;
        }
        const bool sees = in.playerTargetable && in.difficulty > 0 && distSq < 16.0 * 16.0 && canSeePlayer();
        if (sees) {
            m.target = 1;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            turnBody(yawTo(dx, dz), 30.0f);
            m.vx *= 0.5;
            m.vy *= 0.5;
            m.vz *= 0.5;
            if (++m.shootCooldown >= (elder ? 60 : 80)) {
                m.shootCooldown = 0;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty) + 1.0f, m.x, m.z, 0.0f);
                if (mobs.host_.sound) mobs.host_.sound(elder ? "entity.elder_guardian.hurt" : "entity.guardian.attack", m.x, m.y, m.z, 1.0f, 1.0f, true);
            } else if (m.shootCooldown == 1 && mobs.host_.sound) {
                mobs.host_.sound("entity.guardian.attack", m.x, m.y, m.z, 1.0f, 1.0f, true);
            }
            return;
        }
        m.target = 0;
        m.shootCooldown = 0;
        swimAbout();
    }
    // RandomSwimmingGoal: now and then a spot in water up to 8 blocks off, swum to.
    void swimAbout(double speed = 1.0) {
        if (--m.flyTimer <= 0) {
            m.flyTimer = 40 + mobs.randomInt(80);
            m.flyTargetX = m.x + (mobs.random() - 0.5) * 16.0;
            m.flyTargetY = m.y + (mobs.random() - 0.5) * 6.0;
            m.flyTargetZ = m.z + (mobs.random() - 0.5) * 16.0;
            // (RandomSwimmingGoal: only a spot in water; none found, it stays)
            if (!blockRegistry().state(level.block(fl(m.flyTargetX), fl(m.flyTargetY), fl(m.flyTargetZ))).has(kStateWater)) m.flyTargetX = m.x, m.flyTargetY = m.y, m.flyTargetZ = m.z;
        }
        const double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
        const double l = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
        const double accel = 0.02 * static_cast<double>(sp().speed) * speed;
        m.vx += tx / l * accel;
        m.vy += ty / l * accel;
        m.vz += tz / l * accel;
        if (std::abs(m.vx) + std::abs(m.vz) > 0.01) turnBody(yawTo(m.vx, m.vz), 10.0f);
    }

    // Swims to (x, y, z) this tick (swimAbout keeps the spot while flyTimer lasts).
    void swimTo(double x, double y, double z) {
        m.flyTargetX = x, m.flyTargetY = y, m.flyTargetZ = z;
        m.flyTimer = 2;
    }

    // Pufferfish (PufferfishPuffGoal, Pufferfish.tick, aiStep and playerTouch): a player not in creative, or a mob not
    // #not_scary_for_pufferfish, within 2 of its box puffs it up, half at once and full after 40 ticks. With nothing near it goes down a
    // step after 60 ticks and the rest after 100. Puffed, it stings what touches it: 1 + puff damage, and the player gets poison for
    // 60 x puff ticks. ponytail: a stung mob gets the damage, not the poison.
    void puffer() {
        const double r = m.width * 0.5;
        const auto near = [&](double x, double y, double z, double w, double h, double grow, double growY) {
            return std::abs(x - m.x) < r + w * 0.5 + grow && std::abs(z - m.z) < r + w * 0.5 + grow && y < m.y + m.height + growY && y + h > m.y - growY;
        };
        static constexpr std::string_view kCalm[] = {"turtle", "guardian", "elder_guardian", "cod", "pufferfish", "salmon", "tropical_fish", "dolphin", "squid", "glow_squid", "tadpole"};
        const auto scary = [&](const Mob& o) {
            return &o != &m && !o.dead() && (o.species->traits & (kMobCart | kMobBoat | kMobCushion)) == 0 && std::find(std::begin(kCalm), std::end(kCalm), std::string_view(o.species->id)) == std::end(kCalm);
        };
        bool threat = in.playerTargetable && near(in.player[0], in.player[1], in.player[2], in.playerWidth, in.playerHeight, 2.0, 2.0);
        for (const Mob& o : mobs.mobs_) {
            if (threat) break;
            threat = scary(o) && near(o.x, o.y, o.z, o.width, o.height, 2.0, 2.0);
        }
        if (!threat) m.inflate = 0;
        else if (m.inflate == 0) m.inflate = 1, m.deflate = 0;
        const auto sound = [&](const char* e) {
            if (mobs.host_.sound) mobs.host_.sound(e, m.x, m.y, m.z, 1.0f, 1.0f, false);
        };
        if (m.inflate > 0) {
            if (m.puff == 0) sound("entity.puffer_fish.blow_up"), m.puff = 1;
            else if (m.inflate > 40 && m.puff == 1) sound("entity.puffer_fish.blow_up"), m.puff = 2;
            ++m.inflate;
        } else if (m.puff != 0) {
            if (m.deflate > 60 && m.puff == 2) sound("entity.puffer_fish.blow_out"), m.puff = 1;
            else if (m.deflate > 100 && m.puff == 1) sound("entity.puffer_fish.blow_out"), m.puff = 0;
            ++m.deflate;
        }
        m.fitSize();
        if (m.puff == 0) return;
        const float sting = 1.0f + static_cast<float>(m.puff);
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (in.playerTargetable && m.attackCooldown <= 0 && near(in.player[0], in.player[1], in.player[2], in.playerWidth, in.playerHeight, 1.0, 0.5)) {  // (Player.touch: its box grown by 1, 0.5)
            m.attackCooldown = 10;
            if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(sting, m.x, m.z, 0.4f);
            if (mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer("poison", 0, 60 * m.puff);
            sound("entity.puffer_fish.sting");
        }
        for (Mob& o : mobs.mobs_) {
            if (scary(o) && o.hurtTime == 0 && near(o.x, o.y, o.z, o.width, o.height, 0.3, 0.3)) {
                if (mobs.hurt(o.id, sting, m.x, m.z, 0.4f, false, false, m.id)) {  // (Pufferfish.touch: poison too, when the blow lands)
                    (void)mobs.addEffect(o.id, StatusEffect{"poison", 0, 60 * m.puff, false});
                    sound("entity.puffer_fish.sting");
                }
            }
        }
    }

    // AbstractSchoolingFish and FollowFlockLeaderGoal (cod, tropical fish: schools of 4, salmon 5). A fish with no school looks round
    // every 100 to 110 ticks: the first fish of its kind within 8 that leads a school with room, or is no follower, becomes the leader
    // (itself if none), and the loners there follow it. A follower swims after its leader until it is more than 11 away. A leader whose
    // school has gone (1 in 200 a tick, nothing of its kind within 8) is alone again. True while it follows (no swimming about).
    bool school() {
        const std::string_view id = sp().id;
        if (id != "cod" && id != "salmon" && id != "tropical_fish") return false;
        Mob* lead = m.leader != 0 ? mobs.find(m.leader) : nullptr;
        if (m.leader != 0 && (lead == nullptr || lead->dead() || (lead->x - m.x) * (lead->x - m.x) + (lead->y - m.y) * (lead->y - m.y) + (lead->z - m.z) * (lead->z - m.z) > 121.0)) {
            if (lead != nullptr) --lead->schoolSize;
            m.leader = 0;
            lead = nullptr;
        }
        if (lead != nullptr) {
            swimTo(lead->x, lead->y, lead->z);
            swimAbout();
            return true;
        }
        const auto kin = [&](const Mob& o) { return !o.dead() && o.species == m.species && std::abs(o.x - m.x) <= 8.0 && std::abs(o.y - m.y) <= 8.0 && std::abs(o.z - m.z) <= 8.0; };
        if (m.schoolSize > 1) {
            if (mobs.randomInt(200) == 1 && std::count_if(mobs.mobs_.begin(), mobs.mobs_.end(), kin) <= 1) m.schoolSize = 1;
            return false;
        }
        if (--m.schoolTicks > 0) return false;
        m.schoolTicks = (200 + mobs.randomInt(200) % 20 + 1) / 2;
        const int maxSize = id == "salmon" ? 5 : 4;
        Mob* leader = &m;
        for (Mob& o : mobs.mobs_) {
            if (kin(o) && ((o.schoolSize > 1 && o.schoolSize < maxSize) || o.leader == 0)) {
                leader = &o;
                break;
            }
        }
        for (Mob& o : mobs.mobs_) {
            if (leader->schoolSize >= maxSize) break;
            if (&o != leader && kin(o) && o.leader == 0 && o.schoolSize <= 1) {
                o.leader = leader->id;
                ++leader->schoolSize;
            }
        }
        return m.leader != 0;
    }

    // Dolphin: BreathAirGoal (under 140 air it goes up for more), DolphinSwimToTreasureGoal (fed a fish, it swims to the nearest
    // #dolphin_located structure within 50 chunks, and is done within 4 of it), DolphinSwimWithPlayerGoal (a swimming player within 10:
    // it swims along, fast, until they are 16 away, and gives them Dolphin's Grace, at the start and 1 time in 6 a tick).
    // ponytail: it swims straight at the treasure (no RandomPos steps); it gives up after 2400 ticks where the game's path finding would.
    bool dolphin() {
        if (m.air < 140) {
            swimTo(m.x, m.y + 8.0, m.z);
            swimAbout();
            return true;
        }
        if (m.gotFish && m.air >= 100) {
            if (!m.treasure) {
                m.treasure = mobs.host_.treasureNear ? mobs.host_.treasureNear(fl(m.x), fl(m.y), fl(m.z)) : std::nullopt;
                m.treasureTicks = 0;
                if (!m.treasure) m.gotFish = false;
            }
            if (m.treasure) {
                const double tx = (*m.treasure)[0] + 0.5 - m.x, tz = (*m.treasure)[2] + 0.5 - m.z, l = std::sqrt(tx * tx + tz * tz);
                if (l < 4.0 || ++m.treasureTicks > 2400) {
                    m.gotFish = false;
                    m.treasure.reset();
                } else {
                    swimTo(m.x + tx / l * 8.0, std::max(static_cast<double>((*m.treasure)[1]), m.y - 4.0), m.z + tz / l * 8.0);
                    swimAbout();
                    return true;
                }
            }
        }
        if (in.playerSwimming && distSq < (m.withPlayer ? 256.0 : 100.0)) {
            if ((!m.withPlayer || mobs.randomInt(6) == 0) && mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer("dolphins_grace", 0, 100);
            m.withPlayer = true;
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            if (distSq < 6.25) {
                m.flyTimer = 2;
                m.flyTargetX = m.x, m.flyTargetY = m.y, m.flyTargetZ = m.z;
            } else {
                swimTo(in.player[0], in.player[1], in.player[2]);
            }
            swimAbout(4.0);
            return true;
        }
        m.withPlayer = false;
        return false;
    }

    // AxolotlAi in water: playing dead it lies still; else it goes for what is in the water within 8 (drowned and guardians always, fish and
    // squid once in 2400 ticks), 2 a blow, a second apart. When the player kills what it fights, the player gets its help.
    bool axolotl() {
        if (m.playDead > 0) {
            --m.playDead;
            m.targetMob = 0;
            return true;
        }
        if (m.huntWait > 0) --m.huntWait;
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (m.growth < 0) return false;
        const auto hostile = [](const Mob& o) {
            const std::string_view id = o.species->id;
            return id == "drowned" || id == "guardian" || id == "elder_guardian";
        };
        const auto away = [&](const Mob& o) { return (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z); };
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && t->dead()) {
            if (t->lastHurtBy == -1 && distSq < 400.0 && mobs.host_.axolotlHelped) mobs.host_.axolotlHelped();
            if (!hostile(*t)) m.huntWait = 2400;
            t = nullptr;
        }
        if (t != nullptr && (!t->inWater || away(*t) > 256.0)) t = nullptr;
        if (t == nullptr) {
            m.targetMob = 0;
            if (mobs.randomInt(10) != 0) return false;
            double best = 64.0;
            for (Mob& o : mobs.mobs_) {
                const std::string_view id = o.species->id;
                const bool prey = m.huntWait == 0 && (id == "cod" || id == "salmon" || id == "tropical_fish" || id == "pufferfish" || id == "squid" || id == "glow_squid" || id == "tadpole");
                if (o.dead() || !o.inWater || (!prey && !hostile(o))) continue;
                if (const double d = away(o); d < best) best = d, t = &o;
            }
            if (t == nullptr) return false;
            m.targetMob = t->id;
        }
        lookAt(t->x, t->eyeY(), t->z);
        swimTo(t->x, t->y + t->height / 2.0, t->z);
        swimAbout(2.0);
        if (m.attackCooldown <= 0 && canHit(*t)) {
            m.attackCooldown = 20;
            (void)mobs.hurt(t->id, sp().attack, m.x, m.z, 0.4f, false, false, m.id);
        }
        return true;
    }

    // A fish, squid, dolphin, tadpole or axolotl: swims about in water; on land a fish flops (AbstractFish.aiStep), an axolotl walks.
    // AbstractNautilus (NautilusAi / ZombieNautilusAi): a wild adult charges whoever hurt it for 20 seconds (a nautilus flees first) and,
    // now and then, a pufferfish: straight at it, one blow, then 80 ticks' rest. A held fish draws it; in love it seeks its mate (the zombie
    // has no young). Ridden, tickRidden steers it. ponytail: no restriction to a home once tamed, no bubbles, no separate land sounds.
    void nautilus() {
        const bool zombie = std::string_view(sp().id) == "zombie_nautilus";
        if (m.angry > 0 && --m.angry == 0) m.targetMob = 0;
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (!m.inWater) return passive();  // (on the floor of dry land it walks, and drowns there)
        m.pathIndex = m.path.size();
        if (const Mob* rider = m.passenger != 0 ? mobs.find(m.passenger) : nullptr; rider != nullptr) {  // (a drowned up on it: it closes in)
            if (in.playerTargetable && distSq < 24.0 * 24.0 && distSq > 8.0 * 8.0) swimTo(in.player[0], in.player[1], in.player[2]);
            return swimAbout();
        }
        if (!zombie && m.panic > 0) {
            --m.panic;
            return swimAbout(2.0);
        }
        if (!m.tamed && m.growth >= 0 && m.inLove <= 0) {
            if (m.wanderTimer <= 0) m.wanderTimer = 2400 + mobs.randomInt(1201);
            if (--m.wanderTimer == 0 && m.targetMob == 0 && mobs.randomInt(2) == 0) {
                double best = 16.0 * 16.0;
                for (const Mob& o : mobs.mobs_) {
                    if (o.dead() || !o.inWater || std::string_view(o.species->id) != "pufferfish") continue;
                    const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                    if (d < best) best = d, m.targetMob = o.id;
                }
            }
            if (m.attackCooldown <= 0 && charge()) return;
        }
        if (m.inLove > 0 && !zombie) {
            for (Mob& o : mobs.mobs_) {
                if (&o == &m || o.dead() || o.species != m.species || o.inLove <= 0 || o.growth != 0) continue;
                const double d = (o.x - m.x) * (o.x - m.x) + (o.y - m.y) * (o.y - m.y) + (o.z - m.z) * (o.z - m.z);
                if (d > 64.0) continue;
                swimTo(o.x, o.y, o.z);
                if (d < 9.0 && ++m.breedTimer >= 60) mobs.breed(m, o);
                return swimAbout(0.6);
            }
        }
        // TemptGoal: a fish held within ten blocks (a wild adult heeds pufferfish), followed to 3.5 blocks (a baby 2.5).
        const bool wild = !m.tamed && m.growth >= 0;
        const std::string_view held = in.playerHolding;
        if (distSq < 100.0 && (wild ? held == "pufferfish" || held == "pufferfish_bucket" : isFish(held) || isFishBucket(held))) {
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            const double stop = m.growth < 0 ? 2.5 : 3.5;
            if (distSq > stop * stop) swimTo(in.player[0], in.player[1], in.player[2]), swimAbout(zombie ? 0.9 : 1.3);
            return;
        }
        swimAbout(0.6);
    }
    bool charge() {
        const Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;
        if (t != nullptr && t->dead()) t = nullptr, m.targetMob = 0;
        if (t == nullptr && !(m.angry > 0 && in.playerTargetable)) return false;
        const double tx = t != nullptr ? t->x : in.player[0], ty = t != nullptr ? t->y : in.player[1], tz = t != nullptr ? t->z : in.player[2];
        const double d2 = (tx - m.x) * (tx - m.x) + (ty - m.y) * (ty - m.y) + (tz - m.z) * (tz - m.z);
        if (d2 > 11.0 * 11.0) return false;
        swimTo(tx, ty, tz);
        swimAbout(2.5);
        if (m.box().intersects(t != nullptr ? t->box() : mobs.playerBox())) {
            m.attackCooldown = 80;
            if (t != nullptr) (void)mobs.hurt(t->id, sp().attack, m.x, m.z, 0.9f, false, false, m.id);
            else if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty), m.x, m.z, 0.9f);
            if (mobs.host_.sound) mobs.host_.sound("entity." + std::string(sp().id) + ".dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
            m.targetMob = m.angry = 0;
        }
        return true;
    }

    // Squid.aiStep, SquidRandomMovementGoal and SquidFleeGoal: it goes by strokes, a push at the end of each beat of its tentacles (MobMotion.beat)
    // and then a glide, along a way (flyTarget, blocks a tick) drawn again one tick in 50; hurt, away from the player within 10.
    void squid() {
        if (m.panic > 0) --m.panic;
        if (!m.inWater) return;
        m.pathIndex = m.path.size();
        if (m.panic > 0 && distSq < 100.0) {
            const double l = std::max(1.0e-6, std::sqrt(distSq)), pace = (l > 5.0 ? 3.0 - (l - 5.0) / 5.0 : 3.0) / 20.0 / l;
            const bool wet = blockRegistry().state(level.block(fl(m.x - dx / l), fl(m.y - dy / l), fl(m.z - dz / l))).has(kStateWater);
            m.flyTargetX = -dx * pace, m.flyTargetY = wet ? -dy * pace : 0.0, m.flyTargetZ = -dz * pace;
        } else if (mobs.randomInt(50) == 0 || (m.flyTargetX == 0.0 && m.flyTargetY == 0.0 && m.flyTargetZ == 0.0)) {
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi;
            m.flyTargetX = std::cos(a) * 0.2, m.flyTargetY = -0.1 + static_cast<double>(mobs.random()) * 0.2, m.flyTargetZ = std::sin(a) * 0.2;
        }
        const double at = static_cast<double>(m.motion.beat) / kPi;
        if (at < 1.0 && at > 0.75) m.vx = m.flyTargetX, m.vy = m.flyTargetY, m.vz = m.flyTargetZ;
        else if (at <= 0.75) m.vx /= 0.91, m.vy /= 0.91, m.vz /= 0.91;  // (no drag but in the glide: the shared step takes 0.91 off)
        if (std::abs(m.vx) + std::abs(m.vz) > 1.0e-4) m.yaw += wrapDegrees(yawTo(m.vx, m.vz) - m.yaw) * 0.1f;
    }

    void swimmer() {
        const std::string_view sid = sp().id;
        if (nautilusKind(sid)) return nautilus();
        if (sid == "pufferfish") puffer();
        if (sid == "squid" || sid == "glow_squid") return squid();
        if (!m.inWater) m.playDead = 0;
        if (m.inWater) {
            m.pathIndex = m.path.size();
            if (sid == "axolotl" && axolotl()) return;
            if (sid == "axolotl") {
                if (breedGoal([&](const Mob& o) { swimTo(o.x, o.y, o.z), swimAbout(); })) return;
                if (distSq < 100.0 && isFoodOf("axolotl", in.playerHolding)) {  // (FollowTemptation)
                    lookAt(in.player[0], in.playerEyeY, in.player[2]);
                    if (distSq > 6.25) swimTo(in.player[0], in.player[1], in.player[2]), swimAbout();
                    return;
                }
            }
            if (sid == "dolphin" ? dolphin() : school()) return;
            swimAbout();
            return;
        }
        if (std::string_view(sp().id) == "axolotl") {
            passive();
            return;
        }
        if (sid == "dolphin" && m.onGround) {  // (Dolphin.tick: it flops about on land)
            m.vx += (mobs.random() * 2.0 - 1.0) * 0.2;
            m.vy = 0.5;
            m.vz += (mobs.random() * 2.0 - 1.0) * 0.2;
            m.yaw = mobs.random() * 360.0f;
            return;
        }
        if (m.onGround && mobs.randomInt(10) == 0) {
            m.vy = 0.4;
            m.vx += (mobs.random() - 0.5) * 0.1;
            m.vz += (mobs.random() - 0.5) * 0.1;
            m.yaw = mobs.random() * 360.0f;
            const std::string_view id = sp().id;  // (dolphins have no flop sound)
            if (mobs.host_.sound && id != "dolphin" && !nautilusKind(id)) mobs.host_.sound("entity." + std::string(id) + ".flop", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
    }

    // Vex (VexChargeAttackGoal): straight at the player through anything, a blow on touching (4); else it hovers about. Its life is short
    // (despawnDelay, from Mobs::equip). It holds an iron sword; with no target of its own it goes for its evoker's (VexCopyOwnerTargetGoal)
    // and stays near it (Vex.LimitedLife's owner).
    void vex() {
        if (const Mob* o = m.owner != 0 ? mobs.find(m.owner) : nullptr; o != nullptr && !o->dead() && m.targetMob == 0 && o->targetMob != 0) m.targetMob = o->targetMob;
        const bool hunting = in.playerTargetable && in.difficulty > 0 && distSq < 32.0 * 32.0;
        Mob* t = m.targetMob != 0 ? mobs.find(m.targetMob) : nullptr;  // (VexCopyOwnerTargetGoal comes before the player)
        if (t != nullptr && t->dead()) t = nullptr;
        if (t == nullptr) m.targetMob = 0;
        m.swooping = t != nullptr || hunting;  // (Vex.isCharging: its sword is up)
        double tx, ty, tz;
        if (t != nullptr) {
            tx = t->x - m.x;
            ty = t->y + 1.0 - m.y;
            tz = t->z - m.z;
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.attackCooldown <= 0 && m.box().intersects(t->box())) {
                m.attackCooldown = 20;
                mobs.hurt(t->id, sp().attack, m.x, m.z, 0.4f, false, false, m.id);
            }
        } else if (hunting) {
            tx = in.player[0] - m.x;
            ty = in.player[1] + 1.0 - m.y;
            tz = in.player[2] - m.z;
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.attackCooldown <= 0 && m.box().intersects(mobs.playerBox())) {
                m.attackCooldown = 20;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty), m.x, m.z, 0.4f);
            }
        } else {
            tx = std::sin(m.age * 0.05) * 2.0;
            ty = std::cos(m.age * 0.07) * 0.5;
            tz = std::cos(m.age * 0.05) * 2.0;
        }
        const double l = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
        m.vx += tx / l * 0.05;
        m.vy += ty / l * 0.05;
        m.vz += tz / l * 0.05;
        turnBody(yawTo(m.vx, m.vz), 30.0f);
    }

    // Evoker (SpellcasterIllager): keeps 8 blocks from the player; every 5 s with the player in sight within 16 the fangs come at them (6
    // through armour, from fang entities in a line or a ring: fangs); every 17 s, with fewer than 8 vexes
    // near, three vexes. With no player to cast at, the villagers, wandering traders and iron golems within 12 (mobTarget) get the same,
    // and the vexes go for that mob. It casts with its arms up and its spell's particles, and turns blue sheep red (wololo).
    // EvokerAttackSpellGoal.performSpellCasting: with the target within 3 a ring of 5 fangs round it and 8 further out, else a line of 16
    // toward the target, 1.25 apart, each a tick later than the one before; each stands on the floor found between the lower and the
    // higher of the two feet (createSpellEntity).
    void fangs(double tx, double ty, double tz) {
        const double minY = std::min(ty, m.y), maxY = std::max(ty, m.y) + 1.0;
        const double angle = std::atan2(tz - m.z, tx - m.x);
        const auto one = [&](double x, double z, double turn, int delay) {
            const int bx = fl(x), bz = fl(z);
            for (int y = fl(maxY); y >= fl(minY) - 1; --y) {
                if (mobBlocks(level.block(bx, y - 1, bz)) && !mobBlocks(level.block(bx, y, bz))) {
                    mobs.pending_.push_back({"evoker_fangs", x, static_cast<double>(y), z, 0, [owner = m.id, delay, turn](Mob& f) {
                                                 f.owner = owner, f.fangWarmup = delay, f.yaw = f.yawo = static_cast<float>(turn * 57.29577951308232);
                                             }});
                    return;
                }
            }
        };
        if ((tx - m.x) * (tx - m.x) + (tz - m.z) * (tz - m.z) < 9.0) {
            for (int i = 0; i < 5; ++i) {
                const double a = angle + i * 3.14159265358979 * 0.4;
                one(m.x + std::cos(a) * 1.5, m.z + std::sin(a) * 1.5, a, 0);
            }
            for (int i = 0; i < 8; ++i) {
                const double a = angle + i * 3.14159265358979 * 2.0 / 8.0 + 1.2566370964050293;
                one(m.x + std::cos(a) * 2.5, m.z + std::sin(a) * 2.5, a, 3);
            }
        } else {
            for (int i = 0; i < 16; ++i) {
                const double d = 1.25 * (i + 1);
                one(m.x + std::cos(angle) * d, m.z + std::sin(angle) * d, angle, i);
            }
        }
    }

    // EvokerWololoSpellGoal: with mob griefing, no one to fight and no cast going, now and then (every 7 s at most) it picks a blue sheep
    // within 16 and, after 40 ticks of casting at it, turns it red.
    bool wololo() {
        if (!mobs.griefing_) return false;
        Mob* sheep = m.wololoTarget != 0 ? mobs.find(m.wololoTarget) : nullptr;
        if (sheep == nullptr || sheep->dead() || sheep->color != 11) {
            m.wololoTarget = 0;
            if (m.age % 140 != 0) return false;
            for (Mob& o : mobs.mobs_) {
                if (!o.dead() && std::string_view(o.species->id) == "sheep" && o.color == 11 && std::abs(o.x - m.x) < 16.0 && std::abs(o.y - m.y) < 4.0 && std::abs(o.z - m.z) < 16.0) {
                    m.wololoTarget = o.id;
                    m.casting = 40;
                    m.castColor = 0xB38033;  // (0.7, 0.5, 0.2)
                    if (mobs.host_.sound) mobs.host_.sound("entity.evoker.prepare_wololo", m.x, m.y, m.z, 1.0f, 1.0f, true);
                    return true;
                }
            }
            return false;
        }
        stop();
        lookAt(sheep->x, sheep->eyeY(), sheep->z);
        if (mobs.host_.spellParticles) mobs.host_.spellParticles(m, m.castColor);
        if (--m.casting <= 0) {
            sheep->color = 14;  // (red)
            m.wololoTarget = 0;
            if (mobs.host_.sound) mobs.host_.sound("entity.evoker.cast_spell", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        return true;
    }

    void evoker() {
        const bool sees = in.playerTargetable && in.difficulty > 0 && distSq < 16.0 * 16.0 && canSeePlayer();
        Mob* t = sees ? nullptr : mobTarget();
        if (sees) m.targetMob = 0;
        if (!sees && t == nullptr) {
            if (m.casting > 0) {
                --m.casting;
                stop();
                if (mobs.host_.spellParticles) mobs.host_.spellParticles(m, m.castColor);
                return;
            }
            if (wololo()) return;
            if (raidMove()) return;
            wander();
            return;
        }
        const double tx = t != nullptr ? t->x : in.player[0], ty = t != nullptr ? t->y : in.player[1], tz = t != nullptr ? t->z : in.player[2];
        const int target = t != nullptr ? t->id : 0;
        lookAt(tx, t != nullptr ? t->eyeY() : in.playerEyeY, tz);
        turnBody(yawTo(tx - m.x, tz - m.z), 30.0f);
        if (sees && distSq < 8.0 * 8.0 && m.onGround) {  // AvoidEntityGoal<Player>
            m.moveSpeed = 0.6f;
            m.yaw = yawTo(-dx, -dz);
        }
        if (m.casting > 0) {  // (SpellcasterIllager: it stands and raises its arms while it casts)
            --m.casting;
            stop();
            if (mobs.host_.spellParticles) mobs.host_.spellParticles(m, m.castColor);
        }
        if (++m.shootCooldown >= 100 && m.casting <= 0) {  // EvokerAttackSpellGoal: 20 ticks of casting, then the fangs
            m.shootCooldown = 0;
            m.casting = 20;
            m.castColor = 0x664D59;  // (0.4, 0.3, 0.35)
            if (mobs.host_.sound) mobs.host_.sound("entity.evoker.prepare_attack", m.x, m.y, m.z, 1.0f, 1.0f, true);
            fangs(tx, ty, tz);
            if (mobs.host_.sound) mobs.host_.sound("entity.evoker.cast_spell", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
        (void)target;
        if (++m.attackCooldown >= 340) {
            m.attackCooldown = 0;
            int vexes = 0;
            for (const Mob& o : mobs.mobs_) vexes += !o.dead() && std::string_view(o.species->id) == "vex" && std::abs(o.x - m.x) < 16.0 && std::abs(o.z - m.z) < 16.0 ? 1 : 0;
            if (vexes < 8) {
                m.casting = 20;
                m.castColor = 0xB3B3CC;  // (0.7, 0.7, 0.8)
                if (mobs.host_.sound) mobs.host_.sound("entity.evoker.prepare_summon", m.x, m.y, m.z, 1.0f, 1.0f, true);
                for (int i = 0; i < 3; ++i) mobs.pending_.push_back({"vex", m.x - 1.0 + i, m.y + 1.0, m.z, target, [owner = m.id](Mob& v) { v.owner = owner; }});
            }
        }
    }

    // Shulker: stays where it is; every 1 to 5.5 s, with the player in sight within 16, a bullet that homes on them (4 and levitation).
    // It opens to fight and now and then to peek (armour 20 while shut), clings to any side of a block, and teleports when hurt below half
    // (one time in four) or when its block goes.
    // Shulker.findAttachableSurface / teleportSomewhere: a free cell with a solid block on some side; true if it found one (within 8, five
    // tries) and moved there.
    bool shulkerCling(int x, int y, int z) {
        if (mobBlocks(level.block(x, y, z))) return false;
        static constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        for (int f = 0; f < 6; ++f) {
            if (!mobBlocks(level.block(x + kStep[f][0], y + kStep[f][1], z + kStep[f][2]))) continue;
            m.attach = f;
            m.x = m.xo = x + 0.5, m.y = m.yo = y, m.z = m.zo = z + 0.5;
            return true;
        }
        return false;
    }
    void shulkerTeleport() {
        for (int i = 0; i < 5; ++i) {
            const int x = fl(m.x) + 8 - mobs.randomInt(17), y = fl(m.y) + 8 - mobs.randomInt(17), z = fl(m.z) + 8 - mobs.randomInt(17);
            if (!level.isLoaded(x, z) || !shulkerCling(x, y, z)) continue;
            m.peekTarget = 0;
            m.target = 0;
            if (mobs.host_.sound) mobs.host_.sound("entity.shulker.teleport", m.x, m.y, m.z, 1.0f, 1.0f, true);
            return;
        }
    }
    void shulkerPeek(int to) {
        if ((to == 0) != (m.peekTarget == 0) && mobs.host_.sound) mobs.host_.sound(to == 0 ? "entity.shulker.close" : "entity.shulker.open", m.x, m.y, m.z, 1.0f, 1.0f, true);
        m.peekTarget = to;
    }

    void shulker() {
        m.vx = m.vy = m.vz = 0.0;
        m.peekO = m.peek;
        const Aabb before = m.box();
        m.peek += std::clamp(static_cast<float>(m.peekTarget) / 100.0f - m.peek, -0.05f, 0.05f);  // (Shulker.updatePeekAmount)
        if (m.peek > m.peekO) {  // Shulker.onPeekAmountChange: its shell moves what is in the way
            const Aabb now = m.box();
            const double up[3] = {(now.maxX - before.maxX) + (now.minX - before.minX), (now.maxY - before.maxY) + (now.minY - before.minY), (now.maxZ - before.maxZ) + (now.minZ - before.minZ)};
            for (Mob& o : mobs.mobs_) {
                if (o.id != m.id && !o.dead() && o.vehicle == 0 && std::string_view(o.species->id) != "shulker" && (o.species->traits & kMobNoClip) == 0 && now.intersects(o.box())) {
                    const auto moved = collideAabb(level, o.box(), up[0], up[1], up[2]);
                    o.x += moved[0], o.y += moved[1], o.z += moved[2];
                    if (o.boat) o.boat->x = o.x, o.boat->y = o.y, o.boat->z = o.z;
                }
            }
            if (in.playerThere && in.mount == 0 && mobs.host_.carryPlayer && now.intersects(mobs.playerBox())) mobs.host_.carryPlayer(up[0], up[1], up[2]);
        }
        if (m.teleportOwed) {
            m.teleportOwed = false;
            shulkerTeleport();
            return;
        }
        if (m.age % 20 == 0) {  // its block gone: another side, or a jump elsewhere
            static constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            const int a = std::clamp(m.attach, 0, 5);
            if (!mobBlocks(level.block(fl(m.x) + kStep[a][0], fl(m.y + 0.01) + kStep[a][1], fl(m.z) + kStep[a][2])) && !shulkerCling(fl(m.x), fl(m.y + 0.01), fl(m.z))) shulkerTeleport();
        }
        const bool sees = in.playerTargetable && in.difficulty > 0 && distSq < 16.0 * 16.0 && canSeePlayer();
        if (!sees) {
            // ShulkerPeekGoal: now and then it opens a little (30) for one to three seconds
            if (m.peekTime > 0 && --m.peekTime == 0) shulkerPeek(0);
            else if (m.peekTime <= 0 && m.peekTarget != 0) shulkerPeek(0);
            else if (m.peekTime <= 0 && mobs.randomInt(40) == 0) shulkerPeek(30), m.peekTime = 20 * (1 + mobs.randomInt(3));
            return;
        }
        shulkerPeek(100);  // (ShulkerAttackGoal: wide open while it fights)
        m.peekTime = 0;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        if (--m.shootCooldown > 0) return;
        m.shootCooldown = 20 + mobs.randomInt(10) * 10;
        mobs.shoot(Projectile::Kind::ShulkerBullet, m.x, m.y + 0.5, m.z, 0.0, 0.15, 0.0, 4.0f, m.id);
        if (mobs.host_.sound) mobs.host_.sound("entity.shulker.shoot", m.x, m.y, m.z, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
    }

    // The Wither (WitherBoss.customServerAiStep): 220 ticks charging after it is made, healing to full, then a blast (7); after that it
    // hovers 5 over the player's head, keeps some way off, heals 1 a second and fires a wither skull from one of its heads every second
    // (WitherSkull: a blast of 1; one that hits the player hurts 8 and withers them). Below half health its armour turns arrows away
    // (Mobs::tickShots). Its side heads pick their own targets (witherSideHeads); hurt, it breaks the blocks round it.
    void wither() {
        if (m.bossInvul > 0) {
            m.vx = m.vy = m.vz = 0.0;
            if (m.bossInvul % 10 == 0) m.health = std::min(sp().health, m.health + 10.0f);
            if (--m.bossInvul == 0) {
                if (mobs.host_.explode) mobs.host_.explode(m.x, m.y + 1.75, m.z, 7.0f, mobs.griefing_, false);
                if (mobs.host_.sound) mobs.host_.sound("entity.wither.spawn", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
            return;
        }
        if (m.age % 20 == 0) m.health = std::min(sp().health, m.health + 1.0f);
        const bool hunting = in.playerTargetable && in.difficulty > 0 && distSq < 64.0 * 64.0;
        m.target = hunting ? 1 : 0;
        double tx = m.x, ty = m.y, tz = m.z;
        if (hunting) {
            ty = in.player[1] + 5.0;
            const double flat = std::sqrt(dx * dx + dz * dz);
            if (flat > 9.0) {
                tx = in.player[0];
                tz = in.player[2];
            }
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            turnBody(yawTo(dx, dz), 20.0f);
            if (++m.shootCooldown >= 20 && canSeePlayer()) {
                m.shootCooldown = 0;
                const double side = static_cast<double>(mobs.randomInt(3) - 1) * 1.3;  // (one of the three heads)
                const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
                const double hx = m.x + std::cos(yr) * side, hy = m.y + 3.0, hz = m.z + std::sin(yr) * side;
                const double vx = in.player[0] - hx, vy = in.playerEyeY - 0.5 - hy, vz = in.player[2] - hz;
                const double l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
                // WitherBoss.performRangedAttack: the middle head's skull is a dangerous (blue) one time in 1000; its inertia is 0.73 and its
                // blast breaks all but the wither-immune blocks. Both start at 0.1 a block (the vector is normalized).
                const bool dangerous = side == 0.0 && mobs.random() < 0.001;
                mobs.shoot(Projectile::Kind::WitherSkull, hx, hy, hz, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 8.0f, m.id);
                mobs.lastShot().crit = dangerous;  // (`crit` on a wither skull: the dangerous one)
                if (mobs.host_.sound) mobs.host_.sound("entity.wither.shoot", m.x, m.y, m.z, 3.0f, 1.0f, true);
            }
        } else if (m.age % 100 == 0) {
            m.flyTargetX = m.x + (mobs.random() - 0.5) * 20.0;
            m.flyTargetZ = m.z + (mobs.random() - 0.5) * 20.0;
        }
        if (!hunting) {
            tx = m.flyTargetX;
            tz = m.flyTargetZ;
        }
        const double ex = tx - m.x, ey = ty - m.y, ez = tz - m.z;
        m.vy += (std::clamp(ey, -1.0, 1.0) * 0.6 - m.vy) * 0.6 * 0.1;
        const double flat = std::sqrt(ex * ex + ez * ez);
        if (flat > 0.5) {
            m.vx += (ex / flat * 0.3 - m.vx) * 0.1;
            m.vz += (ez / flat * 0.3 - m.vz) * 0.1;
        }
        if (m.age % 400 == 0 && mobs.host_.sound) mobs.host_.sound("entity.wither.ambient", m.x, m.y, m.z, 3.0f, 1.0f, true);
        witherSideHeads();
        // WitherBoss.customServerAiStep: 20 ticks after a hurt, with mob griefing, the blocks of its box (3 x 4 x 3 round it) break.
        if (m.destroyBlocks > 0 && --m.destroyBlocks == 0 && mobs.griefing_ && mobs.host_.witherBreak) {
            bool broke = false;
            for (int y = fl(m.y); y <= fl(m.y) + 3; ++y) {
                for (int x = fl(m.x) - 1; x <= fl(m.x) + 1; ++x) {
                    for (int z = fl(m.z) - 1; z <= fl(m.z) + 1; ++z) {
                        if (!mobBlocks(level.block(x, y, z))) continue;
                        mobs.host_.witherBreak(x, y, z);
                        broke = true;
                    }
                }
            }
            if (broke && mobs.host_.sound) mobs.host_.sound("entity.wither.break_block", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
    }

    // WitherBoss.customServerAiStep, the side heads: each looks again every 10 to 19 ticks. With a target still in reach (30) it fires a skull
    // and waits 40 to 59 ticks; without one it picks a living thing round it (20 across, 8 up and down, not undead; the player too). On
    // normal and hard a head idle for 16 looks fires a dangerous (blue) skull at a random point near the Wither.
    void witherSideHeads() {
        const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        for (int i = 0; i < 2; ++i) {
            {  // WitherBoss.aiStep: the head turns to what it is after, or back the way the body faces
                const std::size_t n = static_cast<std::size_t>(i);
                const int who = m.sideTarget[n];
                const Mob* t = who > 0 ? mobs.find(who) : nullptr;
                const auto ease = [](float from, float to, float most) { return from + std::clamp(wrapDegrees(to - from), -most, most); };
                if (who < 0 || t != nullptr) {
                    const double side = i == 0 ? -1.3 : 1.3;
                    const double ex = (t != nullptr ? t->x : in.player[0]) - (m.x + std::cos(yr) * side), ey = (t != nullptr ? t->eyeY() : in.playerEyeY) - (m.y + 2.2),
                                 ez = (t != nullptr ? t->z : in.player[2]) - (m.z + std::sin(yr) * side);
                    m.sideYaw[n] = ease(m.sideYaw[n], yawTo(ex, ez), 10.0f);
                    m.sidePitch[n] = ease(m.sidePitch[n], static_cast<float>(-std::atan2(ey, std::sqrt(ex * ex + ez * ez)) * 180.0 / kPi), 40.0f);
                } else {
                    m.sideYaw[n] = ease(m.sideYaw[n], m.yaw, 10.0f);
                }
            }
            int& wait = m.sideShot[static_cast<std::size_t>(i)];
            if (--wait > 0) continue;
            wait = 10 + mobs.randomInt(10);
            const double side = i == 0 ? -1.3 : 1.3;
            const double hx = m.x + std::cos(yr) * side, hy = m.y + 2.2, hz = m.z + std::sin(yr) * side;
            const auto fire = [&](double tx, double ty, double tz, bool dangerous) {
                const double vx = tx - hx, vy = ty - hy, vz = tz - hz, l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
                mobs.shoot(Projectile::Kind::WitherSkull, hx, hy, hz, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 8.0f, m.id);
                mobs.lastShot().crit = dangerous;
                if (mobs.host_.sound) mobs.host_.sound("entity.wither.shoot", m.x, m.y, m.z, 3.0f, 1.0f, true);
            };
            int& idle = m.sideIdle[static_cast<std::size_t>(i)];
            if (in.difficulty >= 2 && idle++ > 15) {
                fire(m.x - 10.0 + mobs.random() * 20.0, m.y - 5.0 + mobs.random() * 10.0, m.z - 10.0 + mobs.random() * 20.0, true);
                idle = 0;
            }
            int& who = m.sideTarget[static_cast<std::size_t>(i)];
            if (who != 0) {
                const Mob* t = who > 0 ? mobs.find(who) : nullptr;
                const bool ok = who < 0 ? in.playerTargetable && in.difficulty > 0 && distSq <= 900.0
                                        : t != nullptr && !t->dead() && (t->x - m.x) * (t->x - m.x) + (t->y - m.y) * (t->y - m.y) + (t->z - m.z) * (t->z - m.z) <= 900.0;
                if (!ok) {
                    who = 0;
                    continue;
                }
                fire(who < 0 ? in.player[0] : t->x, who < 0 ? in.playerEyeY - 0.5 : t->y + static_cast<double>(t->height) * 0.5, who < 0 ? in.player[2] : t->z, false);
                wait = 40 + mobs.randomInt(20);
                idle = 0;
                continue;
            }
            std::vector<int> near;
            if (in.playerTargetable && in.difficulty > 0 && std::abs(in.player[0] - m.x) <= 20.0 && std::abs(in.player[1] - m.y) <= 8.0 + m.height && std::abs(in.player[2] - m.z) <= 20.0) near.push_back(-1);
            for (const Mob& o : mobs.mobs_) {
                if (o.dead() || &o == &m || mobs.undeadMob(o) || (o.species->traits & (kMobCart | kMobBoat | kMobCushion | kMobCrystal)) != 0) continue;
                if (std::abs(o.x - m.x) <= 20.0 && std::abs(o.y - m.y) <= 8.0 + m.height && std::abs(o.z - m.z) <= 20.0) near.push_back(o.id);
            }
            if (!near.empty()) who = near[static_cast<std::size_t>(mobs.randomInt(static_cast<int>(near.size())))];
        }
    }

    // The Warden (its Brain, much simplified): blind; it notices a player within 16 who moves without sneaking (and anyone within 5, or
    // anyone who hits it) and goes after them for good; a blow of 30 (scaled) every 18 ticks in reach; out of reach but within 15 and in
    // sight, the sonic boom (34 ticks of charging, 10 through armour, a long push) at most every 2 seconds; darkness on the player within 20
    // every 6 seconds; a minute without anyone to chase and it digs back down. Its roar, sniff, blow and sonic boom play the game's keyframes
    // (keyframe_animation.hpp), as do its emerging and digging.
    // Its anger (AngerManagement, WardenAi): vibrations it hears (Mobs::hearVibration) and sniffing raise it, a second takes one off; at 40 it
    // goes to where it heard something, at 80 it hunts the player. Its heartbeat quickens with it.
    void warden() {
        if (m.emerging > 0) {  // (coming up: still, its emerge sound at the start)
            if (m.emerging == 134 && mobs.host_.sound) mobs.host_.sound("entity.warden.emerge", m.x, m.y, m.z, 1.0f, 1.0f, true);
            --m.emerging;
            m.moveSpeed = 0.0f;
            return;
        }
        if (m.digging > 0) {  // (going down: still; gone at the end)
            if (--m.digging == 0) {
                m.health = 0.0f;
                m.deathTime = 100;
            }
            m.moveSpeed = 0.0f;
            return;
        }
        if (m.listenCooldown > 0) --m.listenCooldown;
        if (m.touchWait > 0) --m.touchWait;
        if (m.age % 20 == 0 && m.anger > 0) --m.anger;
        if (!in.playerTargetable || in.difficulty == 0) m.anger = 0;
        const int wasTarget = m.target;
        m.target = m.anger >= 80 ? 1 : 0;
        if (m.swinging > 0) --m.swinging;
        if (m.booming > 0) --m.booming;
        if (m.target != 0 && wasTarget == 0) {  // (Roar: when it first goes for someone it stands and roars, 84 ticks)
            m.roaring = 84;
            if (mobs.host_.sound) mobs.host_.sound("entity.warden.roar", m.x, m.y, m.z, 3.0f, 1.0f, true);
        }
        if (m.roaring > 0 || m.sniffing > 0) {  // (standing still through the roar and the sniff)
            if (m.roaring > 0) --m.roaring;
            if (m.sniffing > 0) --m.sniffing;
            stop();
            if (m.target != 0) lookAt(in.player[0], in.playerEyeY, in.player[2]);
            return;
        }
        if (m.age % 120 == 0 && distSq < 20.0 * 20.0 && mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer("darkness", 0, 260);
        const int beat = 40 - static_cast<int>(std::floor(std::clamp(static_cast<float>(m.anger) / 80.0f, 0.0f, 1.0f) * 30.0f));  // (getHeartBeatDelay)
        if (m.age % beat == 0 && mobs.host_.sound) mobs.host_.sound("entity.warden.heartbeat", m.x, m.y, m.z, 5.0f, 1.0f, true);
        if (m.target == 0) {
            if (m.anger == 0 && ++m.idle > 1200) {  // (a minute calm: it digs back into the ground)
                if (mobs.host_.sound) mobs.host_.sound("entity.warden.dig", m.x, m.y, m.z, 5.0f, 1.0f, true);
                m.digging = 100;
                return;
            }
            if (m.age % 80 == 0 && mobs.host_.sound) mobs.host_.sound(m.anger >= 40 ? "entity.warden.agitated" : "entity.warden.ambient", m.x, m.y, m.z, 1.0f, 1.0f, true);
            if (--m.sniffCooldown <= 0) {  // (Sniffing: one near enough is smelled; one further off is somewhere to go)
                m.sniffCooldown = 100 + mobs.randomInt(101);
                m.sniffing = 83;
                if (mobs.host_.sound) mobs.host_.sound("entity.warden.sniff", m.x, m.y, m.z, 5.0f, 1.0f, true);
                const double horizontal = dx * dx + dz * dz;
                if (in.playerTargetable && horizontal < 6.0 * 6.0 && std::abs(dy) < 20.0) m.anger = std::min(150, m.anger + 35);
                else if (in.playerTargetable && distSq < 24.0 * 24.0) m.disturbed = true, m.disturbX = in.player[0], m.disturbY = in.player[1], m.disturbZ = in.player[2];
            }
            if (m.disturbed && m.anger >= 40) {  // (investigating: walks there, and is done when it gets there)
                walkTo(m.disturbX, m.disturbY, m.disturbZ, 0.7f);
                if ((m.x - m.disturbX) * (m.x - m.disturbX) + (m.z - m.disturbZ) * (m.z - m.disturbZ) < 4.0) m.disturbed = false;
                return;
            }
            wander();
            return;
        }
        if (m.age % 80 == 0 && mobs.host_.sound) mobs.host_.sound("entity.warden.angry", m.x, m.y, m.z, 1.0f, 1.0f, true);
        m.idle = 0;
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        const double dist = std::sqrt(distSq);
        if (m.shootCooldown > 0) {  // charging the sonic boom: stands and aims
            m.moveSpeed = 0.0f;
            m.path.clear();
            turnBody(yawTo(dx, dz), 30.0f);
            if (--m.shootCooldown == 0 && dist < 20.0) {
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(10.0f, m.x, m.z, 2.5f);
                if (mobs.host_.sound) mobs.host_.sound("entity.warden.sonic_boom", m.x, m.y, m.z, 3.0f, 1.0f, true);
                m.burst = 40;  // (its cooldown)
            }
            return;
        }
        if (m.burst > 0) --m.burst;
        walkTo(in.player[0], in.player[1], in.player[2], 1.2f);
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (canHitPlayer()) {
            if (m.attackCooldown <= 0) {
                m.attackCooldown = 18;
                m.swinging = 7;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty), m.x, m.z, 0.5f);
                if (mobs.host_.sound) mobs.host_.sound("entity.warden.attack_impact", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
        } else if (dist > 3.0 && dist < 15.0 && m.burst <= 0 && canSeePlayer()) {
            m.shootCooldown = 34;
            m.booming = 60;
            if (mobs.host_.sound) mobs.host_.sound("entity.warden.sonic_charge", m.x, m.y, m.z, 3.0f, 1.0f, true);
        }
    }

    // Breeze (BreezeAi: Shoot, LongJump): with the player in sight within 24 it fires a wind charge every 2 seconds (1 and a big push where
    // it bursts, throwing what is near and working doors and levers) and every 3 or so breathes in and leaps (0.7 up, half a block a tick
    // sideways, round the player); between, it slides to the player's sides. Deflecting projectiles is in Mobs::tickShots.
    void breeze() {
        const bool sees = in.playerTargetable && in.difficulty > 0 && distSq < 24.0 * 24.0 && canSeePlayer();
        if (!sees) {
            m.motion.play(MobClip::None);
            wander();
            return;
        }
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        turnBody(yawTo(dx, dz), 30.0f);
        if (m.motion.clip == MobClip::Jump && m.onGround && m.motion.age - m.motion.clipAge > 2) m.motion.play(MobClip::None);
        if (m.motion.clip == MobClip::Slide && m.pathIndex >= m.path.size()) m.motion.play(MobClip::None);
        if (m.shootCooldown == 25 && mobs.host_.sound) mobs.host_.sound("entity.breeze.charge", m.x, m.y, m.z, 1.0f, 1.0f, true);  // (Shoot: a wind-up of 15 ticks)
        if (m.shootCooldown == 25 && m.motion.clip != MobClip::Jump && m.motion.clip != MobClip::Inhale) m.motion.play(MobClip::Shoot, 19);  // (and four to come down from it)
        if (++m.shootCooldown >= 40) {
            m.shootCooldown = 0;
            const double vx = in.player[0] - m.x, vy = in.playerEyeY - 0.5 - (m.y + 1.2), vz = in.player[2] - m.z;
            const double l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
            mobs.shoot(Projectile::Kind::WindCharge, m.x, m.y + 1.2, m.z, vx / l * 0.7, vy / l * 0.7, vz / l * 0.7, 1.0f, m.id);
            if (mobs.host_.sound) mobs.host_.sound("entity.breeze.shoot", m.x, m.y, m.z, 1.5f, 1.0f, true);
        }
        if (m.onGround && m.attackCooldown == 50 && mobs.host_.sound) mobs.host_.sound("entity.breeze.inhale", m.x, m.y, m.z, 1.0f, 1.0f, true);  // (LongJump: it breathes in first)
        if (m.onGround && m.attackCooldown == 50) m.motion.play(MobClip::Inhale);
        if (m.onGround && m.attackCooldown >= 50 && m.attackCooldown < 60) m.moveSpeed = 0.0f, m.path.clear();
        // Slide: on the ground, now and then it glides to a spot four to eight blocks off to the player's side
        if (m.onGround && m.attackCooldown < 50 && m.pathIndex >= m.path.size() && mobs.randomInt(40) == 0) {
            const double side = (mobs.randomInt(2) == 0 ? 1.0 : -1.0) * (4.0 + mobs.random() * 4.0), flat = std::max(1.0e-6, std::sqrt(dx * dx + dz * dz));
            walkTo(in.player[0] - dz / flat * side, in.player[1], in.player[2] + dx / flat * side, 1.2f);
            if (m.motion.clip == MobClip::None && m.pathIndex < m.path.size()) m.motion.play(MobClip::Slide);
        }
        if (m.onGround && ++m.attackCooldown >= 60) {
            m.attackCooldown = mobs.randomInt(20);
            const double a = std::atan2(dz, dx) + (mobs.random() - 0.5) * 2.0;
            m.vy = 0.7;
            m.vx = std::cos(a) * 0.5;
            m.vz = std::sin(a) * 0.5;
            m.motion.play(MobClip::Jump);
            if (mobs.host_.sound) mobs.host_.sound("entity.breeze.jump", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
    }

    // Creaking: bound to its heart (the anchor); it crumbles when the heart is gone, by day, or more than 32 blocks from it; it cannot move
    // or hit while the player looks at it (Creaking.checkCanMove: the player's look within 0.9 of it, in sight); else it walks at them and
    // hits for 3 (scaled). Hurt, it only twitches while its heart stands (Mobs::hurt): resin bits fly and a trail runs to the heart.
    void creaking() {
        const bool heart = m.anchored && mobs.host_.heartAt && mobs.host_.heartAt(fl(m.anchorX), fl(m.anchorY), fl(m.anchorZ));
        const double hx = m.anchorX + 0.5 - m.x, hz = m.anchorZ + 0.5 - m.z;
        if (!heart || !in.night || hx * hx + hz * hz > 32.0 * 32.0) {
            if (mobs.host_.sound) mobs.host_.sound("entity.creaking.death", m.x, m.y, m.z, 1.0f, 1.0f, true);
            m.health = 0.0f;
            m.deathTime = 100;
            return;
        }
        bool watched = false;
        for (const double h : {m.eyeY(), m.y + static_cast<double>(m.height) * 0.5, m.y}) {  // (LivingEntity.isLookingAtMe at its eyes, middle and feet)
            const double ex = m.x - in.player[0], ey = h - in.playerEyeY, ez = m.z - in.player[2];
            const double l = std::max(1.0e-6, std::sqrt(ex * ex + ey * ey + ez * ez));
            const double facing = (ex * in.playerLook[0] + ey * in.playerLook[1] + ez * in.playerLook[2]) / l;
            watched = watched || (in.playerTargetable && facing > 0.9 && l < 64.0);
        }
        watched = watched && canSeePlayer();
        if (watched) {
            m.moveSpeed = 0.0f;
            m.path.clear();
            if (m.burst == 0 && mobs.host_.sound) mobs.host_.sound("entity.creaking.freeze", m.x, m.y, m.z, 1.0f, 1.0f, true);
            m.burst = 1;
            return;
        }
        if (m.burst == 1 && mobs.host_.sound) mobs.host_.sound("entity.creaking.unfreeze", m.x, m.y, m.z, 1.0f, 1.0f, true);
        m.burst = 0;
        m.swooping = in.playerTargetable && in.difficulty != 0 && distSq <= 24.0 * 24.0;  // (Creaking.isActive: its eyes are lit)
        if (!m.swooping) {
            wander();
            return;
        }
        lookAt(in.player[0], in.playerEyeY, in.player[2]);
        walkTo(in.player[0], in.player[1], in.player[2], 1.0f);
        if (m.attackCooldown > 0) --m.attackCooldown;
        if (m.attackCooldown <= 0 && canHitPlayer()) {
            m.attackCooldown = 40;
            if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty), m.x, m.z, 0.4f);
            if (mobs.host_.sound) mobs.host_.sound("entity.creaking.attack", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
    }

    // Allay: with nothing in its hand it drifts round the player (within 16) or about; with an item it flies to the nearest item of that kind
    // within 32 that it is not waiting out (a cooldown of 3 seconds after a delivery), takes it, and once it has a stack's worth or no more
    // are near, flies to the player (or to a note block it heard in the last 30 s) and drops them. It dances near a playing jukebox, and a
    // dancing one given an amethyst shard duplicates (5 minutes between). Its held item is drawn between its arms.
    void allay() {
        double tx = m.x, ty = m.y, tz = m.z;
        if (m.shootCooldown > 0) --m.shootCooldown;
        if (m.duplicateCooldown > 0) --m.duplicateCooldown;
        if (m.noteTicks > 0) --m.noteTicks;
        // Allay.setJukeboxPlaying: a song playing within 10 makes it dance where it is (and lets it duplicate)
        m.dancing = false;
        for (const auto& j : in.jukeboxes) {
            const double ex = j[0] + 0.5 - m.x, ey = j[1] + 0.5 - m.y, ez = j[2] + 0.5 - m.z;
            if (ex * ex + ey * ey + ez * ez <= 10.0 * 10.0) m.dancing = true;
        }
        if (m.dancing) {
            m.vx *= 0.8, m.vy *= 0.8, m.vz *= 0.8;
            return;
        }
        std::optional<std::array<double, 4>> item;
        if (!m.mainHand.empty() && m.temper < 64 && m.shootCooldown <= 0 && mobs.host_.findItem) item = mobs.host_.findItem(m.mainHand, m.x, m.y, m.z, 32.0);
        if (item) {
            tx = (*item)[0];
            ty = (*item)[1] + 0.3;
            tz = (*item)[2];
            const double ex = tx - m.x, ey = ty - m.y, ez = tz - m.z;
            if (ex * ex + ey * ey + ez * ez < 1.5 && mobs.host_.takeItem) {
                m.temper += mobs.host_.takeItem(static_cast<int>((*item)[3]));
                if (mobs.host_.sound) mobs.host_.sound("entity.allay.item_taken", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
        } else if (m.temper > 0 && m.noteTicks > 0) {  // the delivery to the note block it heard (GoAndGiveItemsToTarget: LIKED_NOTEBLOCK first)
            tx = m.note[0] + 0.5;
            ty = m.note[1] + 1.5;
            tz = m.note[2] + 0.5;
            const double ex = tx - m.x, ey = ty - m.y, ez = tz - m.z;
            if (ex * ex + ey * ey + ez * ez < 4.0 && mobs.host_.dropItem) {
                if (const auto it = itemRegistry().find(m.mainHand)) {
                    for (int left = m.temper; left > 0; left -= 64) mobs.host_.dropItem(ItemStack(*it, std::min(64, left)), tx, ty - 0.5, tz);
                }
                mobs.tell("allay_drop_item_on_block", m, m.mainHand);
                m.temper = 0;
                m.shootCooldown = 60;
                if (mobs.host_.sound) mobs.host_.sound("entity.allay.item_thrown", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
        } else if (m.temper > 0 && in.playerTargetable) {  // the delivery
            tx = in.player[0];
            ty = in.playerEyeY;
            tz = in.player[2];
            if (distSq < 6.0 && mobs.host_.dropItem) {
                if (const auto it = itemRegistry().find(m.mainHand)) {
                    for (int left = m.temper; left > 0; left -= 64) mobs.host_.dropItem(ItemStack(*it, std::min(64, left)), in.player[0], in.player[1] + 0.5, in.player[2]);
                }
                m.temper = 0;
                m.shootCooldown = 60;
                if (mobs.host_.sound) mobs.host_.sound("entity.allay.item_thrown", m.x, m.y, m.z, 1.0f, 1.0f, false);
            }
        } else if (distSq < 16.0 * 16.0 && in.playerTargetable) {
            tx = in.player[0] + std::sin(m.age * 0.03) * 2.5;
            ty = in.playerEyeY + 0.5;
            tz = in.player[2] + std::cos(m.age * 0.03) * 2.5;
        } else {
            tx = m.x + std::sin(m.age * 0.02) * 3.0;
            ty = m.y;
            tz = m.z + std::cos(m.age * 0.02) * 3.0;
        }
        const double ex = tx - m.x, ey = ty - m.y, ez = tz - m.z;
        const double l = std::max(1.0e-6, std::sqrt(ex * ex + ey * ey + ez * ez));
        const double accel = l > 1.0 ? 0.04 : 0.01;
        m.vx += ex / l * accel;
        m.vy += ey / l * accel;
        m.vz += ez / l * accel;
        if (std::abs(m.vx) + std::abs(m.vz) > 0.01) turnBody(yawTo(m.vx, m.vz), 20.0f);
        if (m.age % 300 == 0 && mobs.host_.sound) mobs.host_.sound(m.mainHand.empty() ? "entity.allay.ambient_without_item" : "entity.allay.ambient_with_item", m.x, m.y, m.z, 1.0f, 1.0f, false);
    }

    // Parrot: it flies about (ParrotWanderGoal: a spot within 8 that is air; it drifts down and perches between flights, falling at 0.6
    // of the speed), keeps near another mob that is no parrot (FollowMobGoal: within 7, to 3), panics when hurt, and one time in 400 a
    // tick, one time in 2 then, it imitates a monster within 20 (Parrot.imitateNearbyMobs). A tamed one sits when told and otherwise
    // keeps with its owner (FollowOwnerGoal: from 5 away to 1, a jump to them beyond 12).
    // A tamed one that bumps into the player lands on a free shoulder (LandOnOwnersShoulderGoal); a jukebox near sets it dancing.
    void parrot() {
        if (mobs.randomInt(400) == 0) (void)mobs.imitateNearby(m);
        ++m.shoulderWait;
        // Parrot.calculateFlapping: the wings beat while it is off the ground
        m.flapO = m.flap, m.flapSpeedO = m.flapSpeed;
        m.flapSpeed = std::clamp(m.flapSpeed + (m.onGround ? -1.0f : 4.0f) * 0.3f, 0.0f, 1.0f);
        if (!m.onGround && m.flapping < 1.0f) m.flapping = 1.0f;
        m.flapping *= 0.9f;
        m.flap += m.flapping * 2.0f;
        m.dancing = false;  // (Parrot.aiStep: a jukebox playing whose middle is within 3.46)
        for (const auto& j : in.jukeboxes) {
            const double ex = j[0] + 0.5 - m.x, ey = j[1] + 0.5 - m.y, ez = j[2] + 0.5 - m.z;
            if (ex * ex + ey * ey + ez * ez < 3.46 * 3.46) m.dancing = true;
        }
        const auto settle = [&] {  // (no flight: it falls, slowed to 0.6)
            m.vy -= 0.08;
            if (!m.onGround && m.vy < 0.0) m.vy *= 0.6;
        };
        const auto flyTo = [&](double x, double y, double z) {
            const double tx = x - m.x, ty = y - m.y, tz = z - m.z, l = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            m.vx += tx / l * 0.04;
            m.vy += ty / l * 0.04;
            m.vz += tz / l * 0.04;
            turnBody(yawTo(m.vx, m.vz), 20.0f);
        };
        if (m.tamed) {
            if (m.sitting) {
                settle();
                return;
            }
            if (in.shoulderLand && m.shoulderWait > 100 && m.leash == 0 && std::abs(m.x - in.player[0]) < (m.width + in.playerWidth) / 2.0 &&
                std::abs(m.z - in.player[2]) < (m.width + in.playerWidth) / 2.0 && m.y < in.player[1] + in.playerHeight && m.y + m.height > in.player[1]) {
                bool left = false, right = false;
                for (const Mob& o : mobs.mobs_) left |= o.shoulder == 1, right |= o.shoulder == 2;
                if (!left || !right) {
                    m.shoulder = left ? 2 : 1;
                    m.shoulderTicks = 0;
                    m.vx = m.vy = m.vz = 0.0;
                    return;
                }
            }
            if (distSq > 144.0 && in.playerTargetable) {  // (FollowOwnerGoal.teleportToAroundOwner)
                m.x = m.xo = in.player[0] + mobs.randomInt(5) - 2;
                m.y = m.yo = in.player[1] + 1.0;
                m.z = m.zo = in.player[2] + mobs.randomInt(5) - 2;
                return;
            }
            if (distSq > 25.0 || (m.flyTimer > 0 && distSq > 1.0)) {
                m.flyTimer = distSq > 25.0 ? 20 : m.flyTimer - 1;
                flyTo(in.player[0], in.playerEyeY, in.player[2]);
                return;
            }
        }
        if (m.panic > 0) {
            --m.panic;
            if (m.panic % 20 == 19) m.flyTargetX = m.x + (mobs.random() - 0.5) * 16.0, m.flyTargetY = m.y + mobs.random() * 4.0, m.flyTargetZ = m.z + (mobs.random() - 0.5) * 16.0;
            flyTo(m.flyTargetX, m.flyTargetY, m.flyTargetZ);
            m.vx *= 1.0 + 0.25 * 0.05, m.vz *= 1.0 + 0.25 * 0.05;
            return;
        }
        if (!m.tamed) {
            for (const Mob& o : mobs.mobs_) {
                if (o.dead() || &o == &m || o.species == m.species) continue;
                const double ex = o.x - m.x, ey = o.y - m.y, ez = o.z - m.z, d = ex * ex + ey * ey + ez * ez;
                if (d > 49.0) continue;
                if (d > 9.0) {
                    flyTo(o.x, o.y + 1.0, o.z);
                    return;
                }
                break;
            }
        }
        if (--m.flyTimer <= 0) {
            m.flyTimer = 60 + mobs.randomInt(120);
            m.flyTargetX = m.x + (mobs.random() - 0.5) * 16.0, m.flyTargetY = m.y + (mobs.random() - 0.4) * 6.0, m.flyTargetZ = m.z + (mobs.random() - 0.5) * 16.0;
            if (mobs.randomInt(3) == 0 || !blockRegistry().state(level.block(fl(m.flyTargetX), fl(m.flyTargetY), fl(m.flyTargetZ))).has(kStateAir)) m.flyTargetX = std::nan("");
        }
        if (std::isnan(m.flyTargetX) || (m.flyTargetX - m.x) * (m.flyTargetX - m.x) + (m.flyTargetZ - m.z) * (m.flyTargetZ - m.z) < 1.0) {
            settle();
            return;
        }
        flyTo(m.flyTargetX, m.flyTargetY, m.flyTargetZ);
    }

    // Bee: angry (hit by the player, or its hive robbed) it flies at the player and stings once (2, and poison: 10 s on Normal, 18 on
    // Hard), then dies within 1200 ticks (Bee.tick). Otherwise it goes home (BeeEnterHiveGoal: within 2 of the hive it goes in) when it
    // has nectar, at night, in rain or after 3600 ticks without nectar, not in the 400 ticks after it came out; finds a hive with room
    // within 20 every 200 ticks (BeeLocateHiveGoal); pollinates a #bee_attractive block within 5 (BeePollinateGoal: 400 ticks at it give
    // nectar), grows crops under it with nectar (BeeGrowCropGoal: 1 in 30 a tick, 10 at most) and wanders round (BeeWanderGoal).
    // It remembers the flower it last pollinated and flies back to it 600 ticks after leaving the hive with none near (BeeGoToKnownFlowerGoal:
    // gives up after 2400 ticks or past 48 blocks), and it finds its way to the hive and the flower round blocks (findFlyPath; it gives a hive up
    // after 2400 ticks of trying, BeeGoToHiveGoal). ponytail: no hive blacklist, no campfire check against angering.
    void bee() {
        if (m.stung && ++m.stingAge % 5 == 0 && mobs.randomInt(std::clamp(1200 - m.stingAge, 1, 1200)) == 0) {
            m.invulnerable = 0;
            mobs.hurt(m.id, 1000.0f, m.x, m.z, 0.0f, false, true);
            return;
        }
        if (m.stayOut > 0) --m.stayOut;
        if (!m.nectar) ++m.noNectar;
        const auto flyTo = [&](double x, double y, double z, double accel) {
            const double tx = x - m.x, ty = y - m.y, tz = z - m.z, l = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            m.vx += tx / l * accel;
            m.vy += ty / l * accel;
            m.vz += tz / l * accel;
            turnBody(yawTo(m.vx, m.vz), 20.0f);
        };
        const auto flyAlong = [&](int gx, int gy, int gz, double accel) {  // (round what is in the way, on a path found again every 2 s)
            const std::array<int, 3> goal{gx, gy, gz};
            if ((goal != m.pathGoal || --m.repathTimer <= 0) && mobs.pathBudget_ > 0) {
                --mobs.pathBudget_;
                m.path = findFlyPath(level, {fl(m.x), fl(m.y + m.height / 2.0), fl(m.z)}, goal, 300);
                m.pathIndex = 0;
                m.pathGoal = goal;
                m.repathTimer = 40;
            }
            while (m.pathIndex < m.path.size()) {
                const auto& n = m.path[m.pathIndex];
                const double dx = n[0] + 0.5 - m.x, dy = n[1] + 0.5 - (m.y + m.height / 2.0), dz = n[2] + 0.5 - m.z;
                if (dx * dx + dy * dy + dz * dz > 0.36) break;
                ++m.pathIndex;
            }
            if (m.pathIndex < m.path.size()) flyTo(m.path[m.pathIndex][0] + 0.5, m.path[m.pathIndex][1] + 0.5 - m.height / 2.0, m.path[m.pathIndex][2] + 0.5, accel);
            else flyTo(gx + 0.5, gy + 0.5, gz + 0.5, accel);
        };
        if (m.angry > 0 && !m.stung && in.playerTargetable && in.difficulty > 0 && distSq < 48.0 * 48.0) {
            --m.angry;
            flyTo(in.player[0], in.player[1] + 1.0, in.player[2], 0.04);
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.attackCooldown <= 0 && canHitPlayer()) {
                m.attackCooldown = 20;
                if (mobs.host_.hurtPlayer) mobs.host_.hurtPlayer(scaleForDifficulty(sp().attack, in.difficulty), m.x, m.z, 0.4f);
                if (in.difficulty >= 2 && mobs.host_.effectOnPlayer) mobs.host_.effectOnPlayer("poison", 0, in.difficulty >= 3 ? 360 : 200);
                if (mobs.host_.sound) mobs.host_.sound("entity.bee.sting", m.x, m.y, m.z, 1.0f, 1.0f, true);
                m.stung = true;
                m.angry = 0;
            }
            return;
        }
        m.angry = 0;
        if (breedGoal([&](const Mob& o) { flyTo(o.x, o.y, o.z, (o.x - m.x) * (o.x - m.x) + (o.z - m.z) * (o.z - m.z) > 1.0 ? 0.02 : 0.0); })) return;
        if (distSq < 100.0 && isFoodOf("bee", in.playerHolding)) {  // (TemptGoal)
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
            if (distSq > 6.25) flyTo(in.player[0], in.player[1] + 1.0, in.player[2], 0.02);
            return;
        }
        const BlockRegistry& registry = blockRegistry();
        const auto isHive = [&](int x, int y, int z) { const std::string& n = registry.type(level.block(x, y, z)).name; return n == "beehive" || n == "bee_nest"; };
        const auto inside = [&](const std::array<int, 3>& h) {
            int n = 0;
            for (const Mob& o : mobs.mobs_) n += o.inHive > 0 && o.hive == h ? 1 : 0;
            return n;
        };
        if (m.hive && !isHive((*m.hive)[0], (*m.hive)[1], (*m.hive)[2])) m.hive.reset();
        if (!m.hive && --m.hiveSearch <= 0) {
            m.hiveSearch = 200;
            double best = 1.0e9;
            for (int dx = -20; dx <= 20; ++dx) {
                for (int dz = -20; dz <= 20; ++dz) {
                    for (int dy = -10; dy <= 10; ++dy) {
                        const int x = fl(m.x) + dx, y = fl(m.y) + dy, z = fl(m.z) + dz;
                        const double d = dx * dx + dy * dy + dz * dz;
                        if (d < best && d <= 400.0 && isHive(x, y, z) && inside({x, y, z}) < 3) best = d, m.hive = std::array<int, 3>{x, y, z};
                    }
                }
            }
        }
        const bool raining = mobs.host_.rainingAt && mobs.host_.rainingAt(fl(m.x), fl(m.y), fl(m.z));
        if (m.hive && m.stayOut <= 0 && m.pollinate == 0 && !m.stung && (m.noNectar > 3600 || raining || in.night || m.nectar)) {
            const auto [hx, hy, hz] = *m.hive;
            if (++m.hiveTravel > 2400) {  // (BeeGoToHiveGoal: too long on the way, it looks for another)
                m.hive.reset();
                m.hiveTravel = 0;
                return;
            }
            flyAlong(hx, hy, hz, 0.03);
            if ((hx + 0.5 - m.x) * (hx + 0.5 - m.x) + (hy + 0.5 - m.y) * (hy + 0.5 - m.y) + (hz + 0.5 - m.z) * (hz + 0.5 - m.z) < 4.0) {
                if (inside(*m.hive) >= 3) {
                    m.hive.reset();
                } else {
                    m.inHive = 1;
                    m.hiveTravel = 0;
                    m.hiveStay = m.nectar ? 2400 : 600;
                    m.vx = m.vy = m.vz = 0.0;
                    if (mobs.host_.sound) mobs.host_.sound("block.beehive.enter", hx + 0.5, hy + 0.5, hz + 0.5, 1.0f, 1.0f, false);
                }
            }
            return;
        }
        if (!m.nectar && !raining) {
            if (m.flower && !beeTag(level.block((*m.flower)[0], (*m.flower)[1], (*m.flower)[2]), 1)) m.flower.reset(), m.pollinate = 0;
            if (!m.flower && --m.flowerSearch <= 0) {
                m.flowerSearch = 20 + mobs.randomInt(41);
                double best = 1.0e9;
                for (int dx = -5; dx <= 5; ++dx) {
                    for (int dz = -5; dz <= 5; ++dz) {
                        for (int dy = -5; dy <= 5; ++dy) {
                            const int x = fl(m.x) + dx, y = fl(m.y) + dy, z = fl(m.z) + dz;
                            const double d = dx * dx + dy * dy + dz * dz;
                            if (d < best && beeTag(level.block(x, y, z), 1)) best = d, m.flower = std::array<int, 3>{x, y, z};
                        }
                    }
                }
            }
            if (m.flower) {
                const auto [fx, fy, fz] = *m.flower;
                flyTo(fx + 0.5, fy + 0.6, fz + 0.5, 0.02);
                const double ex = fx + 0.5 - m.x, ey = fy + 0.6 - m.y, ez = fz + 0.5 - m.z;
                if (ex * ex + ey * ey + ez * ez < 1.0) {
                    m.vx *= 0.5, m.vy *= 0.5, m.vz *= 0.5;
                    if (mobs.randomInt(100) == 0 && mobs.host_.sound) mobs.host_.sound("entity.bee.pollinate", m.x, m.y, m.z, 1.0f, 1.0f, false);
                    if (++m.pollinate > 400) {
                        m.nectar = true;
                        m.noNectar = 0;
                        m.pollinate = 0;
                        m.savedFlower = m.flower;
                        m.flower.reset();
                        m.flowerSearch = 200;
                    }
                }
                return;
            }
            if (m.savedFlower && !beeTag(level.block((*m.savedFlower)[0], (*m.savedFlower)[1], (*m.savedFlower)[2]), 1)) m.savedFlower.reset();  // (ValidateFlowerGoal)
            if (m.savedFlower && m.noNectar > 600) {  // BeeGoToKnownFlowerGoal: none near, back to the one it knows
                const auto [sx, sy, sz] = *m.savedFlower;
                const double d2 = (sx + 0.5 - m.x) * (sx + 0.5 - m.x) + (sy + 0.5 - m.y) * (sy + 0.5 - m.y) + (sz + 0.5 - m.z) * (sz + 0.5 - m.z);
                if (d2 > 48.0 * 48.0 || ++m.flowerTravel > 2400) {
                    m.savedFlower.reset();
                    m.flowerTravel = 0;
                } else if (d2 > 4.0) {
                    flyAlong(sx, sy, sz, 0.02);
                    return;
                } else {
                    m.flowerTravel = 0;
                }
            }
        }
        if (m.nectar && m.cropsGrown < 10 && mobs.randomInt(30) == 0 && mobs.host_.setBlock) {
            for (int i = 1; i <= 2; ++i) {
                const int x = fl(m.x), y = fl(m.y) - i, z = fl(m.z);
                const Block b = level.block(x, y, z);
                if (!beeTag(b, 2)) continue;
                const std::string age(registry.get(b, "age"));
                if (age.empty()) continue;
                const Block next = registry.with(b, "age", std::to_string(std::atoi(age.c_str()) + 1));
                if (next == b) continue;
                mobs.host_.setBlock(x, y, z, next);
                ++m.cropsGrown;
                break;
            }
        }
        if (--m.flyTimer <= 0) {
            m.flyTimer = 40 + mobs.randomInt(80);
            const bool far = m.hive && std::abs((*m.hive)[0] - m.x) + std::abs((*m.hive)[2] - m.z) > 22.0;
            const double cx = far ? (*m.hive)[0] + 0.5 : m.x, cz = far ? (*m.hive)[2] + 0.5 : m.z;
            m.flyTargetX = cx + (mobs.random() - 0.5) * 16.0, m.flyTargetY = m.y + (mobs.random() - 0.5) * 6.0, m.flyTargetZ = cz + (mobs.random() - 0.5) * 16.0;
            if (!registry.state(level.block(fl(m.flyTargetX), fl(m.flyTargetY), fl(m.flyTargetZ))).has(kStateAir)) m.flyTargetX = m.x, m.flyTargetY = m.y, m.flyTargetZ = m.z;
        }
        flyTo(m.flyTargetX, m.flyTargetY, m.flyTargetZ, 0.015);
        const double s = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
        if (s > 0.25) m.vx *= 0.25 / s, m.vy *= 0.25 / s, m.vz *= 0.25 / s;
    }

    // A bat (Horizon's Bat, behaviour only): it hangs from a solid block above until a player comes within 4 or it is hurt, then flutters
    // to a spot 6 blocks off or less; one tick in a hundred under a block it hangs up again.
    // ponytail: the uniform spread of the spot (one draw), no sight check for the player, the vertical speed is damped by hand.
    void bat() {
        const int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
        const bool ceiling = mobBlocks(level.block(bx, by + 1, bz));
        if (m.resting && (m.hurtTime > 0 || !ceiling || distSq < 16.0)) m.resting = false;
        if (m.resting) {
            m.vx = m.vy = m.vz = 0.0;
            m.y = by + 1.0 - m.height;
            return;
        }
        const double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
        if (m.flyTimer == 0 || tx * tx + ty * ty + tz * tz < 4.0 || mobs.randomInt(30) == 0) {
            m.flyTimer = 1;
            m.flyTargetX = bx + 0.5 + (mobs.randomInt(13) - 6);
            m.flyTargetY = by + (mobs.randomInt(6) - 2) + 0.1;
            m.flyTargetZ = bz + 0.5 + (mobs.randomInt(13) - 6);
        }
        const auto sign = [](double v) { return v > 0.0 ? 1.0 : v < 0.0 ? -1.0 : 0.0; };
        const double dx2 = m.flyTargetX - m.x, dy2 = m.flyTargetY - m.y, dz2 = m.flyTargetZ - m.z;
        m.vx += (sign(dx2) * 0.5 - m.vx) * 0.1;
        m.vy += (sign(dy2) * 0.7 - m.vy) * 0.1;
        m.vz += (sign(dz2) * 0.5 - m.vz) * 0.1;
        m.vy *= 0.6;  // (Bat.tick: a flying bat loses 40% of its vertical speed a tick)
        turnBody(yawTo(m.vx, m.vz), 10.0f);
        m.target = 0;
        if (ceiling && mobs.randomInt(100) == 0) m.resting = true;
    }

    void flyer() {
        const bool ghast = std::string(sp().id) == "ghast";
        if (std::string_view(sp().id) == "happy_ghast" && m.growth >= 0) {  // HappyGhast.tick: a player on top (not riding it) keeps it still for 10 ticks more
            if (m.stillTimeout > 0 && m.age > 60) --m.stillTimeout;
            const double h = m.width / 2.0 + 1.0;
            if (in.playerPushable && std::abs(in.player[0] - m.x) <= h && std::abs(in.player[2] - m.z) <= h && in.player[1] >= m.y + m.height - 1.0e-5 &&
                in.player[1] <= m.y + m.height * 1.5)
                m.stillTimeout = 10;
            if (m.stillTimeout > 0) {
                m.vx = m.vy = m.vz = 0.0;
                return;
            }
        }
        const bool hunting = sp().kind != MobKind::Passive && (m.target != 0 || (in.playerTargetable && in.difficulty > 0 && distSq < static_cast<double>(sp().follow) * static_cast<double>(sp().follow) && canSeePlayer()));  // (a happy ghast hunts nothing)
        if (hunting && in.playerTargetable && in.difficulty > 0) m.target = 1;
        else m.target = 0;
        // Where it drifts: a point round the player (or round itself), changed now and then (a blaze hovers about three blocks above the player's head height).
        if (--m.flyTimer <= 0 || (m.flyTargetX - m.x) * (m.flyTargetX - m.x) + (m.flyTargetZ - m.z) * (m.flyTargetZ - m.z) < 4.0) {
            m.flyTimer = 60 + mobs.randomInt(60);
            const double cx = m.target != 0 ? in.player[0] : m.x, cy = m.target != 0 ? in.player[1] : m.y, cz = m.target != 0 ? in.player[2] : m.z;
            const double a = static_cast<double>(mobs.random()) * 2.0 * kPi, r = ghast ? 12.0 + static_cast<double>(mobs.random()) * 8.0 : 4.0 + static_cast<double>(mobs.random()) * 4.0;
            m.flyTargetX = cx + std::cos(a) * r;
            m.flyTargetZ = cz + std::sin(a) * r;
            m.flyTargetY = cy + (ghast ? 6.0 + static_cast<double>(mobs.random()) * 6.0 : sp().kind == MobKind::Passive ? (static_cast<double>(mobs.random()) - 0.5) * 4.0 : 1.0 + static_cast<double>(mobs.random()) * 3.0);
        }
        double tx = m.flyTargetX - m.x, ty = m.flyTargetY - m.y, tz = m.flyTargetZ - m.z;
        const double length = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
        const double accel = ghast ? 0.05 : sp().kind == MobKind::Passive ? 0.01 : 0.04;  // (the happy ghast drifts slowly: flying_speed 0.05)
        m.vx += tx / length * accel;
        m.vy += ty / length * accel * 0.7;
        m.vz += tz / length * accel;
        const double speed = std::sqrt(m.vx * m.vx + m.vy * m.vy + m.vz * m.vz);
        const double limit = ghast ? 0.25 : 0.2;
        if (speed > limit) {
            m.vx *= limit / speed;
            m.vy *= limit / speed;
            m.vz *= limit / speed;
        }
        if (m.target != 0) {
            turnBody(yawTo(dx, dz), 20.0f);
            lookAt(in.player[0], in.playerEyeY, in.player[2]);
        } else if (speed > 0.02) {
            turnBody(yawTo(m.vx, m.vz), 10.0f);
        }
        if (m.target == 0 || !canSeePlayer()) {
            m.shootCooldown = std::max(m.shootCooldown, ghast ? -40 : 0);
            return;
        }
        const double dist = std::sqrt(distSq);
        if (ghast) {  // a long look, then a fireball: it charges for a second, shoots, and rests two
            if (dist > 64.0) return;
            ++m.shootCooldown;
            if (m.shootCooldown == 10 && mobs.host_.sound) mobs.host_.sound("entity.ghast.warn", m.x, m.y, m.z, 10.0f, 1.0f, true);
            if (m.shootCooldown >= 20) {
                m.shootCooldown = -40;
                // GhastShootFireballGoal: spawned 4 blocks out along the ghast's look (its aim here: it looks at the player), half a block above
                // its middle, and aimed from there; it starts at 0.1 a block and speeds up like the others.
                const double ax = in.player[0] - m.x, az = in.player[2] - m.z, hl = std::max(1.0e-6, std::sqrt(ax * ax + az * az));
                const double sx = m.x + ax / hl * 4.0, sy = m.y + static_cast<double>(m.height) / 2.0 + 0.5, sz = m.z + az / hl * 4.0;
                const double vx = in.player[0] - sx, vy = in.player[1] + 1.0 - sy, vz = in.player[2] - sz;
                const double l = std::max(1.0e-6, std::sqrt(vx * vx + vy * vy + vz * vz));
                mobs.shoot(Projectile::Kind::LargeFireball, sx, sy, sz, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 6.0f, m.id);
                if (mobs.host_.sound) mobs.host_.sound("entity.ghast.shoot", m.x, m.y, m.z, 10.0f, 1.0f, true);
            }
        } else {  // blaze: volleys of three small fireballs, a few seconds apart
            if (dist > 40.0) return;
            if (m.attackCooldown > 0) --m.attackCooldown;
            if (m.burst == 0 && m.attackCooldown <= 0) {
                m.burst = 3;
                m.attackCooldown = 100;
                m.shootCooldown = 0;
            }
            if (m.burst > 0 && --m.shootCooldown <= 0) {
                m.shootCooldown = 6;
                --m.burst;
                const double vx = in.player[0] - m.x, vy = in.player[1] + 0.5 - (m.y + static_cast<double>(m.height) / 2.0), vz = in.player[2] - m.z;
                const double l = std::sqrt(vx * vx + vy * vy + vz * vz);
                mobs.shoot(Projectile::Kind::SmallFireball, m.x, m.y + static_cast<double>(m.height) * 0.6, m.z, vx / l * 0.1, vy / l * 0.1, vz / l * 0.1, 5.0f, m.id);  // (Blaze: normalized, 0.1 a block: the speed starts there)
                if (mobs.host_.sound) mobs.host_.sound("entity.blaze.shoot", m.x, m.y, m.z, 2.0f, (mobs.random() - mobs.random()) * 0.2f + 1.0f, true);
            }
        }
    }
};

// ---------------------------------------------------------------------------------------------------------------
// One tick of one mob

// BeehiveBlockEntity.tickOccupants / releaseOccupant: a bee in its hive comes out when its time is up (2400 ticks with nectar, 600
// without), not at night or in rain, or at once if the hive is gone. It comes out of the front, ages by the time inside, and with nectar
// fills the hive a level (two one time in 100, 5 at most); it stays out 400 ticks.
void Mobs::tickHived(Mob& m, const MobTick& in) {
    ++m.inHive;
    const Level& level = *in.level;
    const BlockRegistry& registry = blockRegistry();
    const auto [hx, hy, hz] = m.hive.value_or(std::array<int, 3>{fl(m.x), fl(m.y), fl(m.z)});
    const Block hive = level.block(hx, hy, hz);
    const std::string& name = registry.type(hive).name;
    const bool there = m.hive && (name == "beehive" || name == "bee_nest");
    if (there && randomInt(200) == 0 && host_.sound &&  // BeehiveBlockEntity.serverTick: a hive with bees in it hums (one bee speaks for all)
        std::none_of(mobs_.begin(), mobs_.end(), [&](const Mob& o) { return o.inHive > 0 && o.id < m.id && o.hive == m.hive; }))
        host_.sound("block.beehive.work", hx + 0.5, hy, hz + 0.5, 1.0f, 1.0f, false);
    if (there && m.hiveStay >= 0 && (m.inHive <= m.hiveStay || in.night || (host_.rainingAt && host_.rainingAt(hx, hy + 1, hz)))) return;
    const std::string_view facing = there ? registry.get(hive, "facing") : std::string_view("south");
    const int fx = facing == "east" ? 1 : facing == "west" ? -1 : 0, fz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
    const double out = 0.55 + m.width / 2.0;
    m.x = m.xo = hx + 0.5 + fx * out;
    m.y = m.yo = hy + 0.5 - m.height / 2.0;
    m.z = m.zo = hz + 0.5 + fz * out;
    if (m.growth < 0) m.growth = std::min(0, m.growth + m.inHive);
    if (there && m.nectar && host_.setBlock) {
        const int level0 = std::atoi(std::string(registry.get(hive, "honey_level")).c_str());
        if (level0 < 5) host_.setBlock(hx, hy, hz, registry.with(hive, "honey_level", std::to_string(std::min(5, level0 + (randomInt(100) == 0 ? 2 : 1)))));
    }
    if (!there) m.hive.reset();
    m.nectar = false;
    m.cropsGrown = 0;
    m.noNectar = 0;
    m.inHive = 0;
    m.stayOut = 400;
    if (host_.sound) host_.sound("block.beehive.exit", hx + 0.5, hy + 0.5, hz + 0.5, 1.0f, 1.0f, false);
}

int Mobs::takeBees(int x, int y, int z) {
    return remove([&](const Mob& m) { return !m.dead() && m.inHive > 0 && m.hive == std::array<int, 3>{x, y, z}; });
}

void Mobs::putBees(int x, int y, int z, int count) {
    for (int i = 0; i < count; ++i) {
        if (Mob* b = spawn("bee", x + 0.5, y, z + 0.5)) {
            b->hive = std::array<int, 3>{x, y, z};
            b->inHive = 1;
            b->hiveStay = 600;  // (min_ticks_in_hive of a bee without nectar)
        }
    }
}

void Mobs::angerBees(int x, int y, int z, bool released, bool angry) {
    for (Mob& m : mobs_) {
        if (m.dead() || std::string_view(m.species->id) != "bee") continue;
        if (m.inHive > 0 && m.hive == std::array<int, 3>{x, y, z}) {
            if (!released) continue;
            m.hiveStay = -1;  // (BeeReleaseStatus.EMERGENCY: out next tick, night or not)
            if (angry) m.angry = 400 + randomInt(380);
            continue;
        }
        if (angry && m.inHive == 0 && std::abs(m.x - x) <= 8.0 && std::abs(m.y - y) <= 6.0 && std::abs(m.z - z) <= 8.0) m.angry = 400 + randomInt(380);
    }
}

// BeehiveDecorator: a bee nest made with the world holds 2 or 3 bees, a while into their stay.
void Mobs::populateNests(int cx, int cz, const Level& level) {
    const auto chunk = level.chunk({cx, cz});
    if (!chunk) return;
    const BlockRegistry& registry = blockRegistry();
    const auto nest = [&](Block b) { return registry.type(b).name == "bee_nest"; };
    for (int s = 0; s < kSectionCount; ++s) {
        const SectionPtr& section = chunk->sections[static_cast<std::size_t>(s)];
        if (!section || section->packing == Packing::Wide) continue;
        if (section->isUniform() ? !nest(section->uniform) : std::none_of(section->palette.begin(), section->palette.end(), nest)) continue;
        for (int i = 0; i < kSectionVolume; ++i) {
            if (!nest(section->atIndex(i))) continue;
            const int x = cx * 16 + (i & 15), y = kMinY + s * 16 + (i >> 8), z = cz * 16 + ((i >> 4) & 15);
            for (int n = 2 + randomInt(2); n > 0; --n) {
                if (Mob* b = spawn("bee", x + 0.5, y, z + 0.5)) {
                    b->hive = std::array<int, 3>{x, y, z};
                    b->inHive = 1 + randomInt(599);
                    b->hiveStay = 600;
                }
            }
        }
    }
}

bool Mobs::imitateNearby(const Mob& m) {
    if (randomInt(2) != 0) return false;
    std::vector<const Mob*> loud;
    for (const Mob& o : mobs_) {
        if (!o.dead() && o.species->kind == MobKind::Hostile && parrotImitates(o.species->id) && std::abs(o.x - m.x) <= 20.0 && std::abs(o.y - m.y) <= 20.0 && std::abs(o.z - m.z) <= 20.0)
            loud.push_back(&o);
    }
    if (loud.empty()) return false;
    if (host_.sound) host_.sound("entity.parrot.imitate." + std::string(loud[static_cast<std::size_t>(randomInt(static_cast<int>(loud.size())))]->species->id), m.x, m.y, m.z, 0.7f, (random() - random()) * 0.2f + 1.0f, false);
    return true;
}

void Mobs::tickMob(Mob& m, const MobTick& in) {
    if (m.inHive > 0) return tickHived(m, in);
    if (m.shoulder != 0) {  // on the player's shoulder: it goes where they go (drawn by the session), chirps now and then, and gets off after 20 ticks at least
        const double side = m.shoulder == 1 ? 0.375 : -0.375, yaw = static_cast<double>(in.playerYaw) * 3.14159265358979 / 180.0;
        m.xo = m.x = in.player[0] + std::cos(yaw) * side;
        m.yo = m.y = in.player[1] + (in.playerSneaking ? 1.21875 : 1.40625);
        m.zo = m.z = in.player[2] + std::sin(yaw) * side;
        m.yawo = m.yaw = in.playerYaw;
        ++m.age;
        if (randomInt(200) == 0 && !imitateNearby(m) && host_.sound) {  // (ServerPlayer.playShoulderEntityAmbientSound)
            static constexpr const char* kSome[] = {"blaze", "creeper", "drowned", "ghast", "husk", "phantom", "pillager", "skeleton", "spider", "witch", "zombie", "vindicator"};
            host_.sound(in.difficulty > 0 && randomInt(1000) == 0 ? "entity.parrot.imitate." + std::string(kSome[randomInt(static_cast<int>(std::size(kSome)))]) : std::string("entity.parrot.ambient"), m.x, m.y, m.z, 1.0f,
                        (random() - random()) * 0.2f + 1.0f, false);
        }
        if (++m.shoulderTicks > 20 && in.shoulderDrop) {  // (ServerPlayer.removeEntitiesOnShoulder: put back at the player's feet, a new entity)
            m.shoulder = m.shoulderWait = 0;
            m.xo = m.x = in.player[0], m.yo = m.y = in.player[1], m.zo = m.z = in.player[2];
            m.vx = m.vy = m.vz = 0.0;
            m.sitting = false;
        }
        return;
    }
    const Level& level = *in.level;
    m.xo = m.x;
    m.yo = m.y;
    m.zo = m.z;
    m.yawo = m.yaw;
    m.bodyYawO = std::isnan(m.bodyYaw) ? m.yaw : m.bodyYaw;
    m.bodyYaw = m.yaw;  // (carts, boats and the rest that stop early face where they go; a living mob eases below)
    ++m.age;
    m.fitSize();
    if (m.despawnDelay > 0 && --m.despawnDelay == 0) {  // WanderingTrader.maybeDespawn: it leaves
        m.health = 0.0f;
        m.deathTime = 100;
        return;
    }
    if (m.hurtTime > 0) --m.hurtTime;
    if (m.armSwing > 0) --m.armSwing;
    if (m.mirror) tickMirror(m);
    if (m.invulnerable > 0) --m.invulnerable;
    if (m.noAi) {  // (NoAI: no goals and no travel: it stays where it is, not even falling; its wings and tentacles go on)
        m.vx = m.vy = m.vz = 0.0;
        MobMotionInput looks;
        looks.onGround = m.onGround, looks.inWater = m.inWater;
        m.motion.tick(m.species->id, looks);
        return;
    }
    // AbstractHorse.aiStep / tick: a rear lasts 20 ticks; up fast (0.4 of the way and 0.05 more a tick), down by 0.6 of (0.8 a^3 - a) and 0.05
    if (m.standCounter > 0 && ++m.standCounter > 20) m.standCounter = 0;
    if (m.dashCooldown > 0 && --m.dashCooldown == 0 && host_.sound && (camelKind(m.species->id) || nautilusKind(m.species->id)))
        host_.sound("entity." + std::string(m.species->id) + ".dash_ready", m.x, m.y, m.z, 1.0f, 1.0f, false);
    m.standAnimO = m.standAnim;
    if (m.standCounter > 0) m.standAnim = std::min(1.0f, m.standAnim + (1.0f - m.standAnim) * 0.4f + 0.05f);
    else if (m.standAnim > 0.0f) m.standAnim = std::max(0.0f, m.standAnim + (0.8f * m.standAnim * m.standAnim * m.standAnim - m.standAnim) * 0.6f - 0.05f);
    if (m.standCounter > 0) m.vx *= 0.5, m.vz *= 0.5;  // (standing on its hind legs it does not go anywhere)
    // AgeableMob.aiStep: a baby grows up (its size with it), a parent's wait runs out; love runs out
    if (m.lockTicks > 0 && m.lockTicks-- % 2 == 0 && host_.mobParticles) host_.mobParticles(m.ageLocked ? "pause_mob_growth" : "reset_mob_growth", m, 1);
    if (std::string_view(m.species->id) == "tadpole" && m.growth <= 1 && !m.ageLocked && !m.dead()) {  // Tadpole.ageUp: a frog of its biome's kind takes its place
        m.health = 0.0f;
        m.deathTime = 100;
        pending_.push_back({"frog", m.x, m.y, m.z, 0, [this](Mob& f) {
                                if (host_.pickVariant) f.variant = host_.pickVariant("frog", fl(f.x), fl(f.y), fl(f.z));
                            }});
        return;
    }
    if (m.ageLocked) {
        // (AgeableMob.canAgeUp)
    } else if (m.growth < 0 && ++m.growth == 0) {
        if (std::string_view(m.species->id) == "sulfur_cube") {  // (SulfurCube.ageBoundaryReached: grown, size 2)
            setSlimeSize(m, 2);
        } else {
            m.fitSize();
            if (std::string_view(m.species->id) == "turtle" && host_.dropItem) {  // (Turtle.ageBoundaryReached)
                if (const auto scute = itemRegistry().find("turtle_scute")) host_.dropItem(ItemStack(*scute, 1), m.x, m.y, m.z);
            }
        }
    } else if (m.growth > 0) {
        --m.growth;
    }
    if (m.inLove > 0 && --m.inLove % 10 == 0 && host_.mobParticles) host_.mobParticles("heart", m, 1);  // (Animal.aiStep)
    if (m.age % 24000 == 0) gossipDecay(m.gossip);  // (Villager.maybeDecayGossip: once a day)
    if (m.weakness > 0) --m.weakness;
    if (std::any_of(m.gearComponents.begin(), m.gearComponents.end(), [](const Mob::GearParts& p) { return p.second.find("attribute_modifiers") != std::string::npos; })) {
        m.gearSpeed = static_cast<float>(std::max(0.0, wornValue(m, Attribute::MovementSpeed, m.species->speed) / std::max(0.01, static_cast<double>(m.species->speed))));
        m.gearHealth = 0.0f;
        const float top = m.topHealth();
        m.gearHealth = static_cast<float>(wornValue(m, Attribute::MaxHealth, top)) - top;
        m.health = std::min(m.health, std::max(maxHealthOf(m), m.topHealth()));
    } else if (m.gearSpeed != 1.0f || m.gearHealth != 0.0f) {
        m.gearSpeed = 1.0f, m.gearHealth = 0.0f;
        m.health = std::min(m.health, std::max(maxHealthOf(m), m.topHealth()));
    }
    // Piglin / PiglinBrute / Hoglin: 300 ticks where piglins are not safe (the Overworld, the End) and it turns into a zombified piglin or a
    // zoglin (convertTo keeps its gear; nausea 10 s on the new one), with the converted sound.
    if (const std::string_view zid = m.species->id; !m.dead() && in.zombify && (zid == "piglin" || zid == "piglin_brute" || zid == "hoglin")) {
        if (++m.zombify > 300) {
            const bool hog = zid == "hoglin";
            if (host_.sound) host_.sound(hog ? "entity.hoglin.converted_to_zombified" : "entity.piglin.converted_to_zombified", m.x, m.y, m.z, 1.0f, 1.0f, true);
            m.species = mobSpecies(hog ? "zoglin" : "zombified_piglin");
            m.health = m.species->health;
            if (m.admire > 0 && host_.dropItem) host_.dropItem(gearStack(m, 5), m.x, m.y + 0.5, m.z);  // (PiglinAi.cancelAdmiring)
            if (m.admire > 0) setGear(m, 5, {});
            m.admire = m.zombify = 0;
            m.target = m.targetMob = m.angry = 0;
            m.path.clear();
            (void)m.effects.add(StatusEffect{"nausea", 0, 200, true});
        }
    } else if (m.zombify > 0) {
        m.zombify = 0;
    }
    // CopperGolem.updateWeathering: a stage every 504000 to 552000 ticks, waxed never; an oxidized one standing in air turns into a statue
    // (0.0058 a tick), facing as it did, in one of four poses, and drops what it carried. ponytail: the ticks count only while it is
    // loaded (the game's go by the world's time), and the statue does not keep the golem's name.
    if (std::string_view(m.species->id) == "copper_golem" && !m.dead() && m.weatherTicks != -2) {
        const long long gone = m.weatherSeen > 0 && in.gameTime > m.weatherSeen ? in.gameTime - m.weatherSeen : 1;  // (by the world's clock: a golem left alone has weathered)
        m.weatherSeen = in.gameTime;
        const auto draw = [&] { return 504000 + randomInt(48001); };
        if (m.weather >= 3) {
            const int x = fl(m.x), y = fl(m.y), z = fl(m.z);
            const BlockRegistry& reg = blockRegistry();
            if (host_.setBlock && reg.isAir(in.level->block(x, y, z)) && random() <= 0.0058f) {
                if (const auto statue = reg.find("oxidized_copper_golem_statue")) {
                    static constexpr const char* kPoses[4] = {"standing", "sitting", "running", "star"};
                    static constexpr const char* kFacings[4] = {"south", "west", "north", "east"};  // (Direction.fromYRot)
                    const int pose = randomInt(4);
                    Block b = reg.with(*statue, "copper_golem_pose", kPoses[pose]);
                    b = reg.with(b, "facing", kFacings[static_cast<int>(std::floor(static_cast<double>(m.yaw) / 90.0 + 0.5)) & 3]);
                    host_.setBlock(x, y, z, b);
                    if (host_.sound) host_.sound("entity.copper_golem_become_statue", m.x, m.y, m.z, 1.0f, 1.0f, false);
                    if (!m.carried.isEmpty() && host_.dropItem) host_.dropItem(m.carried, m.x, m.y, m.z);
                    if (m.leash != 0 && host_.dropItem) {
                        if (const auto lead = itemRegistry().find("lead")) host_.dropItem(ItemStack(*lead, 1), m.x, m.y + 0.5, m.z);
                    }
                    if (m.poppy && host_.dropItem) {
                        if (const auto poppy = itemRegistry().find("poppy")) host_.dropItem(ItemStack(*poppy, 1), m.x, m.y + 0.5, m.z);
                    }
                    if (!m.customName.empty() && host_.nameBlock) host_.nameBlock(x, y, z, m.customName);
                    m.carried = ItemStack();
                    m.leash = 0;
                    m.health = 0.0f;
                    m.deathTime = 100;  // (gone at once, with no loot: it is the statue now)
                    return;
                }
            }
        } else if (m.weatherTicks < 0) {
            m.weatherTicks = draw();
        } else if (m.weatherTicks -= static_cast<int>(std::min(gone, 100000000LL)); m.weatherTicks <= 0) {
            m.weatherTicks = ++m.weather >= 3 ? 0 : std::max(1, m.weatherTicks + draw());
        }
    }
    if (m.conversion > 0 && !m.dead()) {  // ZombieVillager.tick: the cure; one tick in a hundred the iron bars and beds within 4 (14 at most) hurry it, 30 % each
        int amount = 1;
        if (random() < 0.01f) {
            int special = 0;
            const BlockRegistry& reg = blockRegistry();
            for (int x = fl(m.x) - 4; x < fl(m.x) + 4 && special < 14; ++x) {
                for (int y = fl(m.y) - 4; y < fl(m.y) + 4 && special < 14; ++y) {
                    for (int z = fl(m.z) - 4; z < fl(m.z) + 4 && special < 14; ++z) {
                        const std::string& name = reg.type(in.level->block(x, y, z)).name;
                        if (name != "iron_bars" && !name.ends_with("_bed")) continue;
                        if (random() < 0.3f) ++amount;
                        ++special;
                    }
                }
            }
        }
        m.conversion -= amount;
        if (m.conversion <= 0) {  // ZombieVillager.finishConversion: a villager with its data; the player who cured it is liked (ZOMBIE_VILLAGER_CURED)
            m.conversion = -1;
            m.species = mobSpecies("villager");
            m.health = m.species->health;
            m.armor = {};
            m.mainHand.clear();
            m.burn = m.target = m.targetMob = m.angry = 0;
            m.persistent = true;
            gossipAdd(m.gossip, kGossipMajorPositive, 20);
            gossipAdd(m.gossip, kGossipMinorPositive, 25);
            const float pitch = (random() - random()) * 0.2f + 1.0f;  // (two draws: not in one expression)
            if (host_.sound) host_.sound("entity.zombie_villager.converted", m.x, m.y, m.z, 2.0f, pitch, true);
            tell("cured_zombie_villager", m);
        }
    }
    const MobSpecies& sp = *m.species;
    const bool flies = (sp.traits & kMobFlies) != 0 || std::string_view(sp.id) == "shulker";  // (a shulker clings where it is: no gravity)
    if ((sp.traits & kMobCrystal) != 0) return;  // (an end crystal hangs where it is until something hurts it)
    if ((sp.traits & kMobStand) != 0) {  // ArmorStand.tick: fire in its cell lights it, and it breaks when that burns out; otherwise it falls like a body (ArmorStand.travel) and lands on what is under it
        if (m.dead()) return;
        const std::string& cell = blockRegistry().type(level.block(fl(m.x), fl(m.y), fl(m.z))).name;
        if ((cell == "fire" || cell == "soul_fire") && m.standBurn == 0) m.standBurn = 100;  // lit for five seconds (igniteForSeconds(5))
        if (m.standBurn > 0 && --m.standBurn == 0) {  // ponytail: it goes on burning after the fire is out, and a blow cannot put it out
            m.standHitAge = m.age;
            (void)hitStand(m.id, false, false);  // (a burnt-out stand drops its gear and hands, not itself: ArmorStand.brokenByAnything)
            return;
        }
        const double slide = (m.onGround ? static_cast<double>(blockRegistry().state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction()) : 1.0) * 0.91;
        moveBody(level, m, m.vx, m.vy, m.vz, false, inWayOf(m, m.vx, m.vy, m.vz));  // (it goes sideways only when a cart pushes it)
        m.vx *= slide, m.vz *= slide;
        m.vy = (m.vy - 0.08) * 0.98;
        for (double* v : {&m.vx, &m.vz}) {
            if (std::abs(*v) < 0.003) *v = 0.0;
        }
        return;
    }
    if ((sp.traits & kMobFangs) != 0) return tickFangs(m);
    if ((sp.traits & kMobCushion) != 0) {  // BlockAttachedEntity.tick: every 100 ticks it looks whether it burns or has lost what it lay on
        const StateInfo& in_ = blockRegistry().state(level.block(fl(m.x), fl(m.y), fl(m.z)));
        const std::string& name = blockRegistry().type(in_.block).name;
        if (!m.dead() && m.age % 100 == 0 && (in_.has(kStateLava) || name == "fire" || name == "soul_fire" || !cushionFits(level, fl(m.x), m.y, fl(m.z), false))) die(m);
        if (m.dead()) m.deathTime = 100;
        return;
    }
    if ((sp.traits & kMobCart) != 0) {
        tickCart(m, in);
        return;
    }
    if ((sp.traits & kMobBoat) != 0) {  // (one ridden by the player paddles by the rider's keys)
        if (m.dead()) {
            m.deathTime = 100;
            return;
        }
        if (!m.boat) {
            m.boat.emplace();
            m.boat->x = m.x, m.boat->y = m.y, m.boat->z = m.z, m.boat->yaw = m.yaw;
            m.boat->vx = m.vx, m.boat->vy = m.vy, m.boat->vz = m.vz;
        }
        BoatInput keys;
        if (in.mount == m.id) keys.up = in.mountForward > 0.0f, keys.down = in.mountForward < 0.0f, keys.left = in.mountStrafe > 0.0f, keys.right = in.mountStrafe < 0.0f;
        m.boat->playerRides = in.mount == m.id;
        m.boat->tick(*in.level, keys, inWayOf(m, 0.0, 0.0, 0.0));
        if (m.boat->overColumn && m.boat->status() != BoatStatus::UnderWater && m.boat->status() != BoatStatus::UnderFlowingWater && random() < 0.01f && host_.sound)
            host_.sound("entity.boat.splash", m.x, m.y, m.z, 1.0f, 0.8f + 0.4f * random(), false);
        if (m.boat->sunk && m.passenger != 0) {  // (ejectPassengers)
            if (Mob* rider = find(m.passenger)) rider->vehicle = 0;
            m.passenger = 0;
        }
        for (std::size_t i = 0; i < 2; ++i) {  // AbstractBoat.tick: the oars, with their sound at the top of each stroke
            int& row = m.boat->strokes[i];
            row = (i == 0 ? m.boat->paddleLeft : m.boat->paddleRight) ? row + 1 : 0;
            const BoatStatus on = m.boat->status();
            if (row % 16 == 2 && on != BoatStatus::InAir && host_.sound)
                host_.sound(on == BoatStatus::OnLand ? "entity.boat.paddle_land" : "entity.boat.paddle_water", m.boat->x, m.boat->y, m.boat->z, 1.0f, 0.8f + 0.4f * random(), false);
        }
        m.xo = m.x, m.yo = m.y, m.zo = m.z;
        m.x = m.boat->x, m.y = m.boat->y, m.z = m.boat->z, m.yaw = m.boat->yaw;
        m.onGround = m.boat->onGround;
        if (host_.villagerFarm) {  // LilyPadBlock.entityInside: a boat breaks the lily pads it runs over
            const Aabb hull = m.box();
            for (int x = fl(hull.minX); x <= fl(hull.maxX); ++x) {
                for (int z = fl(hull.minZ); z <= fl(hull.maxZ); ++z) {
                    for (int y = fl(hull.minY); y <= fl(hull.maxY); ++y) {
                        if (blockRegistry().type(in.level->block(x, y, z)).name == "lily_pad") host_.villagerFarm(x, y, z, nullptr);
                    }
                }
            }
        }
        return;
    }

    if ((sp.traits & kMobDragon) != 0) {  // (the neck and the tail bend after the flight curve: where it has been, each tick)
        std::array<float, 2>& s = m.hist[m.age & 31];
        s[0] = static_cast<float>(m.y);  // (height and yaw: DragonFlightHistory.Sample)
        s[1] = static_cast<float>(m.yaw);
    }
    for (double* v : {&m.vx, &m.vy, &m.vz}) {  // LivingEntity.aiStep: a crawl is a stop
        if (std::abs(*v) < 0.003) *v = 0.0;
    }
    if (!m.dead()) tickEffects(m);
    if (m.dead()) {  // the fall to its side: it lies there for a second, then it is gone
        ++m.deathTime;
        m.moveSpeed = 0.0f;
        if ((sp.traits & kMobDragon) != 0) tickDragonDying(m);
    } else {
        MobBrain brain(*this, m, in);
        m.moveSpeed = 0.0f;
        m.moveAngle = 0.0f;
        m.wantsJump = false;
        m.controlled = false;
        if (in.mount == m.id) tickRidden(m, in);
        else if (m.celebrating > 0) {  // Raider.RaiderCelebration: the raid won, it stands, jumps now and then and cheers (one time in 100 a tick)
            --m.celebrating;
            m.target = 0;
            if (randomInt(100) == 0) {
                m.wantsJump = true;
                if (host_.sound) host_.sound("entity." + std::string(sp.id) + ".celebrate", m.x, m.y, m.z, 1.0f, 1.0f, true);
            }
        } else if (m.tamed && std::string_view(sp.id) != "parrot" && !nautilusKind(sp.id)) brain.pet();
        else if (const Mob* rider = m.passenger != 0 ? find(m.passenger) : nullptr; rider != nullptr && (sp.kind == MobKind::Passive || camelKind(sp.id)) && rider->species->kind == MobKind::Hostile && !nautilusKind(sp.id)) {
            if (m.camelSits) camelPose(m, false);
            brain.hostile();  // (a chicken jockey: the zombie steers its chicken at the player)
        }
        else if (std::string_view(sp.id) == "iron_golem") brain.ironGolem();
        else if (std::string_view(sp.id) == "snow_golem") brain.snowGolem();
        else if (std::string_view(sp.id) == "allay") brain.allay();  // (passive, but its own brain: before the passive one)
        else if (std::string_view(sp.id) == "villager") brain.villager();
        else if (std::string_view(sp.id) == "wandering_trader") brain.traderDrinks(), brain.passive();
        else if ((sp.traits & kMobSlime) != 0) brain.slime();
        else if (sp.kind == MobKind::Passive && (sp.traits & kMobSwims) != 0) brain.swimmer();
        else if (std::string_view(sp.id) == "parrot") brain.parrot();
        else if (std::string_view(sp.id) == "bee") brain.bee();
        else if (std::string_view(sp.id) == "bat") brain.bat();
        else if (sp.kind == MobKind::Passive && flies) brain.flyer();  // (the happy ghast)
        else if (std::string_view(sp.id) == "copper_golem") brain.copperGolem();
        else if (sp.kind == MobKind::Passive) brain.passive();
        else if (std::string_view(sp.id) == "camel_husk") brain.passive();  // (no fighter: it only carries those who are)
        else if ((sp.traits & kMobDragon) != 0) brain.dragon();
        else if (std::string_view(sp.id) == "phantom") brain.phantom();
        else if (std::string_view(sp.id) == "wither") brain.wither();
        else if (std::string_view(sp.id) == "warden") brain.warden();
        else if (std::string_view(sp.id) == "breeze") brain.breeze();
        else if (std::string_view(sp.id) == "creaking") brain.creaking();
        else if ((sp.traits & kMobSwims) != 0) brain.guardian();
        else if (std::string_view(sp.id) == "vex") brain.vex();
        else if (std::string_view(sp.id) == "evoker") brain.evoker();
        else if (std::string_view(sp.id) == "shulker") brain.shulker();
        else if (flies) brain.flyer();
        else {
            if (std::string_view(sp.id) == "enderman") brain.endermanBlock();
            const bool busy = std::string_view(sp.id) == "witch" ? brain.witchDrinks() : std::string_view(sp.id) == "ravager" && brain.ravager();
            if (!busy) brain.hostile();
        }
        // Creeper: the fuse swells or calms; at 30 it goes off.
        if ((sp.traits & kMobCreeper) != 0) {
            if (m.ignited && m.fuseDir < 0) {  // (lit by hand: it goes off whatever it thinks)
                m.fuseDir = 1;
                if (m.fuse == 0 && host_.sound) host_.sound("entity.creeper.primed", m.x, m.y, m.z, 1.0f, 0.5f, true);
            }
            m.fuse = std::clamp(m.fuse + m.fuseDir, 0, 30);
            if (m.fuse >= 30) {
                const float power = m.charged ? 6.0f : 3.0f;  // (a charged creeper's blast is twice as big)
                const double ex = m.x, ey = m.y + static_cast<double>(m.height) / 2.0, ez = m.z;
                m.health = 0.0f;
                m.deathTime = 100;  // (gone at once)
                chargedBlast_ = m.charged;
                if (host_.explode) host_.explode(ex, ey, ez, power, in.mobGriefing, false);
                chargedBlast_ = false;  // (the blast hurts the player and the mobs near)
                return;
            }
        }
    }

    // Rabbit: it gets about by hops only (Rabbit.RabbitMoveControl, customServerAiStep, getJumpPower and jumpFromGround): 10 ticks still on the ground
    // between two (1 when it flees), 0.3 up (0.5 onto a block, 0.2 strolling), and a push of 0.1 forward.
    const float pace = m.moveSpeed;
    if (std::string_view(sp.id) == "rabbit" && !m.dead() && !m.inWater && m.onGround) {
        m.moveSpeed = 0.0f;
        if (m.jumpDelay > 0) {
            --m.jumpDelay;
        } else if (pace > 0.0f) {
            const bool up = m.wantsJump || m.horizontalCollision || (m.pathIndex < m.path.size() && m.path[m.pathIndex][1] > m.y + 0.5);
            const double yawRad = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
            m.vy = up ? 0.5 : pace <= 0.6f ? 0.2 : 0.3;
            m.vx -= std::sin(yawRad) * 0.1;
            m.vz += std::cos(yawRad) * 0.1;
            m.jumpDelay = pace < 2.2f ? 10 : 1;
            m.moveSpeed = pace;
            m.motion.play(MobClip::Hop, 15);
        }
        m.wantsJump = false;
    }

    // Leashable.tickLeash: past 12 blocks the lead snaps and drops (and a knot whose fence is gone lets go); past 6 it is a damped spring
    // between the mob's point (half its height, half its width in front) and the holder's (half its height): the stretch over 6 pulls it
    // (0.8 across, 0.2 up and down, cut to 0.3 when it already moves that way) with 0.11 of their difference in speed, and turns it by the
    // pull's torque (dying away by friction); within 6 it walks to two blocks from the holder (PathfinderMob.closeRangeLeashBehaviour).
    if (m.leash == 3 && (m.leashHolder == 0 || find(m.leashHolder) == nullptr || find(m.leashHolder)->dead())) {  // (the holder is gone: the lead drops)
        m.leash = 0;
        m.leashHolder = 0;
        if (host_.dropItem) {
            if (const auto lead = itemRegistry().find("lead")) host_.dropItem(ItemStack(*lead, 1), m.x, m.y + 0.5, m.z);
        }
    }
    if (m.leash != 0 && !m.dead()) {
        const bool knot = m.leash == 2;
        const Mob* holder = m.leash == 3 ? find(m.leashHolder) : nullptr;
        const double hx = knot ? m.knot[0] + 0.5 : holder ? holder->x : in.player[0], hy = knot ? m.knot[1] + 0.5 : holder ? holder->y + holder->height * 0.5 : in.player[1],
                     hz = knot ? m.knot[2] + 0.5 : holder ? holder->z : in.player[2];
        const bool fenceGone = knot && !blockRegistry().type(level.block(m.knot[0], m.knot[1], m.knot[2])).name.ends_with("_fence");
        const double ddx = hx - m.x, ddy = hy - m.y, ddz = hz - m.z;
        const double d = std::sqrt(ddx * ddx + ddy * ddy + ddz * ddz);
        if (d > 12.0 || fenceGone) {
            m.leash = 0;
            if (host_.dropItem) {
                if (const auto lead = itemRegistry().find("lead")) host_.dropItem(ItemStack(*lead, 1), m.x, m.y + 0.5, m.z);
            }
            if (host_.sound) host_.sound("item.lead.break", m.x, m.y, m.z, 1.0f, 1.0f, false);
        } else {
            const double yr = static_cast<double>(m.yaw) / 57.29577951308232;
            const double lx = -std::sin(yr) * 0.5 * m.width, lz = std::cos(yr) * 0.5 * m.width;  // (the lever: forward of its middle)
            const double ox = m.x + lx, oy = m.y + 0.5 * m.height, oz = m.z + lz;
            const double holderHeight = knot ? 0.0 : holder ? static_cast<double>(holder->height) : static_cast<double>(in.playerHeight);
            const double px = hx, py = (knot ? hy : holder ? holder->y : in.player[1]) + 0.5 * holderHeight, pz = hz;
            const double ex = px - ox, ey = py - oy, ez = pz - oz, len = std::sqrt(ex * ex + ey * ey + ez * ez);
            if (len > 6.0) {
                const double pull = len - 6.0;
                double fx = ex / len * pull, fy = ey / len * pull, fz = ez / len * pull;
                const double torque = lz * fx - lx * fz;
                if (m.vx * fx + m.vy * fy + m.vz * fz >= 0.0) fx *= 0.3, fy *= 0.3, fz *= 0.3;
                const std::array<double, 3> hv = knot ? std::array<double, 3>{} : holder ? std::array<double, 3>{holder->vx, holder->vy, holder->vz} : in.playerVelocity;
                m.vx += fx * 0.8 + (hv[0] - m.vx) * 0.11;
                m.vy += fy * 0.2 + (hv[1] - m.vy) * 0.11;
                m.vz += fz * 0.8 + (hv[2] - m.vz) * 0.11;
                m.leashSpin += 10.0 * torque;
                m.path.clear();
            } else if (d > 2.0 && m.panic <= 0 && (sp.traits & (kMobCart | kMobBoat | kMobCushion)) == 0) {  // (walks to two blocks from the holder)
                const float pace = isLlama(sp.id) ? 2.0f : 1.0f;
                m.moveSpeed = std::max(m.moveSpeed, pace);
                m.yaw = static_cast<float>(std::atan2(-ddx, ddz) * 57.29577951308232);
                if (m.horizontalCollision && m.onGround) m.wantsJump = true;
            }
            m.yaw = static_cast<float>(static_cast<double>(m.yaw) - m.leashSpin);
            m.leashSpin *= m.onGround ? 0.6 * 0.91 : m.inWater ? 0.8 : 0.91;
        }
    }

    // ---- the world's effects ----
    const BlockRegistry& registry = blockRegistry();
    const Block atFeet = level.block(fl(m.x), fl(m.y + 0.1), fl(m.z));
    const Block atBody = level.block(fl(m.x), fl(m.y + static_cast<double>(m.height) * 0.5), fl(m.z));
    const bool wasInWater = m.inWater;
    m.inWater = registry.state(atFeet).has(kStateWater);
    m.climbing = ((sp.traits & kMobClimbs) != 0 && m.horizontalCollision) || climbable(level, atFeet, fl(m.x), fl(m.y + 0.1), fl(m.z));  // (Spider.isClimbing: it met a wall on its last move)
    if (listened_ && host_.vibration && !m.dead() && m.age > 1 && m.inWater && !wasInWater) host_.vibration(m.x, m.y, m.z, 2);  // (GameEvent.SPLASH)
    m.inLava = registry.state(atFeet).has(kStateLava) || registry.state(atBody).has(kStateLava);

    if (!m.dead()) {
        const bool fireImmune = (sp.traits & kMobFireImmune) != 0 || m.effects.level("fire_resistance") >= 0;
        if (m.inLava && !fireImmune) {
            if (m.age % 10 == 0) hurt(m.id, 4.0f, m.x, m.z, 0.0f, false);
            m.burn = 300;
        }
        // Entity.isInWaterOrRain: in water, or rain on its feet or its head.
        const auto wetByRain = [&] { return host_.rainingAt && (host_.rainingAt(fl(m.x), fl(m.y), fl(m.z)) || host_.rainingAt(fl(m.x), fl(m.y + static_cast<double>(m.height)), fl(m.z))); };
        if (m.burn > 0) {  // (Entity.baseTick: the hit is counted before the timer goes down, so a fresh 160 hits at once; it goes through the normal hurt guard)
            if (m.burn % 20 == 0 && !fireImmune) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
            --m.burn;
        }
        if (m.inWater || wetByRain()) m.burn = 0;  // (Entity.baseTick: a wet mob is put out after the hit and the timer step)
        if ((sp.traits & kMobBurnsInDaylight) != 0 && in.daylightBurns && isDay(in.dayTime) && !m.inWater && host_.light && !wetByRain()) {
            int sky = 0, block = 0;
            host_.light(fl(m.x), fl(m.eyeY()), fl(m.z), sky, block);
            // Mob.isSunBurnTick: the brightness must be over 0.5, and then a roll of about 4 % a tick at noon. (ponytail: sky 15 stands for canSeeSky; glass and leaves differ)
            const float f = std::max(static_cast<float>(block), static_cast<float>(sky) - in.darkSteps) / 15.0f;
            const float brightness = f / (4.0f - 3.0f * f);
            if (sky >= 15 && brightness > 0.5f && random() * 30.0f < (brightness - 0.4f) * 2.0f) {  // (sunlight on its head: Zombie.isSunBurnTick)
                if (m.armor[0].empty()) {
                    m.burn = std::max(m.burn, 160);
                } else if (ItemStack hat = gearStack(m, 0); hat.maxDamage() > 0) {  // (what it wears there takes it, and wears out)
                    hat.damage += randomInt(2);
                    if (hat.damage >= hat.maxDamage()) {
                        hat = ItemStack();
                        if (host_.sound) host_.sound("entity.item.break", m.x, m.eyeY(), m.z, 0.8f, 0.8f + random() * 0.4f, true);
                    }
                    setGear(m, 0, hat);
                }
            }
        }
        if ((sp.traits & kMobHurtByWater) != 0 && m.age % 10 == 0 && (m.inWater || wetByRain())) {
            hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
            if ((sp.traits & kMobTeleports) != 0) {
                MobBrain brain(*this, m, in);
                (void)brain.teleportRandom();
            }
        }
        if (m.callsHelp) callReinforcement(m, in);
        tickSurroundings(m, in);
        // Dolphin.tick: it breathes air (4800 ticks of it under water, then 2 drowning damage a second) and dries out on land (2400
        // ticks out of water and rain, then 1 damage a tick).
        if (sp.id == std::string_view("dolphin")) {
            if (blockRegistry().state(level.block(fl(m.x), fl(m.eyeY()), fl(m.z))).has(kStateWater)) {
                if (--m.air <= -20) {
                    m.air = 0;
                    hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, true);
                }
            } else {
                m.air = 4800;
            }
            if (m.inWater || wetByRain()) m.dry = 0;
            else if (++m.dry >= 2400) hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);
        }
        // WaterAnimal.handleAirSupply (fish, squid, tadpoles: 300 ticks) / Axolotl (6000, none lost in rain): out of the water it runs out
        // of air, then 2 drowning damage a second.
        if ((sp.traits & kMobSwims) != 0 && sp.kind == MobKind::Passive && sp.id != std::string_view("dolphin")) {
            const std::string_view wid = sp.id;
            const int air = wid == "axolotl" ? 6000 : 300;
            if (m.inWater || (wid == "axolotl" && host_.rainingAt && host_.rainingAt(fl(m.x), fl(m.y), fl(m.z)))) {
                m.dry = 0;
            } else if (++m.dry >= air + 20) {
                m.dry = air;
                m.invulnerable = 0;
                hurt(m.id, 2.0f, m.x, m.z, 0.0f, false, true);
            }
        }
        if (m.y < (in.dimension > 2 ? static_cast<double>(in.minY) : in.dimension == 0 ? static_cast<double>(kMinY) : 0.0) - 64.0) {
            m.invulnerable = 0;
            hurt(m.id, 4.0f, m.x, m.z, 0.0f, false, true);
        }
        // TurtleEggBlock.stepOn: a mob walking on turtle eggs (not a turtle or a bat) breaks one now and then (1 in 100 a tick; mob_griefing).
        if (m.onGround && in.mobGriefing && host_.setBlock && (m.x != m.xo || m.z != m.zo) && sp.id != std::string_view("turtle") && sp.id != std::string_view("bat") && randomInt(100) == 0) {
            const BlockRegistry& blocks = blockRegistry();
            const int ex = fl(m.x), ey = fl(m.y), ez = fl(m.z);
            if (const Block egg = level.block(ex, ey, ez); blocks.type(egg).name == "turtle_egg") {
                const int eggs = std::atoi(std::string(blocks.get(egg, "eggs")).c_str());
                host_.setBlock(ex, ey, ez, eggs <= 1 ? blocks.find("air").value_or(Block::Air) : blocks.with(egg, "eggs", std::to_string(eggs - 1)));
                if (host_.sound) host_.sound("entity.turtle.egg_break", ex + 0.5, ey, ez + 0.5, 0.7f, 0.9f + random() * 0.2f, false);
            }
        }
        if ((m.onGround || (sp.id == std::string_view("shulker") && m.attach == 0)) && in.mobGriefing && host_.stepOnIce && sp.id != std::string_view("stray") && sp.id != std::string_view("frostbite")) {  // (BrittleIceBlock.stepOn: not #does_not_break_brittle_ice)
            static const int brittle = blockRegistry().findBlock("brittle_ice").value_or(-1);
            const int ix = fl(m.x), iy = fl(m.y - 0.2), iz = fl(m.z);
            if (blockRegistry().state(level.block(ix, iy, iz)).block == brittle) host_.stepOnIce(ix, iy, iz);
        }
        if (m.onGround && host_.setBlock && (m.x != m.xo || m.z != m.zo)) {  // (RedStoneOreBlock.stepOn)
            const int ox = fl(m.x), oy = fl(m.y - 0.2), oz = fl(m.z);
            const Block ore = level.block(ox, oy, oz);
            if (blockRegistry().type(ore).name.ends_with("redstone_ore") && blockRegistry().get(ore, "lit") == "false") host_.setBlock(ox, oy, oz, blockRegistry().with(ore, "lit", "true"));
        }
        // Silverfish (Silverfish.hurtServer, SilverfishWakeUpFriendsGoal, SilverfishMergeWithStoneGoal): 20 ticks after a hit by a mob or player, the
        // infested blocks within 10 sideways and 5 up or down break (no drops; with mob griefing off they turn back into stone) until a coin flip
        // stops it. With mob griefing on, 1 in 10 a tick it picks one of the six cells round it: a stone there becomes its infested twin, and the
        // silverfish is gone at once (no poof, no drops).
        // ponytail: scans in plain order, not nearest first; no walk toward an infested host, no stroll gate.
        if (std::string_view(sp.id) == "silverfish") {
            const BlockRegistry& blocks = blockRegistry();
            if (m.wakeFriends > 0 && --m.wakeFriends == 0) {
                bool stop = false;
                for (int dy = -5; dy <= 5 && !stop; ++dy) {
                    for (int dx = -10; dx <= 10 && !stop; ++dx) {
                        for (int dz = -10; dz <= 10 && !stop; ++dz) {
                            const int bx = fl(m.x) + dx, by = fl(m.y) + dy, bz = fl(m.z) + dz;
                            const Block infested = level.block(bx, by, bz);
                            if (!blocks.type(infested).name.starts_with("infested_")) continue;
                            if (in.mobGriefing && host_.witherBreak) {
                                host_.witherBreak(bx, by, bz);
                            } else if (host_.setBlock) {
                                if (const auto stone = infestedTwin(blocks, infested, false)) host_.setBlock(bx, by, bz, *stone);
                            }
                            stop = randomInt(2) == 0;
                        }
                    }
                }
            }
            // ponytail: idle is only "no target"; Horizon also wants its nav done.
            if (in.mobGriefing && host_.setBlock && m.target == 0 && randomInt(10) == 0) {
                static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};  // (Direction.getRandom)
                const int d = randomInt(6);
                const int bx = fl(m.x) + kDir[d][0], by = fl(m.y + 0.5) + kDir[d][1], bz = fl(m.z) + kDir[d][2];
                if (const auto infested = infestedTwin(blocks, level.block(bx, by, bz), true)) {
                    host_.setBlock(bx, by, bz, *infested);
                    m.health = 0.0f;  // (gone at once, no poof)
                    m.deathTime = 100;
                    return;
                }
            }
        }
        if (std::string_view(sp.id) == "strider") {  // Strider.tick: it hums after its food and shrieks as it flees
            if (temptedStrider(m, in) ? randomInt(140) == 0 : false) sayAs(m, "entity.strider.happy", false);
            else if (m.panic > 0 && randomInt(60) == 0) sayAs(m, "entity.strider.retreat", false);
        }
        // Ambient sounds: LivingEntity ambient timer (one in a thousand a tick, once the counter is up).
        if ((sp.traits & kMobCart) == 0 && randomInt(1000) < m.ambientTimer++) {
            m.ambientTimer = -quietTicks(m);
            if (const std::string ambient = ambientOf(m, in); !ambient.empty()) sayAs(m, ambient, sp.kind != MobKind::Passive);
        }
    }

    // ---- motion ----
    if (m.sleeping) {  // (lying in its bed)
        m.vx = m.vy = m.vz = 0.0;
    } else if ((sp.traits & kMobDragon) != 0) {  // (it flies through the blocks it meets; the dying one hangs there)
        if (m.dead() || m.burst == 4) {
            m.vx = m.vy = m.vz = 0.0;
        } else {
            const DragonRoute& route = dragonRoute(m.id);
            const double share = route.inWall ? 0.8 : 1.0;
            m.x += m.vx * share;
            m.y += m.vy * share;
            m.z += m.vz * share;
            if (route.flying) m.vx *= route.drag, m.vy *= 0.91, m.vz *= route.drag;
        }
    } else if (const CubeKind* kind = cubeKind(m)) {
        moveCube(m, *kind, level);
    } else if (flies || ((sp.traits & kMobSwims) != 0 && m.inWater)) {
        if ((sp.traits & kMobNoClip) != 0) {  // (a vex: through walls)
            m.x += m.vx;
            m.y += m.vy;
            m.z += m.vz;
        } else {
            moveBody(level, m, m.vx, m.vy, m.vz, false, inWayOf(m, m.vx, m.vy, m.vz));
        }
        m.vx *= 0.91;
        m.vy *= 0.91;
        m.vz *= 0.91;
        if (m.dead()) m.vy -= 0.04;
    } else {
        const double yawRad = static_cast<double>(m.yaw + m.moveAngle) / static_cast<double>(kDegrees);  // (moveAngle: a strafe)
        const double fx = -std::sin(yawRad), fz = std::cos(yawRad);
        if ((sp.traits & kMobLavaWalker) != 0 && m.inLava) {
            m.vy = std::max(m.vy, 0.0) + 0.06;  // (a strider stands on lava: ponytail, it bobs up out of it)
        } else if (m.wantsJump && m.inWater) {
            m.vy += 0.04;  // FloatGoal / JumpControl: it paddles up
        } else if (m.wantsJump && m.onGround) {
            m.vy = 0.42 * static_cast<double>(registry.state(level.block(fl(m.x), fl(m.y - 0.5), fl(m.z))).jumpFactor());
        }
        float speed = sp.speed * m.moveSpeed * m.speedScale * m.gearSpeed;  // (speed and slowness: +20 % and -15 % a level of the attribute)
        if (m.growth < 0 && sp.kind == MobKind::Hostile && (sp.id == std::string("zombie") || sp.id == std::string("husk") || sp.id == std::string("drowned") || sp.id == std::string("frostbite") || sp.id == std::string("zombie_villager")))
            speed *= 1.5f;  // (Zombie.SPEED_MODIFIER_BABY: +50 %)
        if (sp.id == std::string_view("axolotl") && !m.inWater) speed *= 0.15f;  // (Axolotl: its walk on land)
        if (sp.id == std::string_view("panda") && pandaGene(m) == "lazy") speed *= 0.07f / 0.15f;  // (Panda.setAttributes: a lazy one's speed 0.07)
        if (sp.id == std::string_view("strider")) {  // Strider.tick: warm on #strider_warm_blocks (lava) at or under its feet, or in lava; cold, it moves at 0.66
            const auto warm = [&](int y) { return registry.state(level.block(fl(m.x), y, fl(m.z))).has(kStateLava); };
            m.cold = !(m.inLava || warm(fl(m.y)) || warm(fl(m.y - 0.5)));
            if (const Mob* under = m.vehicle != 0 ? find(m.vehicle) : nullptr; under != nullptr && std::string_view(under->species->id) == "strider") m.cold = under->cold;
            if (m.cold) speed *= 0.66f;
        }
        if (const int s = m.effects.level("speed"); s >= 0) speed *= 1.0f + 0.2f * static_cast<float>(s + 1);
        if (m.chill > 0 && !undeadMob(m)) speed = std::max(0.0f, speed - 0.05f * static_cast<float>(std::min(m.chill, 140)) / 140.0f);  // (LivingEntity.updateFrozenEffectMovementSpeedPenalty)
        if (const int s = m.effects.level("slowness"); s >= 0) speed *= std::max(0.0f, 1.0f - 0.15f * static_cast<float>(s + 1));
        // What a walking mob pushes itself with: Mob.setSpeed makes its forward input its speed too, and the input is 0.98 of that, so it speeds up by its speed times itself (a player's
        // input is 1, so a player speeds up by the speed alone): a zombie (0.23) walks at about 2.3 blocks a second, a panicking pig at about 4.
        const double input = static_cast<double>(speed) * 0.98;
        if (m.inWater) {
            if (m.controlled) { m.vx += m.rideX * 0.02 / std::max(1.0e-6, static_cast<double>(m.rideSpeed)); m.vz += m.rideZ * 0.02 / std::max(1.0e-6, static_cast<double>(m.rideSpeed)); }
            if (m.moveSpeed > 0.0f) { m.vx += fx * 0.02 * input; m.vz += fz * 0.02 * input; }
            if (m.moveSpeed > 0.0f && m.horizontalCollision) m.vy += 0.04;
            moveBody(level, m, m.vx, m.vy, m.vz, true, inWayOf(m, m.vx, m.vy, m.vz));
            m.vx *= 0.8;
            m.vz *= 0.8;
            m.vy = m.vy * 0.8 - 0.02;
            m.fallDistance = 0.0;
        } else if (m.inLava) {
            if (m.moveSpeed > 0.0f) { m.vx += fx * 0.02 * input; m.vz += fz * 0.02 * input; }
            moveBody(level, m, m.vx, m.vy, m.vz, true, inWayOf(m, m.vx, m.vy, m.vz));
            m.vx *= 0.5;
            m.vz *= 0.5;
            m.vy = m.vy * 0.5 - 0.02;
            m.fallDistance = 0.0;
        } else {
            const float blockFriction = m.onGround ? registry.state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).friction() : 1.0f;
            const double friction = static_cast<double>(blockFriction) * 0.91;
            // LivingEntity.getFrictionInfluencedSpeed: on slippery ground (more than 0.6) the speed is cut by the cube of the BLOCK's friction (not of the block's times 0.91); in the air 0.02.
            const double groundSpeed = blockFriction > 0.6f ? static_cast<double>(speed) * (0.21600002 / (static_cast<double>(blockFriction) * blockFriction * blockFriction)) : static_cast<double>(speed);
            if (m.controlled) {  // (LivingEntity.travel with the rider's input: the speed is the mount's own, the input is 1 at most)
                const double rideGround = blockFriction > 0.6f ? (0.21600002 / (static_cast<double>(blockFriction) * blockFriction * blockFriction)) : 1.0;
                const double rideAccel = m.onGround ? rideGround : 0.02 / std::max(1.0e-6, static_cast<double>(m.rideSpeed));
                m.vx += m.rideX * rideAccel;
                m.vz += m.rideZ * rideAccel;
            } else {
                const double accel = (m.onGround ? groundSpeed : 0.02) * input;
                m.vx += fx * accel;
                m.vz += fz * accel;
            }
            if (m.climbing) {  // LivingEntity.handleOnClimbable
                m.fallDistance = 0.0;
                m.vx = std::clamp(m.vx, -0.15, 0.15), m.vz = std::clamp(m.vz, -0.15, 0.15), m.vy = std::max(m.vy, -0.15);
            }
            const bool wasGround = m.onGround;
            const double vyBefore = m.vy;
            moveBody(level, m, m.vx, m.vy, m.vz, true, inWayOf(m, m.vx, m.vy, m.vz));
            if (m.climbing && (m.horizontalCollision || m.wantsJump)) m.vy = 0.2;  // up it goes: against the wall
            const std::string& on = registry.type(level.block(fl(m.x), fl(m.y - 0.2), fl(m.z))).name;  // (getOnPos(0.2): what it stands on)
            const bool slime = on == "slime_block", honey = on == "honey_block";
            if (m.onGround && !wasGround && listened_ && host_.vibration && std::string_view(sp.id) != "warden") host_.vibration(m.x, m.y, m.z, 2);  // (GameEvent.HIT_GROUND)
            if (m.onGround && !wasGround) {  // landed: the fall is paid for (Block.fallOn: slime takes it all, hay and honey four fifths)
                const double fall = slime ? 0.0 : (honey || on == "hay_block") ? m.fallDistance * 0.2 : m.fallDistance;
                if (fall > 3.0 && (sp.traits & kMobNoFallDamage) == 0 && !m.dead()) {
                    m.invulnerable = 0;
                    hurt(m.id, static_cast<float>(std::ceil(fall - 3.0)), m.x, m.z, 0.0f, false, true);
                }
                if (on == "farmland" && in.mobGriefing && host_.setBlock && tramplesFarmland(m.fallDistance, random(), m.width, m.height)) {  // FarmlandBlock.fallOn
                    const int fy = fl(m.y - 0.2);
                    host_.setBlock(fl(m.x), fy, fl(m.z), registry.find("dirt").value_or(Block::Air));
                    m.y = std::max(m.y, fy + 1.0);
                }
                if (m.fallDistance > 3.0 && host_.landed) host_.landed(m.x, m.y, m.z, m.fallDistance);
                if (slime && vyBefore < 0.0) m.vy = -vyBefore;  // (SlimeBlock.bounceUp: a living thing comes back up as fast as it fell)
            }
            if (m.onGround && slime && std::abs(m.vy) < 0.1) {  // (SlimeBlock.stepOn: a slow walk)
                const double e = 0.4 + std::abs(m.vy) * 0.2;
                m.vx *= e;
                m.vz *= e;
            }
            {  // (Entity.getBlockSpeedFactor: soul sand and honey slow it, the block it is in or else the one under it)
                float f = registry.state(level.block(fl(m.x), fl(m.y), fl(m.z))).speedFactor();
                if (f == 1.0f) f = registry.state(level.block(fl(m.x), fl(m.y - 0.500001), fl(m.z))).speedFactor();
                m.vx *= static_cast<double>(f);
                m.vz *= static_cast<double>(f);
            }
            if (m.onGround) m.fallDistance = 0.0;
            m.vy = m.leaping ? m.vy - 0.08 : (m.vy - 0.08) * 0.98;
            if ((sp.traits & kMobSlowFall) != 0 && m.vy < -0.1) m.vy = -0.1;  // a chicken flaps
            if (!m.leaping) m.vx *= friction, m.vz *= friction;
        }
        if (m.inWater) {
            if (const auto lifted = bubbleColumnPush(level, m.box(), m.vy)) m.vy = *lifted, m.fallDistance = 0.0;
        }
        // Stuck on the way (a wall the path did not know): think again.
        if (m.moveSpeed > 0.0f && !m.path.empty() && m.age % 20 == 0) {
            const double moved = std::abs(m.x - m.stuckX) + std::abs(m.z - m.stuckZ);
            if (moved < 0.2) {
                m.path.clear();
                m.repathTimer = 0;
            }
            m.stuckX = m.x;
            m.stuckZ = m.z;
        }
    }

    if (std::string_view(sp.id) == "rabbit") m.moveSpeed = pace;

    // ---- looks ----
    m.bodyYaw = m.bodyYawO + wrapDegrees(m.yaw - m.bodyYawO) * 0.3f;
    // The body turns to face where it is going; the head's turn pulls the body round when it is beyond 75 degrees (kept by lookAt).
    const double travelled = std::sqrt((m.x - m.xo) * (m.x - m.xo) + (m.z - m.zo) * (m.z - m.zo));
    m.limbSpeedO = m.limbSpeed;
    m.limbPosO = m.limbPos;
    m.limbSpeed += (std::min(static_cast<float>(travelled) * 4.0f, 1.0f) - m.limbSpeed) * 0.4f;
    m.limbPos += m.limbSpeed;
    if (camelKind(sp.id)) {
        ++m.poseTicks;
        if (m.camelSits && m.inWater) camelStandsAtOnce(m);
        if (m.camelSits) m.motion.play(m.poseTicks < kCamelSitTicks ? MobClip::SitDown : MobClip::Sit, 2);
        else if (m.poseTicks < kCamelStandTicks) m.motion.play(MobClip::StandUp, 2);
    }
    if (std::string_view(sp.id) == "cat") {  // Cat.handleLieDown
        const auto ease = [](float& now, float& old, bool on, float up, float down) { old = now, now = on ? std::min(1.0f, now + up) : std::max(0.0f, now - down); };
        if (!in.playerSleeping) m.lying = false, m.bedTicks = 0;
        ease(m.lie, m.lieO, m.lying, 0.15f, 0.22f);
        ease(m.lieTail, m.lieTailO, m.lying, 0.08f, 0.13f);
        ease(m.relax, m.relaxO, m.bedTicks > 0 && !m.lying, 0.1f, 0.13f);
    }
    if (camelKind(sp.id) && (m.dashCooldown >= 50 || (m.dashCooldown > 0 && !m.onGround))) m.motion.play(MobClip::Dash, 2);  // (Camel.isDashing)
    MobMotionInput looks;
    looks.onGround = m.onGround, looks.inWater = m.inWater;
    looks.playingDead = m.playDead > 0, looks.dancing = m.dancing, looks.holding = !m.mainHand.empty();
    looks.rolling = m.angry > 0 && !m.stung && in.playerTargetable && (in.player[0] - m.x) * (in.player[0] - m.x) + (in.player[1] - m.y) * (in.player[1] - m.y) + (in.player[2] - m.z) * (in.player[2] - m.z) < 4.0;  // (Bee: near who it is after)
    looks.moving = travelled > 1.0e-3 || m.yaw != m.yawo;
    looks.vx = m.vx, looks.vy = m.vy, looks.vz = m.vz;
    if (m.motion.seed == 0) m.motion.seed = static_cast<std::uint32_t>(m.id) * 2654435761u + 1u;
    const bool lands = m.onGround && !m.motion.wasOnGround;
    m.motion.tick(sp.id, looks);
    if (lands && m.size > 0 && !m.dead() && host_.sound) {  // AbstractCubeMob.tick: it squelches as it lands
        const float a = random(), b = random();
        host_.sound(mobSound(m, "squish"), m.x, m.y, m.z, mobVolume(m), ((a - b) * 0.2f + 1.0f) / 0.8f, sp.kind == MobKind::Hostile);
    }
    // Footsteps: every 1.7 blocks or so (Entity.walkDist and nextStep).
    if (listened_ && host_.vibration && !m.dead() && m.inWater && travelled > 0.0 && (m.stepDist += travelled) > 1.7) {  // (GameEvent.SWIM)
        m.stepDist = 0.0;
        host_.vibration(m.x, m.y, m.z, 1);
    }
    if (!m.dead() && m.onGround && !m.inWater && travelled > 0.0) {
        m.stepDist += travelled;
        if (m.stepDist > 1.7) {
            m.stepDist = 0.0;
            stepSound(m, level);
        }
    }
}

void Mobs::say(const Mob& m, const char* what) { sayAs(m, mobSound(m, what), false); }

void Mobs::sayAs(const Mob& m, const std::string& event, bool hostile) {  // (LivingEntity.getVoicePitch: a baby's half as high again)
    if (!host_.sound) return;
    const float a = random(), b = random();
    const float pitch = std::string_view(m.species->id) == "happy_ghast" ? 1.0f : (a - b) * 0.2f + (m.growth < 0 ? 1.5f : 1.0f);
    host_.sound(event, m.x, m.y + 0.5, m.z, mobVolume(m), pitch, hostile);
}

// Strider.isBeingTempted: a player near holds what it follows.
static bool temptedStrider(const Mob& m, const MobTick& in) {
    const double dx = in.player[0] - m.x, dy = in.player[1] - m.y, dz = in.player[2] - m.z;
    return in.mount != m.id && !in.playerHolding.empty() && dx * dx + dy * dy + dz * dz < 100.0 && isFoodOf("strider", in.playerHolding);
}

// Each kind's getAmbientSound: "" when it keeps quiet.
std::string Mobs::ambientOf(const Mob& m, const MobTick& in) {
    const std::string_view id = m.species->id;
    if (id == "panda" && (pandaGene(m) == "aggressive" || pandaGene(m) == "worried")) return "entity.panda." + pandaGene(m) + "_ambient";
    if (id == "parrot" && in.difficulty > 0 && randomInt(1000) == 0) {  // (Parrot.getAmbient: now and then a monster's sound)
        static constexpr const char* kSome[] = {"blaze", "creeper", "drowned", "ghast", "husk", "phantom", "pillager", "skeleton", "spider", "witch", "zombie", "vindicator"};
        return std::string("entity.parrot.imitate.") + kSome[randomInt(static_cast<int>(std::size(kSome)))];
    }
    if (id == "villager" && in.trading == m.id) return "entity.villager.trade";  // (Villager.getAmbientSound)
    if (id == "wolf") {
        if (m.angry > 0 || m.targetMob != 0) return mobSound(m, "growl");
        if (randomInt(3) == 0) return mobSound(m, m.tamed && m.health < 20.0f ? "whine" : "pant");
    }
    if (id == "cat") {
        if (!m.tamed) return mobSound(m, "stray_ambient");
        if (m.inLove > 0) return mobSound(m, "purr");
        if (randomInt(4) == 0) return mobSound(m, "purreow");
    }
    if (id == "fox") {
        if (m.foxSleeping) return mobSound(m, "sleep");
        const double dx = in.player[0] - m.x, dz = in.player[2] - m.z;
        if (in.darkSteps >= 4.0f && random() < 0.1f && dx * dx + dz * dz > 256.0) return mobSound(m, "screech");  // (at night, with no player within 16)
    }
    if (id == "bat" && randomInt(4) != 0 && m.resting) return {};
    if (id == "breeze") return mobSound(m, m.onGround ? "idle_ground" : "idle_air");
    if (id == "axolotl") return mobSound(m, m.inWater ? "idle_water" : "idle_air");
    if (id == "sniffer") return mobSound(m, "idle");
    if (id == "allay") return mobSound(m, m.mainHand.empty() ? "ambient_without_item" : "ambient_with_item");
    if (id == "turtle") return !m.inWater && m.onGround && m.growth >= 0 ? mobSound(m, "ambient_land") : std::string();
    if (id == "zombified_piglin" && m.angry > 0) return mobSound(m, "angry");
    if (id == "piglin" || id == "piglin_brute" || id == "hoglin") {  // PiglinAi / PiglinBruteAi / HoglinAi.getSoundForCurrentActivity
        const auto near = [&] { return m.repellent && std::hypot((*m.repellent)[0] + 0.5 - m.x, (*m.repellent)[1] - m.y, (*m.repellent)[2] + 0.5 - m.z) < 8.0; };
        if (id == "hoglin" && (m.panic > 0 || m.zombify > 0)) return mobSound(m, "retreat");
        if (m.target != 0 || m.targetMob != 0) return mobSound(m, "angry");
        if (id == "hoglin") return mobSound(m, near() ? "retreat" : "ambient");
        if (id == "piglin_brute") return mobSound(m, "ambient");
        if (m.zombify > 0) return mobSound(m, "retreat");
        if (m.admire > 0) return mobSound(m, "admiring_item");
        const double dx = in.player[0] - m.x, dy = in.player[1] - m.y, dz = in.player[2] - m.z;
        if (!in.playerHolding.empty() && dx * dx + dy * dy + dz * dz < 256.0 && host_.itemInTag && host_.itemInTag("piglin_loved", in.playerHolding) && in.level != nullptr &&
            lineClear(*in.level, m.x, m.eyeY(), m.z, in.player[0], in.playerEyeY, in.player[2]))
            return mobSound(m, "jealous");
        return mobSound(m, near() ? "retreat" : "ambient");
    }
    if (id == "wandering_trader") return mobSound(m, m.trading ? "trade" : "ambient");
    if (id == "zoglin" && (m.target != 0 || m.targetMob != 0)) return mobSound(m, "angry");
    if (id == "enderman" && m.angry > 0) return mobSound(m, "scream");
    if ((id == "armadillo" && m.rolled > 0) || (id == "strider" && (m.panic > 0 || temptedStrider(m, in)))) return {};
    return mobSound(m, "ambient");
}

void Mobs::stepSound(Mob& m, const Level& level) {
    const Step kind = stepOf(m);
    if (!host_.sound || kind == Step::None) return;
    const std::string_view id = m.species->id;
    const bool hostile = m.species->kind != MobKind::Passive;
    const BlockRegistry& blocks = blockRegistry();
    const int x = fl(m.x), y = fl(m.y - 0.2), z = fl(m.z);
    const Block over = level.block(x, y + 1, z);  // (a thin block on top is what the foot lands on)
    const std::string& thin = blocks.type(over).name;
    const BlockType& on = blocks.type(thin == "snow" || thin == "moss_carpet" || thin == "pale_moss_carpet" ? over : level.block(x, y, z));
    if (m.age >= m.crystalAge + 20 && crystalSoundBlock(blocks.type(level.block(x, y, z)).name)) {
        float volume = 0.0f, pitch = 0.0f;
        crystalStep(m.crystalIntensity, m.age - m.crystalAge, random(), volume, pitch);
        m.crystalAge = m.age;
        host_.sound("block.amethyst_block.chime", m.x, m.y, m.z, volume, pitch, hostile);
    }
    if (kind == Step::Block) {
        if (!on.sound.empty()) host_.sound("block." + on.sound + ".step", m.x, m.y, m.z, on.soundVolume * 0.15f, on.soundPitch, hostile);
        return;
    }
    std::string event;
    float volume = 0.15f;
    if (horseFamily(m.species->id) && id != "llama" && id != "trader_llama" && !camelKind(id)) {  // (AbstractHorse.playStepSound: the donkey's, the mule's and the undead ones' too)
        event = on.sound.find("wood") != std::string::npos ? "entity.horse.step_wood" : m.growth < 0 && id == "horse" ? "entity.baby_horse.step" : "entity.horse.step";
        if (event == "entity.horse.step" && m.controlled && m.rideSpeed > 0.0f && std::hypot(m.vx, m.vz) > 0.1) {
            event = "entity.horse.gallop";
            if (id == "horse" && randomInt(10) == 0) host_.sound("entity.horse.breathe", m.x, m.y, m.z, on.soundVolume * 0.6f, on.soundPitch, false);  // (Horse.playGallopSound)
        }
    } else if (camelKind(id)) {
        event = mobSound(m, on.sound == "sand" ? "step_sand" : "step"), volume = id == "camel" ? 1.0f : 0.4f;
    } else if (id == "turtle") {
        event = m.growth < 0 ? "entity.turtle.shamble_baby" : "entity.turtle.shamble";
    } else if (id == "zombified_piglin") {
        event = "entity.zombie.step";
    } else {
        event = mobSound(m, "step");
        if (id == "warden") volume = 10.0f;
        else if (id == "iron_golem" || id == "copper_golem" || id == "strider") volume = 1.0f;
    }
    host_.sound(event, m.x, m.y, m.z, volume, 1.0f, hostile);
}

// ---------------------------------------------------------------------------------------------------------------
// Shots

void Mobs::shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId) {
    Projectile p;
    p.kind = kind;
    p.id = nextId_++;
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.vx = vx;
    p.vy = vy;
    p.vz = vz;
    p.damage = damage;
    p.ownerId = ownerId;
    p.seat = static_cast<std::uint8_t>(seat);
    p.yaw = p.yawO = static_cast<float>(std::atan2(vx, vz) * 180.0 / 3.14159265358979);
    p.pitch = p.pitchO = static_cast<float>(std::atan2(vy, std::sqrt(vx * vx + vz * vz)) * 180.0 / 3.14159265358979);
    shots_.push_back(p);
}

namespace {
// Player.aiStep: the player's box (0.6 x 1.8) grown by 1 across and 0.5 up and down touches the arrow's (half a block each way).
bool arrowInReach(const Projectile& p, double x, double y, double z) {
    return std::abs(p.x - x) < 1.55 && std::abs(p.z - z) < 1.55 && p.y > y - 1.0 && p.y < y + 2.3;
}

// Level.clip with the collision shapes: how far along the step from `a` to `b` (0..1) the first block is met, and which; above 1: none.
// ponytail: only a step's own cells are looked at, so a fence's upper half (in the cell above it) is flown through, as in the game.
double clipBlocks(const Level& level, const std::array<double, 3>& a, const std::array<double, 3>& b, std::array<int, 3>& cell) {
    static std::vector<Aabb> boxes;  // (main thread only, like the shapes)
    double best = 2.0;
    std::array<int, 3> lo{}, hi{};
    for (std::size_t i = 0; i < 3; ++i) lo[i] = fl(std::min(a[i], b[i])), hi[i] = fl(std::max(a[i], b[i]));
    for (int x = lo[0]; x <= hi[0]; ++x) {
        for (int y = lo[1]; y <= hi[1]; ++y) {
            for (int z = lo[2]; z <= hi[2]; ++z) {
                const Block block = level.block(x, y, z);
                if (block == Block::Air) continue;
                const VoxelShape shape = collisionShapes().shape(block);
                if (shape.empty()) continue;
                boxes.clear();
                shape.boxes(boxes);
                for (const Aabb& box : boxes) {
                    const double from[3] = {x + box.minX, y + box.minY, z + box.minZ}, to[3] = {x + box.maxX, y + box.maxY, z + box.maxZ};
                    double in = 0.0, out = 1.0;
                    for (std::size_t i = 0; i < 3 && in <= out; ++i) {
                        const double d = b[i] - a[i];
                        if (std::abs(d) < 1.0e-12) {
                            if (a[i] < from[i] || a[i] > to[i]) out = -1.0;
                            continue;
                        }
                        const double t0 = (from[i] - a[i]) / d, t1 = (to[i] - a[i]) / d;
                        in = std::max(in, std::min(t0, t1));
                        out = std::min(out, std::max(t0, t1));
                    }
                    if (in <= out && in < best) best = in, cell = {x, y, z};
                }
            }
        }
    }
    return best;
}

// AbstractArrow.shouldFall: nothing solid within 0.06 of its point any more.
bool arrowHangsLoose(const Level& level, const Projectile& p) {
    const Aabb box{p.x - 0.06, p.y - 0.06, p.z - 0.06, p.x + 0.06, p.y + 0.06, p.z + 0.06};
    for (int x = fl(box.minX); x <= fl(box.maxX); ++x) {
        for (int y = fl(box.minY) - 1; y <= fl(box.maxY); ++y) {  // (one below: fences and walls stick out of their cell)
            for (int z = fl(box.minZ); z <= fl(box.maxZ); ++z) {
                const Block block = level.block(x, y, z);
                if (block != Block::Air && collisionShapes().shape(block).intersects(box, x, y, z)) return false;
            }
        }
    }
    return true;
}

// Projectile.lerpRotation: a fifth of the way to `to`, the short way round.
float turnToward(float from, float to) {
    const float d = std::remainder(to - from, 360.0f);
    return to - d + d * 0.2f;
}
}  // namespace

int Mobs::pickUpArrows(double x, double y, double z, bool creative, const std::function<bool(ItemStack)>& take) {
    int taken = 0;
    const auto plain = itemRegistry().find("arrow");
    for (Projectile& p : shots_) {
        if (p.kind != Projectile::Kind::Arrow || !p.item.isEmpty() || !(p.pickup || (creative && p.creativeOnly)) || p.stuck < 8 || p.age > 100000) continue;  // (shakeTime: a moment after it lands)
        if (!arrowInReach(p, x, y, z)) continue;
        if (p.pickup && !take(!p.ammo.isEmpty() ? p.ammo : plain ? ItemStack(*plain, 1) : ItemStack()) && !creative) continue;
        p.age = 100001;
        ++taken;
    }
    if (taken > 0) std::erase_if(shots_, [](const Projectile& p) { return p.age == 100001; });
    return taken;
}

std::vector<ItemStack> Mobs::pickUpTridents(double x, double y, double z) {
    std::vector<ItemStack> out;
    for (Projectile& p : shots_) {
        if (p.item.isEmpty() || p.ownerId != -1 || !(p.stuck >= 8 || p.returning) || p.age > 100000) continue;
        if (arrowInReach(p, x, y, z)) {
            p.age = 100001;
            if (p.pickup) out.push_back(p.item);  // (a creative player's just goes: Pickup.CREATIVE_ONLY)
        }
    }
    if (!out.empty() || std::any_of(shots_.begin(), shots_.end(), [](const Projectile& p) { return p.age == 100001; })) {
        std::erase_if(shots_, [](const Projectile& p) { return p.age == 100001; });
    }
    return out;
}

void Mobs::hearVibration(double x, double y, double z, int anger) {
    for (Mob& m : mobs_) {
        if (m.dead() || std::string_view(m.species->id) != "warden" || m.listenCooldown > 0 || m.emerging > 0 || m.digging > 0) continue;
        const double dx = m.x - x, dy = m.y + 1.0 - y, dz = m.z - z;
        if (dx * dx + dy * dy + dz * dz > 16.0 * 16.0) continue;
        m.listenCooldown = 40;  // (MemoryModuleType.VIBRATION_COOLDOWN)
        m.anger = std::min(150, m.anger + anger);
        m.disturbed = true, m.disturbX = x, m.disturbY = y, m.disturbZ = z;
        m.idle = 0;
        if (host_.sound) {
            host_.sound("entity.warden.tendril_clicks", m.x, m.y, m.z, 5.0f, 1.0f, true);
            host_.sound(m.anger >= 80 ? "entity.warden.listening_angry" : "entity.warden.listening", m.x, m.y, m.z, 1.0f, 1.0f, true);
        }
    }
}

void Mobs::emerge(int id) {
    if (Mob* m = find(id)) m->emerging = 134;
}

void Mobs::throwPotion(const std::string& potion, double x, double y, double z, double vx, double vy, double vz, int ownerId, bool lingering) {
    shoot(Projectile::Kind::Potion, x, y, z, vx, vy, vz, 0.0f, ownerId);
    shots_.back().potion = potion;
    shots_.back().lingering = lingering;
}

namespace {
bool undead(const std::string& id) {  // #undead (the instant effects work the other way round on them)
    static const char* const kUndead[] = {"zombie", "husk", "drowned", "frostbite", "zombie_villager", "zombified_piglin", "skeleton", "stray", "bogged",
                                          "wither_skeleton", "zoglin", "phantom", "wither", "skeleton_horse", "zombie_horse"};
    for (const char* u : kUndead) {
        if (id == u) return true;
    }
    return false;
}
float maxHealthOf(const Mob& m) {  // (a slime's is its size squared, a tamed wolf's 40)
    if (m.size > 0) return static_cast<float>(m.size * m.size);
    return std::max(1.0f, (m.tamed && std::string_view(m.species->id) == "wolf" ? 40.0f : m.species->health) + m.gearHealth);
}
}  // namespace

// ThrownSplashPotion.onHitAsPotion: everything living within 4 blocks (a box 4 across and 2 up and down) gets the effects scaled by
// 1 - distance / 4 (whole when hit).
void Mobs::splash(const Projectile& p, int directMob, bool directPlayer, const MobTick& in) {
    (void)in;
    if (host_.sound) host_.sound("entity.splash_potion.break", p.x, p.y, p.z, 1.0f, random() * 0.1f + 0.9f, true);
    if (host_.splashPlayer) host_.splashPlayer(p.potion, p.x, p.y, p.z, directPlayer, p.lingering);
    if (p.lingering) {  // ThrownLingeringPotion: the cloud instead
        EffectCloud c;
        c.x = p.x;
        c.y = p.y;
        c.z = p.z;
        c.potion = p.potion;
        clouds_.push_back(std::move(c));
        return;
    }
    std::vector<std::pair<int, double>> hit;  // (hurting can split a slime, which changes mobs_)
    for (const Mob& m : mobs_) {
        if (m.dead()) continue;
        const double half = 4.125 + static_cast<double>(m.width) / 2.0;
        if (std::abs(m.x - p.x) > half || std::abs(m.z - p.z) > half || m.y > p.y + 2.125 || m.y + static_cast<double>(m.height) < p.y - 2.125) continue;
        const double d = (m.x - p.x) * (m.x - p.x) + (m.y - p.y) * (m.y - p.y) + (m.z - p.z) * (m.z - p.z);
        if (d >= 16.0) continue;
        hit.emplace_back(m.id, m.id == directMob ? 1.0 : 1.0 - std::sqrt(d) / 4.0);
    }
    for (const auto& [id, scale] : hit) potionOnMob(id, p.potion, scale, scale, true, p.ownerId == -1);
}

// MobEffect.applyInstantenousEffect on a mob: harming hurts (6 << amplifier, scaled, magic), healing heals (4 << amplifier); the other way
// round on the undead.
bool Mobs::addEffect(int id, const StatusEffect& e, float scale, bool byPlayer) {
    Mob* m = find(id);
    if (m == nullptr || m->dead() || (m->species->traits & (kMobCart | kMobBoat | kMobCushion | kMobCrystal | kMobDragon)) != 0) return false;
    const std::string_view sid = m->species->id;
    const bool isUndead = undead(m->species->id);
    if ((isUndead && (e.id == "poison" || e.id == "regeneration" || e.id == "freezing")) || (e.id == "freezing" && (sid == "polar_bear" || sid == "snow_golem")) || (e.id == "weakness" && sid == "parched") || (e.id == "poison" && nautilusKind(sid)) || (e.id == "poison" && (sid == "spider" || sid == "cave_spider")) ||
        (e.id == "wither" && (sid == "wither" || sid == "wither_skeleton"))) {
        return false;
    }
    if (instantEffect(e.id)) {
        const int amp = std::min(e.amplifier, 20);
        if ((e.id == "instant_damage") != isUndead) (void)hurt(id, static_cast<float>(6 << amp) * scale, m->x, m->z, 0.0f, byPlayer, true, 0, 0, true);
        else m->health = std::min(maxHealthOf(*m), m->health + static_cast<float>(4 << amp) * scale);
        return true;
    }
    if (e.id == "freezing" && m->effects.level("freezing") < 0 && host_.sound) host_.sound("event.mob_effect.freezing", m->x, m->y, m->z, 1.0f, 1.0f, false);  // (MobEffect.withSoundOnAdded)
    if (e.id == "weakness") m->weakness = std::max(m->weakness, e.duration);  // (a zombie villager's cure asks for it)
    return m->effects.add(e);
}

void Mobs::potionOnMob(int id, const std::string& potion, double durationScale, double instantScale, bool splash, bool byPlayer) {
    for (StatusEffect e : potionEffects(potion)) {
        if (instantEffect(e.id)) {
            (void)addEffect(id, e, static_cast<float>(instantScale), byPlayer);
            continue;
        }
        e.duration = splash ? static_cast<int>(durationScale * e.duration + 0.5) : scaledDuration(e.duration, static_cast<float>(durationScale));
        if (!splash || e.duration > 20) (void)addEffect(id, e, 1.0f, byPlayer);
    }
}

// LivingEntity.tickEffects and MobEffect.applyEffectTick on a mob: regeneration heals 1 every 50 ticks, poison hurts 1 every 25 (never
// below 1), wither 1 every 40 (each interval halved by the level); then every effect counts down.
void Mobs::tickEffects(Mob& m) {
    if (m.effects.all().empty()) return;
    const std::vector<StatusEffect> now = m.effects.all();  // (a hurt can change the list)
    for (const StatusEffect& e : now) {
        const int interval = (e.id == "regeneration" ? 50 : e.id == "poison" ? 25 : e.id == "wither" ? 40 : 0) >> std::min(e.amplifier, 30);
        if (e.id != "regeneration" && e.id != "poison" && e.id != "wither") continue;
        if (interval > 0 && (e.infinite() ? m.age % interval : e.duration % interval) != 0) continue;
        if (e.id == "regeneration" && m.health < maxHealthOf(m)) m.health = std::min(maxHealthOf(m), m.health + 1.0f);
        else if (e.id == "poison" && m.health > 1.0f) (void)hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true, 0, 0, true);
        else if (e.id == "wither") (void)hurt(m.id, 1.0f, m.x, m.z, 0.0f, false, true);  // (DamageKind::Wither, not magic: no silverfish wake)
    }
    (void)m.effects.tick();
}

// ServerExplosion.hurtEntities (the mobs' part): the explosion's damage (not scaled by the difficulty, armour takes its share, no knockback
// of its own) and its push; a blast breaking a TNT minecart lights it (MinecartTNT.damageSourceIgnitesTnt). A wither still charging is
// spared (WitherBoss.hurtServer: invulnerable then), and so is what blew up (it is dead already).
void Mobs::explosion(double x, double y, double z, float radius, const std::function<float(const Aabb&)>& seen) {
    const double diameter = static_cast<double>(radius) * 2.0;
    std::vector<int> near;
    for (const Mob& m : mobs_) {
        if (!m.dead() && m.bossInvul <= 0 && std::abs(m.x - x) <= diameter + 1.0 && std::abs(m.y - y) <= diameter + 1.0 && std::abs(m.z - z) <= diameter + 1.0) near.push_back(m.id);
    }
    const bool wasIgniting = std::exchange(igniting, true);
    for (const int id : near) {
        Mob* m = find(id);
        if (m == nullptr || m->dead()) continue;
        const double d = std::sqrt((m->x - x) * (m->x - x) + (m->y - y) * (m->y - y) + (m->z - z) * (m->z - z)) / diameter;
        double dx = m->x - x, dy = m->eyeY() - y, dz = m->z - z;
        const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (d > 1.0 || length == 0.0) continue;
        if ((m->species->traits & kMobStand) != 0) {  // ArmorStand.hurtServer: a blast breaks a stand at once (brokenByAnything)
            m->standHitAge = m->age;  // (hitStand breaks a stand hit within five ticks of its last blow: this one counts as the second)
            (void)hitStand(id, false);
            continue;
        }
        const double e = (1.0 - d) * static_cast<double>(seen ? seen(m->box()) : 1.0f);
        (void)hurt(id, static_cast<float>((e * e + e) / 2.0 * 7.0 * diameter + 1.0), x, z, 0.0f, false);
        if ((m = find(id)) == nullptr) continue;
        m->vx += dx / length * e;
        m->vy += dy / length * e;
        m->vz += dz / length * e;
    }
    igniting = wasIgniting;
}

bool Mobs::takeBreath(const Aabb& player) {
    for (EffectCloud& c : clouds_) {
        const double r = static_cast<double>(c.radius) + 2.0;
        if (c.potion != "dragon_breath" || c.radius <= 0.5f || c.x + r < player.minX || c.x - r > player.maxX || c.z + r < player.minZ || c.z - r > player.maxZ || c.y + 2.5 < player.minY || c.y - 2.0 > player.maxY) continue;
        c.radius -= 0.5f;
        return true;
    }
    return false;
}

// AreaEffectCloud.serverTick: shrinks, waits, then every 5 ticks works on everything whose feet are in it (the box 0.5 high, then the
// circle), each at most once in 20 ticks: the player gets the lasting effects for a quarter of their time and the instant ones at half;
// each use takes 0.5 off the radius.
void Mobs::tickClouds(const MobTick& in) {
    ++cloudTicks_;
    for (EffectCloud& c : clouds_) {
        ++c.age;
        c.radius -= 3.0f / static_cast<float>(EffectCloud::kDuration);
        if (c.age < EffectCloud::kWait || c.age % 5 != 0 || c.radius <= 0.0f) continue;
        std::erase_if(c.victims, [&](const std::pair<int, int>& v) { return v.second <= cloudTicks_; });
        const auto touched = [&](int id) {
            for (const auto& v : c.victims) {
                if (v.first == id) return true;
            }
            return false;
        };
        const double r2 = static_cast<double>(c.radius) * static_cast<double>(c.radius);
        const auto inside = [&](double x, double y, double z, double height) {
            return y <= c.y + 0.5 && y + height >= c.y && (x - c.x) * (x - c.x) + (z - c.z) * (z - c.z) <= r2;
        };
        std::vector<int> hit;
        for (const Mob& m : mobs_) {
            if (!m.dead() && !touched(m.id) && inside(m.x, m.y, m.z, static_cast<double>(m.height)) && !(c.potion == "dragon_breath" && (m.species->traits & kMobDragon) != 0)) hit.push_back(m.id);
        }
        for (const int id : hit) {
            c.victims.emplace_back(id, static_cast<int>(cloudTicks_ + 20));
            potionOnMob(id, c.potion, 0.25, 0.5, false, false);
            c.radius -= 0.5f;
        }
        for (int who = 0; who < (second_ != nullptr ? 2 : 1); ++who) {
            const MobTick& they = who == 0 ? in : *second_;
            if (touched(-1 - who) || !inside(they.player[0], they.player[1], they.player[2], static_cast<double>(they.playerHeight))) continue;
            if (second_ != nullptr) turnTo(who);
            c.victims.emplace_back(-1 - who, static_cast<int>(cloudTicks_ + 20));
            if (host_.potionOnPlayer) host_.potionOnPlayer(c.potion, 0.25f, 0.5f);
            c.radius -= 0.5f;
        }
    }
    if (second_ != nullptr) turnTo(0);
    std::erase_if(clouds_, [](const EffectCloud& c) { return c.radius <= 0.5f || c.age >= EffectCloud::kWait + EffectCloud::kDuration; });
}

// AbstractHurtingProjectile.applyInertia, a tick before it moves: the way it goes gains 0.1 of a block along its own direction, then it
// keeps its inertia of its speed (0.95; 0.8 in water). From 0.1 a block it climbs toward 1.9 (a blaze's, a ghast's or a wither's shot alike).
void hurtingInertia(double& vx, double& vy, double& vz, bool inWater, double inertia) {
    const double speed = std::sqrt(vx * vx + vy * vy + vz * vz);
    if (speed > 0.0) {
        const double push = 0.1 / speed;
        vx += vx * push;
        vy += vy * push;
        vz += vz * push;
    }
    const double keep = inWater ? 0.8 : inertia;
    vx *= keep;
    vy *= keep;
    vz *= keep;
}

void Mobs::tickShots(const MobTick& first) {
    const Level& level = *first.level;
    struct Clear {  // (no shot is in flight once the round is over)
        Mobs& mobs;
        ~Clear() { mobs.turnTo(0), mobs.shooter_ = 0, mobs.shotCause_ = nullptr, mobs.shot_ = nullptr; }
    } const clear{*this};
    for (Projectile& p : shots_) {
        int who = 0;  // (a player's own shot is theirs, another may hit the nearer. ponytail: so no player's shot hits the other one)
        if (second_ != nullptr) {
            const auto far = [&p](const MobTick& t) { return (t.player[0] - p.x) * (t.player[0] - p.x) + (t.player[1] - p.y) * (t.player[1] - p.y) + (t.player[2] - p.z) * (t.player[2] - p.z) + (t.playerThere ? 0.0 : 1.0e9); };
            who = p.ownerId == -1 ? p.seat : far(*second_) < far(first) ? 1 : 0;
            turnTo(who);
        }
        const MobTick& in = who == 0 ? first : *second_;
        shooter_ = p.ownerId > 0 ? p.ownerId : 0;
        shot_ = &p;
        shotCause_ = p.kind == Projectile::Kind::Arrow ? (!p.item.isEmpty() && p.item.type().name == "trident" ? "trident" : "arrow") : p.kind == Projectile::Kind::SmallFireball ? "fireball" : p.kind == Projectile::Kind::WitherSkull ? "witherSkull"
                   : p.kind == Projectile::Kind::Firework ? "fireworks" : "mob";
        const int pcx = chunkOf(fl(p.x));
        const int pcz = chunkOf(fl(p.z));
        if (in.isChunkRendered && !in.isChunkRendered(pcx, pcz)) {
            if (!p.item.isEmpty() && p.pickup && host_.dropItem) host_.dropItem(p.item, p.x, p.y, p.z);  // ponytail: dropped as an item, not kept as itself
            p.age = 10000;
            continue;
        }
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        p.yawO = p.yaw;
        p.pitchO = p.pitch;
        ++p.age;
        // ThrownTrident.tick: in the ground a moment, it counts as having hit; then a loyal one flies back to the player through blocks, pulled
        // harder the more loyalty (0.05 a level, and 0.015 a level of the height between them), its return sound once.
        if (!p.item.isEmpty()) {
            if (p.stuck > 4) p.dealtDamage = true;
            if (p.dealtDamage && p.loyalty > 0 && p.ownerId == -1) {
                if (!p.returning) {
                    p.returning = true;
                    p.stuck = 0;
                    p.vx = p.vy = p.vz = 0.0;
                    if (host_.sound) host_.sound("item.trident.return", p.x, p.y, p.z, 10.0f, 1.0f, false);
                }
                const double dx = in.player[0] - p.x, dy = in.player[1] + 1.62 - p.y, dz = in.player[2] - p.z;
                p.y += dy * 0.015 * p.loyalty;
                const double l = std::max(1.0e-6, std::sqrt(dx * dx + dy * dy + dz * dz)), pull = 0.05 * p.loyalty;
                p.vx = p.vx * 0.95 + dx / l * pull;
                p.vy = p.vy * 0.95 + dy / l * pull;
                p.vz = p.vz * 0.95 + dz / l * pull;
                p.x += p.vx;
                p.y += p.vy;
                p.z += p.vz;
                continue;
            }
        }
        if (p.kind == Projectile::Kind::Arrow && p.stuck > 0) {
            // AbstractArrow.tick: when the block it hit is another one now and nothing is left round its point, it drops (startFalling)
            // and can stick, hit and be picked up anew.
            const Block now = level.block(p.cell[0], p.cell[1], p.cell[2]);
            if (now == p.stuckIn || !arrowHangsLoose(level, p)) {
                ++p.stuck;
                continue;
            }
            p.stuck = 0;
        }
        if (blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater)) {  // (whatever flies through a bubble column is lifted or dragged)
            if (const auto lifted = bubbleColumnPush(level, {p.x - 0.25, p.y, p.z - 0.25, p.x + 0.25, p.y + 0.25, p.z + 0.25}, p.vy)) p.vy = *lifted;
        }
        if (p.kind == Projectile::Kind::EyeOfEnder) {  // EyeOfEnder.tick: it moves, then steers to its target; after 80 ticks it ends
            p.x += p.vx;
            p.y += p.vy;
            p.z += p.vz;
            const double dx = p.target[0] - p.x, dz = p.target[2] - p.z, horizontal = std::sqrt(dx * dx + dz * dz);
            const double angle = std::atan2(dz, dx), current = std::sqrt(p.vx * p.vx + p.vz * p.vz);
            double speed = current + (horizontal - current) * 0.0025, vy = p.vy;
            if (horizontal < 1.0) {
                speed *= 0.8;
                vy *= 0.8;
            }
            const double dir = p.y < p.target[1] ? 1.0 : -1.0;
            p.vx = std::cos(angle) * speed;
            p.vy = vy + (dir - vy) * 0.015;
            p.vz = std::sin(angle) * speed;
            if (p.age > 80) {
                if (host_.sound) host_.sound("entity.ender_eye.death", p.x, p.y, p.z, 1.0f, 1.0f, false);
                if (p.crit && host_.dropItem) {
                    if (const auto eye = itemRegistry().find("ender_eye")) host_.dropItem(ItemStack(*eye, 1), p.x, p.y, p.z);
                }
                p.age = 100000;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::Firework) {  // FireworkRocketEntity.tick
            // explode / dealExplosionDamage: with stars, 5 + 2 a star to the one it is held by, and to everything within 5 it can see (feet
            // or middle) by sqrt((5 - distance) / 5).
            const auto burst = [&] {
                if (host_.fireworkBurst) host_.fireworkBurst(p);
                p.age = 100000;
                if (p.damage <= 0.0f) return;
                const auto seen = [&](double x, double y, double z, double height) {
                    return lineClear(level, p.x, p.y, p.z, x, y, z) || lineClear(level, p.x, p.y, p.z, x, y + height * 0.5, z);
                };
                for (const Mob& m : mobs_) {
                    const double dx = m.x - p.x, dy = m.y - p.y, dz = m.z - p.z, d = std::sqrt(dx * dx + dy * dy + dz * dz);
                    if (m.dead() || d > 5.0 || !seen(m.x, m.y, m.z, m.height)) continue;
                    (void)hurt(m.id, p.damage * static_cast<float>(std::sqrt((5.0 - d) / 5.0)), p.x, p.z, 0.4f, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
                }
                const double dx = in.player[0] - p.x, dy = in.player[1] - p.y, dz = in.player[2] - p.z, d = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (!in.playerTargetable || !host_.hurtPlayer) return;
                if (p.attached) host_.hurtPlayer(p.damage, p.x, p.z, 0.0f);
                else if (d <= 5.0 && seen(in.player[0], in.player[1], in.player[2], in.playerHeight)) host_.hurtPlayer(p.damage * static_cast<float>(std::sqrt((5.0 - d) / 5.0)), p.x, p.z, 0.4f);
            };
            if (p.age == 1 && host_.sound) host_.sound("entity.firework_rocket.launch", p.x, p.y, p.z, 3.0f, 1.0f, false);
            if (p.attached) {
                p.x = in.player[0];
                p.y = in.player[1];
                p.z = in.player[2];
            } else {
                if (!p.angled) {  // (a rocket set off from the ground speeds up and rises)
                    p.vx *= 1.15;
                    p.vz *= 1.15;
                    p.vy += 0.04;
                }
                // ProjectileUtil.getHitResultOnMoveVector, in half-block steps: a mob (shot ones only) or a block in the way. It goes off on
                // anything it hits when it carries stars; a plain one is just stopped by a block.
                const double travel = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                const int steps = std::max(1, static_cast<int>(std::ceil(travel / 0.5)));
                bool hit = false;
                for (int step = 0; step < steps && !hit; ++step) {
                    const double nx = p.x + p.vx / steps, ny = p.y + p.vy / steps, nz = p.z + p.vz / steps;
                    if (mobBlocks(level.block(fl(nx), fl(ny), fl(nz)))) {
                        if (p.damage > 0.0f) hit = true;
                        else p.vx = p.vy = p.vz = 0.0;
                        break;
                    }
                    p.x = nx;
                    p.y = ny;
                    p.z = nz;
                    if (!p.angled) continue;
                    for (const Mob& m : mobs_) {
                        const double half = static_cast<double>(m.width) / 2.0 + 0.125;
                        if (!m.dead() && m.id != p.ownerId && std::abs(p.x - m.x) < half && std::abs(p.z - m.z) < half && p.y > m.y - 0.125 && p.y < m.y + m.height + 0.125) hit = true;
                    }
                    const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.125;
                    const bool inPlayer = std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.125 && p.y < in.player[1] + in.playerHeight + 0.125;
                    if (p.ownerId == -1 && !inPlayer) p.leftOwner = true;
                    if (inPlayer && in.playerTargetable && (p.ownerId != -1 || p.leftOwner)) hit = true;
                }
                if (hit) {
                    burst();
                    continue;
                }
            }
            if (p.age > p.lifetime) burst();
            continue;
        }
        if (p.kind == Projectile::Kind::ShulkerBullet) {  // ShulkerBullet: it homes on the player at 0.15 a tick, round blocks it cannot
            const double tx = in.player[0] - p.x, ty = in.player[1] + 1.0 - p.y, tz = in.player[2] - p.z;
            const double l = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            p.vx += (tx / l * 0.15 - p.vx) * 0.2;
            p.vy += (ty / l * 0.15 - p.vy) * 0.2;
            p.vz += (tz / l * 0.15 - p.vz) * 0.2;
            p.x += p.vx;
            p.y += p.vy;
            p.z += p.vz;
            const bool solid = mobBlocks(level.block(fl(p.x), fl(p.y), fl(p.z)));
            if (in.playerTargetable && l < 0.8) {
                if (host_.hurtPlayer) host_.hurtPlayer(4.0f, p.x, p.z, 0.0f);
                if (host_.effectOnPlayer) host_.effectOnPlayer("levitation", 0, 200);
                if (host_.sound) host_.sound("entity.shulker_bullet.hit", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (solid || p.age > 300) {
                if (host_.sound) host_.sound("entity.shulker_bullet.hurt", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            }
            continue;
        }
        if (p.kind == Projectile::Kind::SmallFireball || p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::WitherSkull) {
            hurtingInertia(p.vx, p.vy, p.vz, blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater), p.kind == Projectile::Kind::WitherSkull && p.crit ? 0.73 : 0.95);
            if (p.y > (in.dimension == 0 ? kMaxY - 1 : 255) + 30.0) {  // (AbstractHurtingProjectile.tick: past 30 blocks over the top of the world it is done)
                if (p.kind != Projectile::Kind::SmallFireball && host_.explode) host_.explode(p.x, p.y, p.z, 1.0f, griefing_, false);
                p.age = 100000;
                continue;
            }
        }
        // Steps of at most half a block, so a fast arrow does not jump through a wall (or a mob: see below).
        bool hitBlock = false;
        const double travel = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
        const int steps = std::max(2, static_cast<int>(std::ceil(travel / 0.5)));
        double hitAt = 1.0;  // how far along its last step it met the block
        int hitMob = 0;
        for (int step = 0; step < steps && !hitBlock && hitMob == 0; ++step) {
            p.x += p.vx / steps;
            p.y += p.vy / steps;
            p.z += p.vz / steps;
            const bool thrown = p.kind == Projectile::Kind::Snowball || p.kind == Projectile::Kind::Egg || p.kind == Projectile::Kind::EnderPearl || p.kind == Projectile::Kind::XpBottle ||
                                p.kind == Projectile::Kind::WindCharge || p.kind == Projectile::Kind::IceBall;
            if ((p.kind == Projectile::Kind::Arrow && !p.dealtDamage) || thrown || p.kind == Projectile::Kind::LlamaSpit || (p.kind == Projectile::Kind::LargeFireball && p.ownerId == -1)) {  // AbstractArrow / ThrowableItemProjectile / LlamaSpit: the first mob in the way (not the one that shot it)
                for (const Mob& m : mobs_) {
                    if (m.dead() || m.shoulder != 0 || m.id == p.ownerId || std::find(p.pierced.begin(), p.pierced.end(), m.id) != p.pierced.end()) continue;
                    const double half = static_cast<double>(m.width) / 2.0 + 0.3;
                    if (std::abs(p.x - m.x) < half && std::abs(p.z - m.z) < half && p.y > m.y - 0.3 && p.y < m.y + static_cast<double>(m.height) + 0.3) {
                        hitMob = m.id;
                        break;
                    }
                }
            }
            const std::array<double, 3> before = {p.x - p.vx / steps, p.y - p.vy / steps, p.z - p.vz / steps};
            std::array<int, 3> cell{};
            if (const double t = clipBlocks(level, before, {p.x, p.y, p.z}, cell); t <= 1.0) {
                hitBlock = true;
                hitAt = t;
                p.cell = cell;
                p.stuckIn = level.block(cell[0], cell[1], cell[2]);
                if (host_.shotHitBlock) host_.shotHitBlock(p.kind, cell[0], cell[1], cell[2], before, {p.x, p.y, p.z}, !p.item.isEmpty() && p.vx * p.vx + p.vy * p.vy + p.vz * p.vz > 0.6 * 0.6, p.ownerId == -1);
                p.x = before[0];
                p.y = before[1];
                p.z = before[2];
            }
        }
        if (p.kind == Projectile::Kind::Arrow && (p.vx != 0.0 || p.vy != 0.0 || p.vz != 0.0)) {
            p.yaw = turnToward(p.yaw, static_cast<float>(std::atan2(p.vx, p.vz) * 180.0 / 3.14159265358979));
            p.pitch = turnToward(p.pitch, static_cast<float>(std::atan2(p.vy, std::sqrt(p.vx * p.vx + p.vz * p.vz)) * 180.0 / 3.14159265358979));
        }
        if (hitMob != 0) {
            const Mob* hit = find(hitMob);
            if (hit != nullptr && ((std::string_view(hit->species->id) == "wither" && hit->health <= hit->species->health / 2.0f) || (std::string_view(hit->species->id) == "breeze" && p.kind != Projectile::Kind::WindCharge))) {  // (WitherBoss.isPowered; a breeze turns them all)
                p.age = 100000;
                continue;
            }
        }
        if (hitMob != 0 && (p.kind == Projectile::Kind::Arrow || p.kind == Projectile::Kind::WindCharge)) {
            if (const Mob* hit = find(hitMob); hit != nullptr && (hit->species->traits & kMobDragon) != 0 && hit->burst == 4) {  // (AbstractDragonSittingPhase.onHurt: on its perch shots do nothing)
                if (p.kind == Projectile::Kind::Arrow) p.dealtDamage = true, p.vx *= -0.1, p.vy *= -0.1, p.vz *= -0.1;
                else p.age = 100000;
                continue;
            }
        }
        if (hitMob != 0 && p.kind == Projectile::Kind::LargeFireball) {  // LargeFireball.onHitEntity: 6 (a ghast dies of its own: Ghast.hurtServer), and the blast
            const Mob* hit = find(hitMob);
            const bool ghast = hit != nullptr && std::string_view(hit->species->id) == "ghast";
            (void)hurt(hitMob, ghast ? 1000.0f : p.damage, p.x - p.vx, p.z - p.vz, 0.4f, true, ghast);
            if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f, griefing_, false);
            p.age = 100000;
            continue;
        }
        if (hitMob != 0 && p.kind == Projectile::Kind::LlamaSpit) {  // LlamaSpit.onHitEntity: 1
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            (void)hurt(hitMob, 1.0f, p.x - p.vx / h, p.z - p.vz / h, 0.4f, false, false, p.ownerId);
            p.age = 100000;
            continue;
        }
        // ThrownEgg / ThrownEnderpearl.onHit, on a mob or a block: an egg hatches a baby chicken one time in eight (four of them one time in
        // 32 of those); a pearl takes its thrower there.
        const auto thrownLanded = [&] {
            if (p.kind == Projectile::Kind::Egg && randomInt(8) == 0) {
                const int n = randomInt(32) == 0 ? 4 : 1;
                for (int i = 0; i < n; ++i) {
                    if (Mob* chick = spawn("chicken", p.x, p.y, p.z, false)) {
                        chick->growth = -24000;
                        chick->fitSize();
                    }
                }
            }
            if (p.kind == Projectile::Kind::EnderPearl && p.ownerId == -1 && host_.pearlLanded) host_.pearlLanded(p.x, p.y, p.z);
            if (p.kind == Projectile::Kind::XpBottle) {  // ThrownExperienceBottle.onHit: 3 to 11 experience, and a water bottle's splash
                const float pitch = random() * 0.1f + 0.9f;
                int points = 3 + randomInt(5);
                points += randomInt(5);
                if (host_.sound) host_.sound("entity.splash_potion.break", p.x, p.y, p.z, 1.0f, pitch, false);
                if (host_.splashPlayer) host_.splashPlayer("water", p.x, p.y, p.z, false, true);  // (as a lingering one: only its bits and swirl)
                if (host_.dropExperience) host_.dropExperience(points, p.x, p.y, p.z);
            }
        };
        // WindCharge / BreezeWindCharge.explode: the player's and a dispenser's charge, or a breeze's (it has an owner among the mobs).
        const auto windBurst = [&] {
            const bool thrown = p.ownerId <= 0 && !p.breezes;
            if (host_.sound) host_.sound(thrown ? "entity.wind_charge.wind_burst" : "entity.breeze.wind_burst", p.x, p.y, p.z, 1.0f, 1.0f, !thrown);
            if (host_.windBurst) host_.windBurst(p.x, p.y, p.z, thrown);
            p.age = 100000;
        };
        if (hitMob != 0 && p.kind == Projectile::Kind::WindCharge) {  // AbstractWindCharge.onHitEntity: 1, and the burst
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            static constexpr std::string_view kCalm[] = {"breeze", "skeleton", "bogged", "stray", "zombie", "husk", "spider", "cave_spider", "slime", "frostbite"};  // (#no_anger_from_wind_charge)
            if (const Mob* hit = find(hitMob)) unprovoked = std::find(std::begin(kCalm), std::end(kCalm), hit->species->id) != std::end(kCalm);
            (void)hurt(hitMob, 1.0f, p.x - p.vx / h, p.z - p.vz / h, 0.4f, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
            unprovoked = false;
            windBurst();
            continue;
        }
        if (hitMob != 0 && (p.kind == Projectile::Kind::Egg || p.kind == Projectile::Kind::EnderPearl || p.kind == Projectile::Kind::XpBottle)) {  // (a hit for nothing: the knock and its anger)
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            (void)hurt(hitMob, 0.0f, p.x - p.vx / h, p.z - p.vz / h, 0.4f, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
            thrownLanded();
            p.age = 100000;
            continue;
        }
        // IceBall: 1.3 times its speed, rounded up; whatever it meets, it breaks with a sound (and ThrowableBallProjectile's eight bits of itself).
        const auto iceBreaks = [&] {
            if (host_.sound) host_.sound("entity.ice_ball.break", p.x, p.y, p.z, 0.5f, 0.4f / (random() * 0.4f + 0.8f), false);
            if (host_.ballBits) host_.ballBits("ice_ball", p.x, p.y, p.z);
            p.age = 100000;
        };
        const auto iceDamage = [&] { return static_cast<float>(std::ceil(std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz) * 1.3)); };
        if (hitMob != 0 && p.kind == Projectile::Kind::IceBall) {
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            (void)hurt(hitMob, iceDamage(), p.x - p.vx / h, p.z - p.vz / h, 0.4f, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
            iceBreaks();
            continue;
        }
        if (hitMob != 0 && p.kind == Projectile::Kind::Snowball) {  // Snowball.onHitEntity: 3 to a blaze, nothing to the rest but the knock (and its anger)
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            Mob* hit = find(hitMob);
            if (hit != nullptr && std::string_view(hit->species->id) == "blaze") {
                (void)hurt(hitMob, 3.0f, p.x - p.vx / h, p.z - p.vz / h, 0.4f, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
            } else if (hit != nullptr) {
                push(hitMob, 0.4f, p.x - p.vx / h - hit->x, p.z - p.vz / h - hit->z);
                if (hit->species->kind != MobKind::Passive && !hit->tamed && p.ownerId > 0) hit->targetMob = p.ownerId;
            }
            p.age = 100000;
            continue;
        }
        if (hitMob != 0 && !p.item.isEmpty()) {  // ThrownTrident.onHitEntity: 8 (and impaling's 2.5 a level to sea creatures), its sound, and it bounces back off
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            const Mob* target = find(hitMob);
            const float impale = target != nullptr && sensitiveToImpaling(target->species->id) ? 2.5f * static_cast<float>(p.impaling) : 0.0f;
            const std::array<double, 3> at = target != nullptr ? std::array<double, 3>{target->x, target->y, target->z} : std::array<double, 3>{p.x, p.y, p.z};
            (void)hurt(hitMob, 8.0f + impale, p.x - p.vx / h, p.z - p.vz / h, 0.4f, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
            if (p.channeling && host_.channel) host_.channel(at[0], at[1], at[2], false);  // (channeling's post_attack)
            if (host_.sound) host_.sound("item.trident.hit", p.x, p.y, p.z, 1.0f, 1.0f, false);
            p.dealtDamage = true;
            p.vx *= -0.02;
            p.vy *= -0.2;
            p.vz *= -0.02;
            continue;
        }
        if (hitMob != 0) {  // AbstractArrow.onHitEntity: speed times damage, rounded up (and more for a critical one)
            if (p.pierce > 0) {  // (a piercing arrow: gone once it has been through pierce + 1 mobs)
                if (static_cast<int>(p.pierced.size()) >= p.pierce + 1) {
                    p.age = 100000;
                    continue;
                }
                p.pierced.push_back(hitMob);
            }
            const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
            int amount = static_cast<int>(std::ceil(speed * static_cast<double>(p.damage)));
            if (p.crit) amount += randomInt(amount / 2 + 2);
            const double h = std::max(1.0e-6, std::sqrt(p.vx * p.vx + p.vz * p.vz));
            igniting = p.flame;
            const bool landed = hurt(hitMob, static_cast<float>(amount), p.x - p.vx / h, p.z - p.vz / h, 0.4f + 0.6f * p.punch, p.ownerId == -1, false, p.ownerId > 0 ? p.ownerId : 0);
            igniting = false;
            if (const Mob* shotAt = find(hitMob); p.ownerId == -1 && shotAt != nullptr && shotAt->dead() && landed) {  // (KilledByArrowTrigger: what this arrow has killed so far)
                p.killed.push_back(shotAt->species->id);
                tell("killed_by_arrow", *shotAt);
            }
            if (landed) {  // Arrow / SpectralArrow.doPostHurtEffects: a tipped arrow's potion for an eighth of its time, its own effect whole
                if (!p.potion.empty()) potionOnMob(hitMob, p.potion, 0.125, 1.0, false, p.ownerId == -1);
                if (!p.effect.id.empty()) (void)addEffect(hitMob, p.effect, 1.0f, p.ownerId == -1);
            }
            if (p.flame) {
                if (Mob* burning = find(hitMob)) burning->burn = std::max(burning->burn, 100);
            }
            if (host_.sound) host_.sound(p.crossbow ? "item.crossbow.hit" : "entity.arrow.hit", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
            if (p.pierce <= 0) p.age = 100000;
            continue;
        }
        // The player: the arrow's point within the box (a little larger than it).
        const double hw = static_cast<double>(in.playerWidth) / 2.0 + 0.2;
        const bool inPlayer = std::abs(p.x - in.player[0]) < hw && std::abs(p.z - in.player[2]) < hw && p.y > in.player[1] - 0.2 &&
                              p.y < in.player[1] + static_cast<double>(in.playerHeight) + 0.2;
        if (p.ownerId == -1 && !inPlayer) p.leftOwner = true;  // (the player's own shot cannot hit them until it has left them)
        if (p.kind == Projectile::Kind::Potion) {
            int directMob = 0;
            for (const Mob& m : mobs_) {
                if (m.dead() || (m.id == p.ownerId && !p.leftOwner)) continue;
                const double half = static_cast<double>(m.width) / 2.0 + 0.2;
                if (std::abs(p.x - m.x) < half && std::abs(p.z - m.z) < half && p.y > m.y - 0.2 && p.y < m.y + static_cast<double>(m.height) + 0.2) {
                    directMob = m.id;
                    break;
                }
            }
            if (p.ownerId != -1) {
                bool clear = true;  // (a witch's own potion leaves her before it can break on her)
                if (const Mob* o = find(p.ownerId)) clear = std::abs(p.x - o->x) > static_cast<double>(o->width) || p.y > o->y + static_cast<double>(o->height) + 0.5;
                if (clear) p.leftOwner = true;
            }
            const bool onPlayer = inPlayer && (p.ownerId != -1 || p.leftOwner);
            if (hitBlock || directMob != 0 || onPlayer) {
                splash(p, directMob, onPlayer, in);
                p.age = 100000;
                continue;
            }
            const bool wet = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater);
            const double drag = wet ? 0.8 : 0.99;
            p.vx *= drag;
            p.vy = p.vy * drag - 0.05;
            p.vz *= drag;
            continue;
        }
        if (in.playerTargetable && (p.ownerId != -1 || p.leftOwner)) {
            if (inPlayer) {
                if (p.kind == Projectile::Kind::Arrow) {
                    const double speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                    const float amount = static_cast<float>(std::ceil(speed * static_cast<double>(p.damage)));
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(amount, in.difficulty), p.x - p.vx, p.z - p.vz, 0.1f);
                    if (!p.potion.empty() && host_.potionOnPlayer) host_.potionOnPlayer(p.potion, 0.125f, 1.0f);
                    if (!p.effect.id.empty() && host_.effectOnPlayer) host_.effectOnPlayer(p.effect.id, p.effect.amplifier, p.effect.duration);
                    p.age = 100000;  // (gone)
                    if (host_.sound) host_.sound("entity.arrow.hit_player", in.player[0], in.player[1], in.player[2], 1.0f, 1.0f, true);
                    continue;
                } else if (p.kind == Projectile::Kind::LlamaSpit) {
                    if (host_.hurtPlayer) host_.hurtPlayer(1.0f, p.x - p.vx, p.z - p.vz, 0.4f);
                    p.age = 100000;
                    continue;
                } else if (p.kind == Projectile::Kind::IceBall) {
                    if (host_.hurtPlayer) host_.hurtPlayer(p.ownerId > 0 ? scaleForDifficulty(iceDamage(), in.difficulty) : iceDamage(), p.x - p.vx, p.z - p.vz, 0.4f);
                    iceBreaks();
                    continue;
                } else if (p.kind == Projectile::Kind::SmallFireball) {
                    if (host_.hurtPlayer) host_.hurtPlayer(scaleForDifficulty(p.damage, in.difficulty), p.x - p.vx, p.z - p.vz, 0.2f);
                    if (host_.burnPlayer) host_.burnPlayer(100);
                    p.age = 100000;
                    continue;
                } else if (p.kind == Projectile::Kind::DragonFireball) {  // DragonFireball.onHit: no blast, a cloud of dragon's breath
                    addCloud("dragon_breath", p.x, in.player[1], p.z);
                    if (host_.sound) host_.sound("entity.dragon_fireball.explode", p.x, p.y, p.z, 1.0f, 1.0f, true);
                    p.age = 100000;
                    continue;
                } else if (p.kind == Projectile::Kind::WindCharge) {  // BreezeWindCharge: 1, and the burst throws the player
                    if (host_.hurtPlayer) host_.hurtPlayer(1.0f, p.x - p.vx * 3.0, p.z - p.vz * 3.0, 1.2f);
                    windBurst();
                    continue;
                } else if (p.kind == Projectile::Kind::WitherSkull) {  // WitherSkull.onHitEntity: 8, and wither (10 s, 40 on hard)
                    if (host_.hurtPlayer) host_.hurtPlayer(p.damage, p.x - p.vx, p.z - p.vz, 0.0f);
                    if (host_.effectOnPlayer && in.difficulty >= 2) host_.effectOnPlayer("wither", 1, in.difficulty >= 3 ? 800 : 200);
                    hitBlock = true;  // (and the blast)
                } else if (p.kind == Projectile::Kind::Snowball) {  // (#knocks_back_players_even_with_zero_damage: the push of a hit that does no harm)
                    if (host_.hurtPlayer) host_.hurtPlayer(0.0f, p.x - p.vx, p.z - p.vz, 0.4f);
                    hitBlock = true;
                } else {
                    hitBlock = true;  // a ghast's fireball goes off on the player
                }
            }
        }
        if (hitBlock) {
            if (p.kind == Projectile::Kind::Arrow) {
                p.stuck = 1;
                const double vx = p.vx, vy = p.vy, vz = p.vz;
                // AbstractArrow.onHitBlock: at the face, 0.05 back out of it on each axis it moved on; it stops, and is no critical one any more.
                const auto back = [](double v) { return v > 0.0 ? 0.05 : v < 0.0 ? -0.05 : 0.0; };
                p.x += vx / steps * hitAt - back(vx);
                p.y += vy / steps * hitAt - back(vy);
                p.z += vz / steps * hitAt - back(vz);
                p.vx = p.vy = p.vz = 0.0;
                p.crit = false;
                p.pierce = 0;
                p.pierced.clear();
                if (!p.item.isEmpty()) {
                    if (host_.sound) host_.sound("item.trident.hit_ground", p.x, p.y, p.z, 1.0f, 1.0f, false);
                    if (p.channeling && !p.dealtDamage && host_.channel) {  // (channeling's hit_block: the block in front of where it stuck)
                        host_.channel(p.cell[0] + 0.5, p.cell[1] + 0.5, p.cell[2] + 0.5, true);
                    }
                } else if (host_.sound) {
                    host_.sound(p.crossbow ? "item.crossbow.hit" : "entity.arrow.hit", p.x, p.y, p.z, 1.0f, 1.2f / (random() * 0.2f + 0.9f), true);
                }
            } else if (p.kind == Projectile::Kind::DragonFireball) {
                addCloud("dragon_breath", p.x, p.y, p.z);
                if (host_.sound) host_.sound("entity.dragon_fireball.explode", p.x, p.y, p.z, 1.0f, 1.0f, true);
                p.age = 100000;
            } else if (p.kind == Projectile::Kind::Egg || p.kind == Projectile::Kind::EnderPearl || p.kind == Projectile::Kind::XpBottle) {
                thrownLanded();
                p.age = 100000;
            } else if (p.kind == Projectile::Kind::IceBall) {
                iceBreaks();
            } else if (p.kind == Projectile::Kind::WindCharge) {  // (a burst on a block: no damage to it; what is near is thrown, doors and levers are worked)
                // (AbstractWindCharge.onHitBlock: a quarter of a block out of the face; here back along its flight, from where it met the block)
                const double back = hitAt - 0.25 / std::max(1.0e-6, travel / steps);
                p.x += p.vx / steps * back, p.y += p.vy / steps * back, p.z += p.vz / steps * back;
                windBurst();
            } else if (p.kind == Projectile::Kind::WitherSkull && p.crit && host_.dangerousSkullBlast) {
                host_.dangerousSkullBlast(p.x, p.y, p.z, griefing_);
                p.age = 100000;
            } else if (p.kind == Projectile::Kind::LargeFireball || p.kind == Projectile::Kind::WitherSkull) {
                if (host_.explode) host_.explode(p.x, p.y, p.z, 1.0f, griefing_, false);
                p.age = 100000;
            } else {
                p.age = 100000;  // (a small fireball sets fire to what it hits: no fire is lit yet)
            }
            continue;
        }
        if (p.kind == Projectile::Kind::LlamaSpit) {  // LlamaSpit.tick: drag 0.99, gravity 0.06
            p.vx *= 0.99;
            p.vy = p.vy * 0.99 - 0.06;
            p.vz *= 0.99;
        }
        if (p.kind == Projectile::Kind::Snowball || p.kind == Projectile::Kind::IceBall || p.kind == Projectile::Kind::Egg || p.kind == Projectile::Kind::EnderPearl) {  // ThrowableProjectile: gravity 0.03, drag 0.99 (0.8 in water)
            const double drag = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater) ? 0.8 : 0.99;
            p.vx *= drag;
            p.vy = p.vy * drag - 0.03;
            p.vz *= drag;
        }
        if (p.kind == Projectile::Kind::XpBottle) {  // (ThrownExperienceBottle.getDefaultGravity: 0.07)
            const double drag = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater) ? 0.8 : 0.99;
            p.vx *= drag;
            p.vy = p.vy * drag - 0.07;
            p.vz *= drag;
        }
        if (p.kind == Projectile::Kind::Arrow) {
            const bool wet = blockRegistry().state(level.block(fl(p.x), fl(p.y), fl(p.z))).has(kStateWater);
            const double drag = wet && p.item.isEmpty() ? 0.6 : 0.99;  // (ThrownTrident.getWaterInertia: 0.99)
            p.vx *= drag;
            p.vy = p.vy * drag - 0.05;
            p.vz *= drag;
        }
    }
    shots_.erase(std::remove_if(shots_.begin(), shots_.end(),
                                [](const Projectile& p) {
                                    if (!p.item.isEmpty() && p.pickup) return p.age >= 10000;  // (the player's own trident stays: ThrownTrident.tickDespawn)
                                    if (p.kind == Projectile::Kind::Arrow) return p.age >= 10000 || p.stuck > 1200 || p.y < kMinY - 64;  // (AbstractArrow.tickDespawn: a minute in the ground)
                                    return p.age > 600;
                                }),
                 shots_.end());
}

// ---------------------------------------------------------------------------------------------------------------

// SkeletonHorse.aiStep and SkeletonTrapGoal: the horse lightning left waits fifteen minutes; a player within ten blocks brings a harmless
// bolt and three more horses, a skeleton with an iron helmet and enchanted gear on each.
void Mobs::tickTraps(const MobTick& in) {
    std::vector<int> sprung;
    for (Mob& m : mobs_) {
        if (!m.trap || m.dead()) continue;
        if (++m.trapTime > 18000) {
            m.health = 0.0f;
            m.deathTime = 100;
            continue;
        }
        const double dx = in.player[0] - m.x, dy = in.player[1] - m.y, dz = in.player[2] - m.z;
        if (in.playerPushable && dx * dx + dy * dy + dz * dz < 100.0) sprung.push_back(m.id);
    }
    for (const int first : sprung) {
        const Mob at = *find(first);
        if (host_.trapBolt) host_.trapBolt(at.x, at.y, at.z);
        for (int i = 0; i < 4; ++i) {
            const Mob* made = i == 0 ? find(first) : spawn("skeleton_horse", at.x, at.y, at.z, true);
            if (made == nullptr) continue;
            const int horseId = made->id;
            const Mob* rider = spawn("skeleton", at.x, at.y, at.z, true);
            const int riderId = rider != nullptr ? rider->id : 0;
            Mob* horse = find(horseId);  // (looked for again: a spawn may move the list)
            horse->trap = false;
            horse->horseTamed = horse->persistent = true;
            horse->growth = 0;
            horse->passenger = riderId;
            if (i != 0) {
                horse->invulnerable = 60;
                horse->vx += static_cast<double>(random() - random()) * 1.1485;
                horse->vz += static_cast<double>(random() - random()) * 1.1485;
            }
            if (Mob* s = find(riderId); s != nullptr) {
                s->vehicle = horseId;
                s->invulnerable = 60;
                if (s->armor[0].empty()) s->armor[0] = "iron_helmet";
                enchantSpawnGear(*s, true);
            }
        }
    }
}

// ponytail: the game's cat hops to a spot within five blocks first; here the present lies where the cat is.
void Mobs::morningGifts(const Level& level) {
    for (Mob& m : mobs_) {
        if (m.dead() || m.bedTicks == 0 || random() >= 0.7f) continue;
        const int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
        const int x = bx + randomInt(11) - 5, y = by + randomInt(5) - 2, z = bz + randomInt(11) - 5;
        for (int down = 0; down < 16 && level.isLoaded(x, z); ++down) {  // (randomTeleport: down to the first floor, and only where it has room and no water)
            const auto free = [&](int at) { return !mobBlocks(level.block(x, at, z)) && blockRegistry().state(level.block(x, at, z)).fluidLevel < 0; };
            if (mobBlocks(level.block(x, y - down - 1, z))) {
                const std::string& floor = blockRegistry().type(level.block(x, y - down - 1, z)).name;
                if (free(y - down) && !floor.ends_with("_leaves") && !floor.ends_with("_bed")) m.x = m.xo = x + 0.5, m.y = m.yo = y - down, m.z = m.zo = z + 0.5;
                break;
            }
        }
        const double turn = static_cast<double>(m.bodyYaw) / static_cast<double>(kDegrees);
        if (host_.dropLoot) host_.dropLoot("gameplay/cat_morning_gift", fl(m.x) - std::sin(turn), fl(m.y), fl(m.z) + std::cos(turn));
        m.bedTicks = 0;
        m.lying = false;
    }
}

// Splitscreen: whom each mob has to do with. The one who rides it, owns it or leads it; the one it is after while they are there; else the nearer.
void Mobs::chooseSeats(const MobTick& first, const MobTick& second) {
    const auto far = [](const Mob& m, const MobTick& p) {
        const double dx = m.x - p.player[0], dy = m.y - p.player[1], dz = m.z - p.player[2];
        return dx * dx + dy * dy + dz * dz + (p.playerThere ? 0.0 : 1.0e9);
    };
    for (Mob& m : mobs_) {
        if (first.mount == m.id || first.trading == m.id) { m.seat = 0; continue; }
        if (second.mount == m.id || second.trading == m.id) { m.seat = 1; continue; }
        if (m.tamed || m.leash == 1) continue;
        const MobTick& now = m.seat == 0 ? first : second;
        if ((m.target != 0 || m.angry > 0) && now.playerTargetable && far(m, now) < 40.0 * 40.0) continue;
        m.seat = far(m, second) < far(m, first) ? 1 : 0;
    }
}

void Mobs::tick(const MobTick& in, const MobTick* second) {
    if (in.level == nullptr) return;
    difficulty_ = in.difficulty;
    griefing_ = in.mobGriefing;
    universalAnger_ = in.universalAnger;
    maxCramming_ = in.maxCramming;
    dayTime_ = in.dayTime;
    const auto from = [this](const MobTick& who) {
        playerAt_ = who.player;
        aim_ = {who.player[0], who.playerEyeY, who.player[2], who.playerLook[0], who.playerLook[1], who.playerLook[2], who.player[1]};
        now_ = &who;
    };
    from(in);
    struct Both {  // (whatever is thrown in between)
        Mobs& mobs;
        ~Both() { mobs.first_ = mobs.second_ = nullptr; }
    } const both{*this};
    first_ = &in, second_ = second;
    std::vector<std::uint8_t> whose;  // (chosen before any has its turn: each has one)
    if (second != nullptr) {
        chooseSeats(in, *second);
        whose.reserve(mobs_.size());
        for (const Mob& m : mobs_) whose.push_back(m.seat);
    }
    ++tickCount_;
    pathBudget_ = 3;
    spots_.clear();
    solid_.clear();
    const auto spotOf = [](const Mob& m) { return Spot{static_cast<float>(m.x), static_cast<float>(m.z), (m.size > 0 || m.peek > 0.0f ? 1.0f : 0.05f) + m.width / 2.0f}; };
    for (std::size_t i = 0; i < mobs_.size(); ++i) {
        const Mob& m = mobs_[i];
        spots_.push_back(spotOf(m));
        if ((m.species->traits & kMobBoat) != 0 || ((m.species->traits & kMobFlies) != 0 && std::string_view(m.species->id) == "happy_ghast") || std::string_view(m.species->id) == "shulker") solid_.push_back(static_cast<int>(i));
    }
    {
    const SlowPart slow("mobs: each");
    const MobTick& everyone = in;
    for (int turn = 0; turn < (second != nullptr ? 2 : 1); ++turn) {
    const MobTick& in = turn == 0 ? everyone : *second;  // (one player's mobs after the other's: the session changes seats twice a tick, not for every mob)
    if (second != nullptr) from(in), turnTo(turn);
    for (std::size_t i = 0; i < spots_.size() && i < mobs_.size(); ++i) {
        if (!whose.empty() && whose[i] != turn) continue;
        Mob& m = mobs_[i];
        const int mcx = chunkOf(fl(m.x));
        const int mcz = chunkOf(fl(m.z));
        // (the Ender Dragon is never frozen: the game's fight drives it wherever it is, it flies through blocks, and at a short render
        // distance it spent most of its circle frozen, silent and still)
        const bool dragon = (m.species->traits & kMobDragon) != 0;
        if (!dragon && in.isChunkRendered && !in.isChunkRendered(mcx, mcz)) continue;
        if (!dragon && !in.level->isLoaded(fl(m.x), fl(m.z))) continue;  // (frozen where nothing is loaded)
        const double dx = m.x - in.player[0], dz = m.z - in.player[2];
        const double maxRenderDist = in.renderDistance > 0 ? static_cast<double>(in.renderDistance) * 16.0 : 128.0;
        if (!dragon && dx * dx + dz * dz > maxRenderDist * maxRenderDist && m.species->kind != MobKind::Passive) continue;
        attacker_ = m.id;
        tickMob(m, in);
        spots_[i] = spotOf(m);
        if ((m.species->traits & (kMobCart | kMobBoat)) != 0) vehicleMeets(m);
        else pushFrom(i);
        attacker_ = 0;
    }
    }
    if (second != nullptr) from(in), turnTo(0);
    }
    for (Mob& r : mobs_) {  // a rider sits on its mount (Entity.positionRider), or is off when either is gone
        if (r.vehicle == 0) continue;
        Mob* v = find(r.vehicle);
        if (v == nullptr || v->dead() || r.dead()) {
            if (v != nullptr) leaveSeat(*v, r.id);
            r.vehicle = 0;
            continue;
        }
        // the mount's passenger point, less how far the rider's own kind hangs below it (a zombie's or a skeleton's 0.7)
        const std::string_view mount = v->species->id;
        const bool second = v->passenger2 == r.id;
        r.x = v->x;
        r.y = v->y + seatHeight(*v) - static_cast<double>(sizeOf(r).hang);
        r.z = v->z;
        if (const double ahead = seatAhead(*v), yaw = static_cast<double>(v->yaw) / static_cast<double>(kDegrees); ahead != 0.0) r.x -= std::sin(yaw) * ahead, r.z += std::cos(yaw) * ahead;
        if (v->boat) {  // (behind the player when they paddle it)
            const bool behind = in.mount == v->id || (second_ != nullptr && second_->mount == v->id);
            const auto at = v->boat->seat(mount.find("raft") != std::string_view::npos, behind || second ? 1 : 0, behind || v->passenger2 != 0 ? 2 : 1);
            r.x = at[0], r.z = at[2];
        } else if (camelKind(mount)) {  // (Camel.getPassengerAttachmentPoint: the first over its forelegs, the second behind the hump)
            const double ahead = (second ? -0.7 : 0.5) + (v->passenger2 != 0 && r.species->kind == MobKind::Passive ? 0.2 : 0.0), yaw = static_cast<double>(v->yaw) / static_cast<double>(kDegrees);
            r.x -= std::sin(yaw) * ahead, r.z += std::cos(yaw) * ahead;
        }
        r.vx = r.vy = r.vz = 0.0;
        r.fallDistance = 0.0;
    }
    std::optional<SlowPart> rest(std::in_place, "mobs: crowds, shots, going");
    if (second != nullptr) {
        now_ = second;
        pushFromPlayer();
        now_ = &in;
    }
    pushFromPlayer();
    now_ = nullptr;
    rollCubes(in);
    tickTraps(in);
    tickShots(in);
    tickClouds(in);
    for (const Pending& p : pending_) {
        if (Mob* made = spawn(p.type, p.x, p.y, p.z, true)) {
            made->persistent = std::string_view(made->species->id).ends_with("_golem");  // (golems never despawn)
            made->targetMob = p.targetMob;
            if (p.setUp) p.setUp(*made);
        }
    }
    pending_.clear();
    for (Mob& child : splits_) {  // (the slimes split this tick join now: the list could not grow while it was walked)
        child.id = nextId_++;
        mobs_.push_back(std::move(child));
    }
    splits_.clear();
    despawn(in);
    if (host_.mobParticles) {  // LivingEntity.tickDeath: at 20 ticks the poof (entity event 60), then it is removed (those gone at once: none)
        for (const Mob& m : mobs_)
            if (m.dead() && m.deathTime == 20 && (m.species->traits & kMobDragon) == 0) host_.mobParticles("poof", m, 20);
    }
    mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), [](const Mob& m) { return m.dead() && m.deathTime >= ((m.species->traits & kMobDragon) != 0 ? 200 : 20); }), mobs_.end());
    if (in.difficulty == 0) {  // peaceful: the hostile ones are gone
        mobs_.erase(std::remove_if(mobs_.begin(), mobs_.end(), [](const Mob& m) { return m.species->kind == MobKind::Hostile; }), mobs_.end());
    }
    rest.reset();
    // ponytail: round each player by turns, so what comes by itself is at half the pace round either when they are far apart.
    { const SlowPart slow("mobs: spawning"); naturalSpawning(second != nullptr && tickCount_ % 2 != 0 ? *second : in); }
    { const SlowPart slow("mobs: chunks' own"); populateChunks(second != nullptr && tickCount_ / 10 % 2 != 0 ? *second : in); }
}

// ---------------------------------------------------------------------------------------------------------------
// Saving

NbtTag Mobs::listToNbt(const std::vector<const Mob*>& mobs) {
    std::vector<NbtTag> list;
    const auto dbl = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Double;
        t.real = v;
        return t;
    };
    const auto flt = [](double v) {
        NbtTag t;
        t.type = NbtTag::Type::Float;
        t.real = v;
        return t;
    };
    for (const Mob* one : mobs) {
        const Mob& m = *one;
        NbtTag t = NbtTag::compound();
        t.put("id", NbtTag::ofString(m.species->id));
        t.put("x", dbl(m.x)).put("y", dbl(m.y)).put("z", dbl(m.z));
        t.put("yaw", flt(static_cast<double>(m.yaw)));
        t.put("health", flt(static_cast<double>(m.health)));
        if (m.growth != 0) t.put("growth", NbtTag::ofInteger(NbtTag::Type::Int, m.growth));
        if (m.ageLocked) t.put("AgeLocked", NbtTag::ofBool(true));
        if (m.patrolTo) t.put("patrolX", NbtTag::ofInteger(NbtTag::Type::Int, (*m.patrolTo)[0])).put("patrolZ", NbtTag::ofInteger(NbtTag::Type::Int, (*m.patrolTo)[1]));
        if (m.sheared) t.put("sheared", NbtTag::ofBool(true));
        if (m.weather != 0) t.put("weather", NbtTag::ofInteger(NbtTag::Type::Int, m.weather));
        if (m.weatherTicks != -1) t.put("weatherTicks", NbtTag::ofInteger(NbtTag::Type::Int, m.weatherTicks));
        if (m.weatherSeen > 0) t.put("weatherSeen", NbtTag::ofInteger(NbtTag::Type::Long, m.weatherSeen));
        if (m.poppy) t.put("poppy", NbtTag::ofBool(true));
        if (m.camelSits) t.put("camelSits", NbtTag::ofBool(true));
        if (m.lastRestock > 0) t.put("LastRestock", NbtTag::ofInteger(NbtTag::Type::Long, m.lastRestock)).put("RestocksToday", NbtTag::ofInteger(NbtTag::Type::Int, m.restocksToday));
        if (m.respawned) t.put("respawned", NbtTag::ofBool(true));
        if (m.despawnDelay > 0) t.put("despawnDelay", NbtTag::ofInteger(NbtTag::Type::Int, m.despawnDelay));
        if (m.size > 0) t.put("size", NbtTag::ofInteger(NbtTag::Type::Int, m.size));
        if (m.phantomSize > 0) t.put("phantomSize", NbtTag::ofInteger(NbtTag::Type::Int, m.phantomSize));
        {
            std::vector<NbtTag> gear;
            for (const std::string& g : {m.armor[0], m.armor[1], m.armor[2], m.armor[3], m.mainHand}) gear.push_back(NbtTag::ofString(g));
            t.put("gear", NbtTag::ofList(std::move(gear)));
            std::vector<NbtTag> parts;
            for (std::size_t g = 0; g < 6; ++g) parts.push_back(NbtTag::ofString(gearComponentsOf(m, g)));
            if (std::any_of(parts.begin(), parts.end(), [](const NbtTag& p) { return !p.text.empty(); })) t.put("gearComponents", NbtTag::ofList(std::move(parts)));
            if (!m.offHand.empty()) t.put("offHand", NbtTag::ofString(m.offHand));
            std::vector<NbtTag> wear;
            for (std::size_t g = 0; g < 6; ++g) wear.push_back(NbtTag::ofInteger(NbtTag::Type::Int, m.gearComponents[g].first == gearName(m, g) ? m.gearComponents[g].damage : 0));
            if (std::any_of(wear.begin(), wear.end(), [](const NbtTag& w) { return w.integer != 0; })) t.put("gearWear", NbtTag::ofList(std::move(wear)));
            if (m.showArms) t.put("ShowArms", NbtTag::ofBool(true));
            if (m.canPickUpLoot) t.put("canPickUpLoot", NbtTag::ofBool(true));
            if (m.tamed) t.put("tamed", NbtTag::ofBool(true)).put("sitting", NbtTag::ofBool(m.sitting));
            if (m.saddled) t.put("saddled", NbtTag::ofBool(true));
            if (m.captain) t.put("captain", NbtTag::ofBool(true));
            if (m.inRaid) t.put("inRaid", NbtTag::ofBool(true));
            if (m.anger > 0) t.put("anger", NbtTag::ofInteger(NbtTag::Type::Int, m.anger));
            t.put("uuid", NbtTag::ofInteger(NbtTag::Type::Long, static_cast<std::int64_t>(m.uuid)));
            if (!m.customName.empty()) t.put("name", NbtTag::ofString(m.customName)).put("nameVisible", NbtTag::ofBool(m.customNameVisible));
            if (m.noAi) t.put("noAi", NbtTag::ofBool(true));
            if (!m.origin.empty()) {
                NbtTag packed;
                packed.type = NbtTag::Type::ByteArray;
                packed.numbers.assign(m.origin.begin(), m.origin.end());
                t.put("origin", std::move(packed));
            }
            if (!m.tags.empty()) {
                std::vector<NbtTag> tags;
                for (const std::string& tag : m.tags) tags.push_back(NbtTag::ofString(tag));
                t.put("Tags", NbtTag::ofList(std::move(tags)));
            }
            if (m.vehicle != 0) {  // (the mount's place among the saved mobs)
                int at = 0;
                for (const Mob* o : mobs) {
                    if (o->id == m.vehicle) {
                        t.put("rides", NbtTag::ofInteger(NbtTag::Type::Int, at));
                        break;
                    }
                    ++at;
                }
            }
            if (m.horseTamed) t.put("horseTamed", NbtTag::ofBool(true));
            if (m.temper != 0) t.put("temper", NbtTag::ofInteger(NbtTag::Type::Int, m.temper));
            if (m.rideSpeed > 0.0f) t.put("rideSpeed", flt(static_cast<double>(m.rideSpeed))).put("rideJump", flt(static_cast<double>(m.rideJump)));
            if (m.maxHealth > 0.0f) t.put("maxHealth", flt(static_cast<double>(m.maxHealth)));
            if (horseFamily(m.species->id)) t.put("Variant", NbtTag::ofInteger(NbtTag::Type::Int, m.coat)).put("Strength", NbtTag::ofInteger(NbtTag::Type::Int, m.strength));
            if (!m.body.isEmpty()) t.put("body", stackToNbt(m.body));
            if (m.collar != 14) t.put("collar", NbtTag::ofInteger(NbtTag::Type::Int, m.collar));
            if (m.trap) t.put("trap", NbtTag::ofBool(true)).put("trapTime", NbtTag::ofInteger(NbtTag::Type::Int, m.trapTime));
            if (!m.carried.isEmpty()) t.put("carried", stackToNbt(m.carried));
            if (m.chested) t.put("ChestedHorse", NbtTag::ofBool(true));
            if (m.leash != 0) {
                t.put("leash", NbtTag::ofInteger(NbtTag::Type::Int, m.leash));
                if (m.leash == 3) {  // (the holder's place among the saved mobs, as for a mount)
                    int at = 0;
                    for (const Mob* o : mobs) {
                        if (o->id == m.leashHolder) {
                            t.put("leashHolderAt", NbtTag::ofInteger(NbtTag::Type::Int, at));
                            break;
                        }
                        ++at;
                    }
                }
                t.put("knotX", NbtTag::ofInteger(NbtTag::Type::Int, m.knot[0])).put("knotY", NbtTag::ofInteger(NbtTag::Type::Int, m.knot[1])).put("knotZ", NbtTag::ofInteger(NbtTag::Type::Int, m.knot[2]));
            }
            int kept = 0;
            for (std::size_t i = 0; i < 5; ++i) kept |= m.keepsGear[i] ? 1 << i : 0;
            if (m.lentGear) kept |= 32;
            if (m.keepsGear[5]) kept |= 64;
            if (kept != 0) t.put("keepsGear", NbtTag::ofInteger(NbtTag::Type::Int, kept));
        }
        if (const std::string_view k = m.species->id; k == "pig" || k == "cow" || k == "chicken" || k == "wolf" || k == "cat" || k == "mooshroom" || k == "frog" || k == "fox" || k == "axolotl" || k == "panda" || k == "parrot" || k == "tropical_fish") t.put("variant", NbtTag::ofString(m.variant));
        if (!m.voice.empty()) t.put("sound_variant", NbtTag::ofString("minecraft:" + m.voice));
        if (std::string_view(m.species->id) == "panda") t.put("hiddenGene", NbtTag::ofString(m.hiddenGene));
        if (m.horns != 3) t.put("horns", NbtTag::ofInteger(NbtTag::Type::Int, m.horns));
        if (m.screaming) t.put("screaming", NbtTag::ofInteger(NbtTag::Type::Byte, 1));
        if (m.hasEgg) t.put("hasEgg", NbtTag::ofInteger(NbtTag::Type::Byte, 1));
        if (std::string_view(m.species->id) == "bee") {
            if (m.hive) {
                NbtTag h;
                h.type = NbtTag::Type::IntArray;
                h.numbers = {(*m.hive)[0], (*m.hive)[1], (*m.hive)[2]};
                t.put("hive_pos", std::move(h));
            }
            if (m.savedFlower) {
                NbtTag f;
                f.type = NbtTag::Type::IntArray;
                f.numbers = {(*m.savedFlower)[0], (*m.savedFlower)[1], (*m.savedFlower)[2]};
                t.put("flower_pos", std::move(f));
            }
            t.put("inHive", NbtTag::ofInteger(NbtTag::Type::Int, m.inHive)).put("hiveStay", NbtTag::ofInteger(NbtTag::Type::Int, m.hiveStay));
            t.put("HasNectar", NbtTag::ofBool(m.nectar)).put("HasStung", NbtTag::ofBool(m.stung));
        }
        if (m.shoulder != 0) t.put("shoulder", NbtTag::ofInteger(NbtTag::Type::Int, m.shoulder));  // ponytail: the game keeps it in the player's data; here it stays with the world's mobs
        if (m.home && std::string_view(m.species->id) == "turtle") {
            NbtTag h;
            h.type = NbtTag::Type::IntArray;
            h.numbers = {(*m.home)[0], (*m.home)[1], (*m.home)[2]};
            t.put("homePos", std::move(h));
        }
        if (m.charged) t.put("powered", NbtTag::ofInteger(NbtTag::Type::Byte, 1));
        if (m.ignited) t.put("ignited", NbtTag::ofInteger(NbtTag::Type::Byte, 1));
        if (m.color != 0) t.put("Color", NbtTag::ofInteger(NbtTag::Type::Byte, m.color));
        if (m.attach != 0) t.put("AttachFace", NbtTag::ofInteger(NbtTag::Type::Byte, m.attach));
        if (m.breaksDoors) t.put("canBreakDoors", NbtTag::ofInteger(NbtTag::Type::Byte, 1));
        if (!m.profession.empty() || !m.trades.empty() || std::string_view(m.species->id) == "villager" || std::string_view(m.species->id) == "zombie_villager") {
            t.put("profession", NbtTag::ofString(m.profession)).put("variant", NbtTag::ofString(m.variant));
            t.put("level", NbtTag::ofInteger(NbtTag::Type::Int, m.villagerLevel)).put("xp", NbtTag::ofInteger(NbtTag::Type::Int, m.villagerXp));
            std::vector<NbtTag> offers;
            const auto stack = [](const ItemStack& s) { return s.isEmpty() ? NbtTag::compound() : stackToNbt(s); };
            for (const net::TradeOffer& o : m.trades) {
                NbtTag e = NbtTag::compound();
                e.put("buy", stack(o.costA)).put("buyB", stack(o.costB)).put("sell", stack(o.result));
                e.put("uses", NbtTag::ofInteger(NbtTag::Type::Int, o.uses)).put("maxUses", NbtTag::ofInteger(NbtTag::Type::Int, o.maxUses));
                e.put("xp", NbtTag::ofInteger(NbtTag::Type::Int, o.xp)).put("demand", NbtTag::ofInteger(NbtTag::Type::Int, o.demand));
                e.put("priceMultiplier", flt(static_cast<double>(o.priceMultiplier)));
                offers.push_back(std::move(e));
            }
            t.put("offers", NbtTag::ofList(std::move(offers)));
            if (m.jobSite) {
                NbtTag site;
                site.type = NbtTag::Type::IntArray;
                site.numbers = {(*m.jobSite)[0], (*m.jobSite)[1], (*m.jobSite)[2]};
                t.put("jobSite", std::move(site));
            }
            const auto ints = [](std::initializer_list<int> v) {
                NbtTag a;
                a.type = NbtTag::Type::IntArray;
                for (int x : v) a.numbers.push_back(x);
                return a;
            };
            t.put("gossip", ints({m.gossip[0], m.gossip[1], m.gossip[2], m.gossip[3], m.gossip[4]}));
            t.put("food", ints({m.food[0], m.food[1], m.food[2], m.food[3], m.foodLevel, m.farmItems[0], m.farmItems[1], m.farmItems[2], m.farmItems[3], m.farmItems[4], m.farmItems[5]}));
            if (m.home) t.put("home", ints({(*m.home)[0], (*m.home)[1], (*m.home)[2]}));
            if (m.meetingPoint) t.put("meetingPoint", ints({(*m.meetingPoint)[0], (*m.meetingPoint)[1], (*m.meetingPoint)[2]}));
            if (m.sleeping) t.put("sleeping", NbtTag::ofBool(true));
            if (m.conversion > 0) t.put("conversion", NbtTag::ofInteger(NbtTag::Type::Int, m.conversion));
            if (m.zombify > 0) t.put("zombify", NbtTag::ofInteger(NbtTag::Type::Int, m.zombify));
            if (m.weakness > 0) t.put("weakness", NbtTag::ofInteger(NbtTag::Type::Int, m.weakness));
        }
        t.put("persistent", NbtTag::ofBool(m.persistent));
        t.put("burn", NbtTag::ofInteger(NbtTag::Type::Int, m.burn));
        if (!m.effects.all().empty()) t.put("active_effects", m.effects.toNbt());
        t.put("angry", NbtTag::ofInteger(NbtTag::Type::Int, m.angry));
        if (m.cartItems) {
            std::vector<NbtTag> items;
            for (int i = 0; i < m.cartItems->size(); ++i) {
                if (m.cartItems->item(i).isEmpty()) continue;
                NbtTag e = stackToNbt(m.cartItems->item(i));
                e.put("Slot", NbtTag::ofInteger(NbtTag::Type::Int, i));
                items.push_back(std::move(e));
            }
            if (!items.empty()) t.put("Items", NbtTag::ofList(std::move(items)));
        }
        if (m.cartFuse >= 0) t.put("fuse", NbtTag::ofInteger(NbtTag::Type::Int, m.cartFuse));
        if (m.cartFuel > 0) t.put("fuel", NbtTag::ofInteger(NbtTag::Type::Int, m.cartFuel)).put("pushX", dbl(m.pushX)).put("pushZ", dbl(m.pushZ));
        if (m.portalWait > 0) t.put("PortalCooldown", NbtTag::ofInteger(NbtTag::Type::Int, m.portalWait));
        if (m.hopperLocked) t.put("hopperLocked", NbtTag::ofBool(true));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

NbtTag Mobs::toNbt() const {
    NbtTag root = NbtTag::compound();
    std::vector<const Mob*> living;
    for (const Mob& m : mobs_) {
        if (!m.dead()) living.push_back(&m);
    }
    if (NbtTag list = listToNbt(living); !list.items.empty()) root.put("mobs", std::move(list));
    NbtTag chunks;
    chunks.type = NbtTag::Type::IntArray;
    for (const auto& c : populated_) {
        chunks.numbers.push_back(c.first);
        chunks.numbers.push_back(c.second);
    }
    root.put("populated", std::move(chunks));
    NbtTag placed;
    placed.type = NbtTag::Type::IntArray;
    for (const auto& c : placed_) placed.numbers.append({c[0], c[1], c[2]});
    root.put("placed", std::move(placed));
    return root;
}

void Mobs::fromNbt(const NbtTag& tag) {
    mobs_.clear();
    populated_.clear();
    placed_.clear();
    if (const NbtTag* placed = tag.get("placed"); placed != nullptr) {
        for (std::size_t i = 0; i + 2 < placed->numbers.size(); i += 3) {
            placed_.insert({static_cast<int>(placed->numbers[i]), static_cast<int>(placed->numbers[i + 1]), static_cast<int>(placed->numbers[i + 2])});
        }
    }
    if (const NbtTag* list = tag.get("mobs"); list != nullptr) loadList(*list);
    if (const NbtTag* chunks = tag.get("populated"); chunks != nullptr) {
        for (std::size_t i = 0; i + 1 < chunks->numbers.size(); i += 2) populated_.emplace(static_cast<int>(chunks->numbers[i]), static_cast<int>(chunks->numbers[i + 1]));
    }
}

std::vector<int> Mobs::loadList(const NbtTag& list) {
    loading_ = true;
    std::vector<std::pair<int, int>> rides;  // (rider id, its mount's place in the list)
    std::vector<std::pair<int, int>> leashedBy;  // (leashed mob id, its holder's place in the list)
    std::vector<int> loadedIds;
    {
        for (const NbtTag& t : list.items) {
            Mob* m = spawn(t.getString("id"), t.getDouble("x"), t.getDouble("y"), t.getDouble("z"), t.getBool("persistent"));
            loadedIds.push_back(m != nullptr ? m->id : 0);
            if (m != nullptr && t.get("rides") != nullptr) rides.emplace_back(m->id, static_cast<int>(t.getInt("rides")));
            if (m != nullptr && t.get("leashHolderAt") != nullptr) leashedBy.emplace_back(m->id, static_cast<int>(t.getInt("leashHolderAt")));
            if (m == nullptr) continue;
            m->yaw = m->yawo = static_cast<float>(t.getDouble("yaw"));
            if (m->size > 0) setSlimeSize(*m, static_cast<int>(t.getInt("size", 1)));
            if (const int ps = static_cast<int>(t.getInt("phantomSize", 0)); ps > 0) setPhantomSize(*m, ps);
            if (t.get("maxHealth") != nullptr) m->maxHealth = static_cast<float>(t.getDouble("maxHealth"));
            if (horseFamily(m->species->id) && t.get("Variant") != nullptr) m->coat = static_cast<int>(t.getInt("Variant")), m->strength = static_cast<int>(t.getInt("Strength"));
            if (const NbtTag* body = t.get("body")) m->body = stackFromNbt(*body);
            m->collar = std::clamp(static_cast<int>(t.getInt("collar", 14)), 0, 15);
            m->trap = t.getBool("trap");
            m->trapTime = static_cast<int>(t.getInt("trapTime", 0));
            if (const NbtTag* carried = t.get("carried")) m->carried = stackFromNbt(*carried);
            if (t.getBool("ChestedHorse")) m->chested = true, m->cartItems = std::make_shared<SimpleContainer>(15);
            const float maxHealth = m->size > 0 ? static_cast<float>(m->size * m->size) : t.getBool("tamed") && std::string_view(m->species->id) == "wolf" ? 40.0f : m->topHealth();
            m->health = std::min(static_cast<float>(t.getDouble("health", static_cast<double>(m->health))), maxHealth);
            m->growth = static_cast<int>(t.getInt("growth", 0));
            m->ageLocked = t.getBool("AgeLocked");
            if (t.get("patrolX") != nullptr) m->patrolTo = std::array<int, 2>{static_cast<int>(t.getInt("patrolX")), static_cast<int>(t.getInt("patrolZ"))};
            m->sheared = t.getBool("sheared");
            m->weather = static_cast<int>(t.getInt("weather", 0));
            m->weatherTicks = static_cast<int>(t.getInt("weatherTicks", -1));
            m->weatherSeen = t.getInt("weatherSeen");
            m->poppy = t.getBool("poppy");
            m->camelSits = t.getBool("camelSits");
            m->lastRestock = t.getInt("LastRestock");
            m->restocksToday = static_cast<int>(t.getInt("RestocksToday"));
            m->respawned = t.getBool("respawned");
            m->despawnDelay = static_cast<int>(t.getInt("despawnDelay"));
            m->armor = {};
            m->mainHand.clear();
            m->canPickUpLoot = t.getBool("canPickUpLoot");
            m->tamed = t.getBool("tamed");
            m->leash = static_cast<int>(t.getInt("leash"));
            m->saddled = t.getBool("saddled");
            m->captain = t.getBool("captain");
            m->inRaid = t.getBool("inRaid");
            m->anger = static_cast<int>(t.getInt("anger"));
            if (const std::int64_t uuid = t.getInt("uuid", 0); uuid != 0) m->uuid = static_cast<std::uint64_t>(uuid);
            m->customName = t.getString("name");
            m->customNameVisible = t.getBool("nameVisible");
            m->noAi = t.getBool("noAi");
            if (const NbtTag* packed = t.get("origin"))
                for (const std::int64_t b : packed->numbers) m->origin.push_back(static_cast<char>(b));
            if (const NbtTag* tags = t.get("Tags")) {
                for (const NbtTag& tag : tags->items) m->tags.push_back(tag.text);
            }
            m->horseTamed = t.getBool("horseTamed");
            m->temper = static_cast<int>(t.getInt("temper"));
            if (t.get("rideSpeed") != nullptr) {
                m->rideSpeed = static_cast<float>(t.getDouble("rideSpeed"));
                m->rideJump = static_cast<float>(t.getDouble("rideJump"));
            }
            m->knot = {static_cast<int>(t.getInt("knotX")), static_cast<int>(t.getInt("knotY")), static_cast<int>(t.getInt("knotZ"))};
            m->sitting = t.getBool("sitting");
            for (std::size_t i = 0; i < 5; ++i) m->keepsGear[i] = (t.getInt("keepsGear") >> i & 1) != 0;
            m->lentGear = (t.getInt("keepsGear") & 32) != 0;
            m->keepsGear[5] = (t.getInt("keepsGear") & 64) != 0;
            m->offHand = t.getString("offHand");
            if (const NbtTag* gear = t.get("gear"); gear != nullptr && gear->items.size() == 5) {
                for (std::size_t i = 0; i < 4; ++i) m->armor[i] = gear->items[i].text;
                m->mainHand = gear->items[4].text;
                if (const NbtTag* parts = t.get("gearComponents"); parts != nullptr) {  // (five in a save from before the off hand)
                    for (std::size_t i = 0; i < std::min<std::size_t>(6, parts->items.size()); ++i) m->gearComponents[i] = {gearName(*m, i), parts->items[i].text};
                }
                if (const NbtTag* wear = t.get("gearWear")) {
                    for (std::size_t i = 0; i < std::min<std::size_t>(6, wear->items.size()); ++i) m->gearComponents[i].first = gearName(*m, i), m->gearComponents[i].damage = static_cast<int>(wear->items[i].integer);
                }
            } else {
                m->mainHand = std::string_view(m->species->id) == "skeleton" || std::string_view(m->species->id) == "stray" ? "bow" : "";  // (a save from before gear)
            }
            m->showArms = t.getBool("ShowArms");
            m->profession = t.getString("profession");
            if (const std::string v = t.getString("variant"); !v.empty()) m->variant = v.starts_with("minecraft:") ? v.substr(10) : v;
            {
                std::string v = t.getString("sound_variant");  // (none saved: the classic voice)
                if (v.starts_with("minecraft:")) v.erase(0, 10);
                m->voice.clear();
                for (const char* const one : voicesOf(m->species->id)) {
                    if (v == one) m->voice = v;
                }
            }
            if (const std::string v = t.getString("hiddenGene"); !v.empty()) m->hiddenGene = v;
            m->horns = static_cast<int>(t.getInt("horns", 3));
            m->screaming = t.getInt("screaming") != 0;
            m->hasEgg = t.getInt("hasEgg") != 0;
            if (const NbtTag* h = t.get("hive_pos"); h != nullptr && h->numbers.size() >= 3)
                m->hive = std::array<int, 3>{static_cast<int>(h->numbers[0]), static_cast<int>(h->numbers[1]), static_cast<int>(h->numbers[2])};
            if (const NbtTag* f = t.get("flower_pos"); f != nullptr && f->numbers.size() >= 3)
                m->savedFlower = std::array<int, 3>{static_cast<int>(f->numbers[0]), static_cast<int>(f->numbers[1]), static_cast<int>(f->numbers[2])};
            m->inHive = static_cast<int>(t.getInt("inHive"));
            m->hiveStay = static_cast<int>(t.getInt("hiveStay"));
            m->nectar = t.getBool("HasNectar");
            m->stung = t.getBool("HasStung");
            m->shoulder = static_cast<int>(t.getInt("shoulder"));
            m->shoulderTicks = 21;
            if (const NbtTag* h = t.get("homePos"); h != nullptr && h->numbers.size() >= 3)
                m->home = std::array<int, 3>{static_cast<int>(h->numbers[0]), static_cast<int>(h->numbers[1]), static_cast<int>(h->numbers[2])};
            m->breaksDoors = t.getInt("canBreakDoors") != 0;
            m->villagerLevel = std::max(1, static_cast<int>(t.getInt("level", 1)));
            m->villagerXp = static_cast<int>(t.getInt("xp"));
            if (const NbtTag* offers = t.get("offers")) {
                const auto stack = [](const NbtTag* e) { return e == nullptr ? ItemStack() : stackFromNbt(*e); };
                for (const NbtTag& e : offers->items) {
                    net::TradeOffer o;
                    o.costA = stack(e.get("buy"));
                    o.costB = stack(e.get("buyB"));
                    o.result = stack(e.get("sell"));
                    o.uses = static_cast<int>(e.getInt("uses"));
                    o.maxUses = static_cast<int>(e.getInt("maxUses"));
                    o.xp = static_cast<int>(e.getInt("xp"));
                    o.outOfStock = o.uses >= o.maxUses;
                    o.demand = static_cast<int>(e.getInt("demand"));
                    o.priceMultiplier = static_cast<float>(e.getDouble("priceMultiplier", 0.05));
                    m->trades.push_back(std::move(o));
                }
            }
            if (const NbtTag* site = t.get("jobSite"); site != nullptr && site->numbers.size() >= 3)
                m->jobSite = std::array<int, 3>{static_cast<int>(site->numbers[0]), static_cast<int>(site->numbers[1]), static_cast<int>(site->numbers[2])};
            const auto cell = [&](const char* key) -> std::optional<std::array<int, 3>> {
                const NbtTag* a = t.get(key);
                if (a == nullptr || a->numbers.size() < 3) return std::nullopt;
                return std::array<int, 3>{static_cast<int>(a->numbers[0]), static_cast<int>(a->numbers[1]), static_cast<int>(a->numbers[2])};
            };
            if (const auto bed = cell("home")) m->home = bed;  // (a turtle's beach is "homePos", read above)
            m->meetingPoint = cell("meetingPoint");
            if (const NbtTag* g = t.get("gossip"); g != nullptr && g->numbers.size() == 5) {
                for (std::size_t i = 0; i < 5; ++i) m->gossip[i] = static_cast<int>(g->numbers[i]);
            }
            if (const NbtTag* f = t.get("food"); f != nullptr && f->numbers.size() >= 5) {
                for (std::size_t i = 0; i < 4; ++i) m->food[i] = static_cast<int>(f->numbers[i]);
                m->foodLevel = static_cast<int>(f->numbers[4]);
                for (std::size_t i = 0; i < m->farmItems.size() && i + 5 < f->numbers.size(); ++i) m->farmItems[i] = static_cast<int>(f->numbers[i + 5]);
            }
            m->sleeping = t.getBool("sleeping") && m->home.has_value();
            m->conversion = static_cast<int>(t.getInt("conversion", -1));
            m->zombify = static_cast<int>(t.getInt("zombify", 0));
            m->charged = t.getInt("powered", 0) != 0;
            m->ignited = t.getInt("ignited", 0) != 0;
            m->color = static_cast<int>(t.getInt("Color", 0)) & 15;
            m->attach = std::clamp(static_cast<int>(t.getInt("AttachFace", 0)), 0, 5);
            m->weakness = static_cast<int>(t.getInt("weakness"));
            m->fitSize();
            m->burn = static_cast<int>(t.getInt("burn"));
            if (const NbtTag* fx = t.get("active_effects")) m->effects.fromNbt(*fx);
            m->angry = static_cast<int>(t.getInt("angry"));
            if (const NbtTag* items = t.get("Items"); items != nullptr && m->cartItems) {
                for (const NbtTag& e : items->items) m->cartItems->setItem(static_cast<int>(e.getInt("Slot")), stackFromNbt(e));
            }
            m->cartFuse = static_cast<int>(t.getInt("fuse", -1));
            m->cartFuel = static_cast<int>(t.getInt("fuel", 0));
            m->pushX = t.getDouble("pushX");
            m->pushZ = t.getDouble("pushZ");
            m->hopperLocked = t.getBool("hopperLocked");
            m->portalWait = static_cast<int>(t.getInt("PortalCooldown"));
        }
    }
    loading_ = false;
    for (const auto& [id, at] : leashedBy) {  // (leads a mob held, on their holders again: none found, the lead is gone)
        Mob* m = find(id);
        if (m == nullptr) continue;
        m->leashHolder = at >= 0 && at < static_cast<int>(loadedIds.size()) ? loadedIds[static_cast<std::size_t>(at)] : 0;
        if (m->leashHolder == 0) m->leash = 0;
    }
    for (const auto& [riderId, at] : rides) {  // (the jockeys up on their mounts again)
        Mob* rider = find(riderId);
        Mob* mount = at >= 0 && at < static_cast<int>(loadedIds.size()) ? find(loadedIds[static_cast<std::size_t>(at)]) : nullptr;
        if (rider != nullptr && mount != nullptr && mount != rider) (void)seatRider(*mount, *rider);
    }
    return loadedIds;
}

NbtTag Mobs::takeOut(int id) {
    std::vector<int> group;
    std::vector<int> open{id};
    while (!open.empty()) {
        const int next = open.back();
        open.pop_back();
        Mob* m = next != 0 && std::find(group.begin(), group.end(), next) == group.end() ? find(next) : nullptr;
        if (m == nullptr || m->dead()) continue;
        group.push_back(next);
        if (m->leash != 0) {  // (Leashable: the lead does not go along)
            m->leash = 0;
            if (const auto lead = itemRegistry().find("lead")) host_.dropItem(ItemStack(*lead, 1), m->x, m->y + 0.5, m->z);
        }
        open.push_back(m->passenger2), open.push_back(m->passenger);
    }
    std::vector<const Mob*> mobs;
    for (const int g : group) mobs.push_back(find(g));
    NbtTag out = listToNbt(mobs);
    remove([&](const Mob& m) { return std::find(group.begin(), group.end(), m.id) != group.end(); });
    return out;
}

int Mobs::bring(const NbtTag& list, double x, double y, double z) {
    const std::vector<int> ids = loadList(list);
    for (const int id : ids) {
        Mob* m = find(id);
        if (m == nullptr) continue;
        m->x = m->xo = x, m->y = m->yo = y, m->z = m->zo = z;
        m->portalWait = 300;  // (Entity.getDimensionChangingDelay)
        m->home.reset(), m->jobSite.reset(), m->meetingPoint.reset(), m->sleeping = false;  // (the places it knew are in the other dimension)
    }
    return ids.empty() ? 0 : ids.front();
}

namespace {
// Mob.canBeLeashed: animals and the like; not monsters (but hoglins and zoglins), villagers or traders.
bool leashable(const Mob& m) {
    const std::string id = m.species->id;
    if (id == "hoglin" || id == "zoglin") return true;
    if (m.species->kind == MobKind::Hostile || (m.species->traits & kMobCrystal) != 0) return false;
    return id != "villager" && id != "wandering_trader" && id != "enderman" && id != "zombified_piglin";
}
}  // namespace

namespace {
bool horseKind(const std::string& id) { return horseFamily(id); }

// AbstractHorse.handleEating (Llama.handleEating): what a mouthful heals, how many seconds it ages a foal, how much temper it gives, and
// whether it puts a tamed adult in love. False when it does nothing (it is not eaten then).
bool feedHorse(Mob& m, const std::string& item) {
    float heal = 0.0f;
    int age = 0, temper = 0;
    bool love = false;
    if (camelKind(m.species->id)) {  // Camel.handleEating: a cactus, and love (it is always tame)
        const bool husk = std::string_view(m.species->id) == "camel_husk";  // (a camel husk eats rabbits' feet and never breeds)
        if (item != (husk ? "rabbit_foot" : "cactus")) return false;
        bool ate = false;
        if (m.health < m.topHealth()) ate = true, m.health = std::min(m.topHealth(), m.health + 2.0f);
        if (!husk && m.growth == 0 && m.inLove <= 0) ate = true, m.inLove = 600;
        if (m.growth < 0) ate = true, m.growth = std::min(0, m.growth + 200);
        return ate;
    }
    if (isLlama(m.species->id)) {
        if (item == "wheat") heal = 2.0f, age = 10, temper = 3;
        else if (item == "hay_block") heal = 10.0f, age = 90, temper = 6, love = true;
        else return false;
    } else if (item == "wheat") heal = 2.0f, age = 20, temper = 3;
    else if (item == "sugar") heal = 1.0f, age = 30, temper = 3;
    else if (item == "hay_block") heal = 20.0f, age = 180;
    else if (item == "apple" || item == "carrot") heal = 3.0f, age = 60, temper = 3;
    else if (item == "golden_carrot") heal = 4.0f, age = 60, temper = 5, love = true;
    else if (item == "golden_apple" || item == "enchanted_golden_apple") heal = 10.0f, age = 240, temper = 10, love = true;
    else return false;
    bool used = false;
    if (love && m.horseTamed && m.growth == 0 && m.inLove <= 0) used = true, m.inLove = 600;
    if (m.health < m.topHealth() && heal > 0.0f) used = true, m.health = std::min(m.topHealth(), m.health + heal);
    if (m.growth < 0 && age > 0) used = true, m.growth = std::min(0, m.growth + age * 20);
    const int maxTemper = isLlama(m.species->id) ? 30 : 100;
    if (temper > 0 && (used || !m.horseTamed) && m.temper < maxTemper) used = true, m.temper = std::min(maxTemper, m.temper + temper);
    return used;
}

// Animal.canMate: the same kind, and for the horse family (AbstractHorse.canParent) both tamed and at full health; a horse and a donkey
// too (Horse / Donkey.canMate); mules never, and camels (always tame) with a camel.
bool canMate(const Mob& a, const Mob& b) {
    const std::string_view x = a.species->id, y = b.species->id;
    if (!horseFamily(a.species->id) || (x == "camel" && y == x)) return a.species == b.species;
    if (x == "mule" || camelKind(x) || !a.horseTamed || !b.horseTamed || a.health < a.topHealth() || b.health < b.topHealth()) return false;
    return x == y || (x == "horse" && y == "donkey") || (x == "donkey" && y == "horse");
}
}  // namespace

void Mobs::camelPose(Mob& m, bool sit) {
    if (m.camelSits == sit) return;
    m.camelSits = sit;
    m.poseTicks = 0;
    if (host_.sound) host_.sound("entity." + std::string(m.species->id) + (sit ? ".sit" : ".stand"), m.x, m.y, m.z, 1.0f, 1.0f, false);
}

double Mobs::seatHeight(const Mob& m) {
    const std::string_view id = m.species->id;
    if (camelKind(id)) {  // (Camel.getBodyAnchorAnimationYOffset: the back goes down with it, the front half of the way first)
        const double low = m.growth < 0 ? 0.615 : 1.23, t = m.poseTicks;
        const auto between = [](double k, double a, double b) { return a + (b - a) * std::clamp(k, 0.0, 1.0); };
        if (m.camelSits) return 1.875 - (t < 28.0 ? between(t / 28.0, 0.0, low * 0.5) : between((t - 28.0) / 12.0, low * 0.5, low));
        return 1.875 - (t < 24.0 ? between(t / 24.0, low, low * 0.4) : between((t - 24.0) / 28.0, low * 0.4, 0.0));
    }
    if (id.ends_with("_cushion")) return 0.25;
    const MobSize& own = sizeOf(m);
    return static_cast<double>(own.seat > 0.0f ? own.seat : m.height);
}

double Mobs::seatAhead(const Mob& m) { return static_cast<double>(sizeOf(m).ahead); }

std::array<double, 3> happyGhastPush(float yawDegrees, float pitchDegrees, float forward, float strafe, bool jump) {
    const double pitch = static_cast<double>(pitchDegrees) / static_cast<double>(kDegrees), yaw = static_cast<double>(yawDegrees) / static_cast<double>(kDegrees);
    double side = strafe, up = 0.0, ahead = 0.0;
    if (forward != 0.0f) {
        ahead = std::cos(pitch), up = -std::sin(pitch);
        if (forward < 0.0f) ahead *= -0.5, up *= -0.5;
    }
    if (jump) up += 0.5;
    const double l = std::sqrt(side * side + up * up + ahead * ahead), k = 3.9 * 0.05 * (0.05 * 5.0 / 3.0) / std::max(1.0, l);
    return {(side * std::cos(yaw) - ahead * std::sin(yaw)) * k, up * k, (ahead * std::cos(yaw) + side * std::sin(yaw)) * k};
}

bool Mobs::boost(int id) {
    Mob* m = find(id);
    if (m == nullptr || !m->saddled || m->boostTime > 0) return false;
    m->boostTime = 0;
    m->boostTotal = randomInt(841) + 140;
    m->boostTime = m->boostTotal;
    if (host_.sound) host_.sound("entity.pig.saddle", m->x, m->y, m->z, 0.5f, 1.0f, false);  // (ponytail: the game plays no boost sound but a particle burst)
    return true;
}

// A mob the player sits on. An untamed horse (RunAroundLikeCrazyGoal) runs about and, about once every 25 ticks, either takes the rider
// (a roll of 0..99 under its temper) or throws them (temper +5). A tamed, saddled horse goes where the rider steers (AbstractHorse
// .getRiddenInput: sideways at half, backwards at a quarter; the rider's yaw; its own speed; a jump of its jump strength, forwards 0.4,
// when the rider jumps on the ground; it climbs a full block). A saddled pig follows the rider's look while they hold a carrot on a stick
// (Pig.getRiddenSpeed: 0.225 of its speed, times ItemSteerable's boost). Anything else stands still under its rider.
void Mobs::tickRidden(Mob& m, const MobTick& in) {
    const std::string id = m.species->id;
    m.path.clear();
    // HappyGhast.getRiddenInput and travel: with a harness it flies where the rider looks while they hold forward (back at half
    // speed), sideways on the side keys and up while jump is held; the input (at most 1) times 3.9 x its flying speed (0.05), moved
    // by its ridden speed (5/3 of that), turning toward the rider's way 10 degrees a tick. ponytail: no slowing near the player on top.
    if (id == "happy_ghast") {
        if (m.body.isEmpty() || !m.body.type().name.ends_with("_harness")) return;
        const std::array<double, 3> push = happyGhastPush(in.playerYaw, in.playerPitch, in.mountForward, in.mountStrafe, in.mountJump > 0.0f);
        m.vx += push[0];
        m.vy += push[1];
        m.vz += push[2];
        float turn = in.playerYaw - m.yaw;
        while (turn > 180.0f) turn -= 360.0f;
        while (turn < -180.0f) turn += 360.0f;
        m.yaw += std::clamp(turn, -10.0f, 10.0f);
        return;
    }
    // AbstractNautilus.tickRidden: saddled, it swims along the rider's look (0.0325 a tick in water, 0.02 out; backwards at half), and a
    // jump dashes it (1.2 x the bar in water, 0.5 out), then 40 ticks' rest. Unsaddled it only carries.
    if (nautilusKind(id)) {
        if (!m.saddled) return;
        float turn = in.playerYaw - m.yaw;
        while (turn > 180.0f) turn -= 360.0f;
        while (turn < -180.0f) turn += 360.0f;
        m.yaw += turn * 0.5f;
        const double pitch = static_cast<double>(in.playerPitch) / static_cast<double>(kDegrees), yaw = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees);
        const std::array<double, 3> look{-std::sin(yaw) * std::cos(pitch), -std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
        const double k = (m.inWater ? 0.0325 : 0.02) * (in.mountForward > 0.0f ? 1.0 : in.mountForward < 0.0f ? -0.5 : 0.0);
        const double side = (m.inWater ? 0.0325 : 0.02) * in.mountStrafe;
        m.vx += look[0] * k + std::cos(yaw) * side;
        m.vz += look[2] * k + std::sin(yaw) * side;
        if (m.inWater) m.vy += look[1] * k;
        if (in.mountJump > 0.0f && m.dashCooldown <= 0) {
            const double power = (m.inWater ? 1.2 : 0.5) * in.mountJump;
            m.vx += look[0] * power, m.vy += look[1] * power, m.vz += look[2] * power;
            m.dashCooldown = 40;
            if (host_.sound) host_.sound("entity." + id + ".dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
        }
        return;
    }
    m.stepHeight = 0.6f;
    if (horseKind(id) && !m.horseTamed) {
        if (randomInt(60) == 0) m.yaw = random() * 360.0f - 180.0f;
        m.moveSpeed = 1.2f;
        if (randomInt(25) == 0) {
            if (randomInt(isLlama(id) ? 30 : 100) < m.temper) {  // (AbstractHorse.getMaxTemper: 100, a llama's 30)
                m.horseTamed = true;
                m.persistent = true;
                tell("tame_animal", m);
                if (host_.sound) host_.sound(mobSound(m, "ambient"), m.x, m.y, m.z, 1.0f, 1.0f, false);
                if (host_.mobParticles) host_.mobParticles("heart", m, 7);  // (tameWithName: entity event 7)
            } else {
                m.temper = std::min(isLlama(id) ? 30 : 100, m.temper + 5);
                if (!isLlama(id) && m.standCounter == 0) m.standCounter = 1;  // (makeMad: it rears as it throws the rider)
                if (host_.sound) host_.sound(mobSound(m, "angry"), m.x, m.y, m.z, 1.0f, 1.0f, false);
                if (host_.throwRider) host_.throwRider();
            }
        }
        return;
    }
    const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees);
    if (camelKind(id) && m.saddled && camelStays(m)) {  // (Camel.tickRidden: the rider's way forward gets it up; until it stands it takes no order)
        if (m.camelSits && in.mountForward > 0.0f && m.poseTicks >= kCamelSitTicks) camelPose(m, false);
        return;
    }
    if (horseKind(id) && m.saddled) {
        float strafe = in.mountStrafe * 0.5f, forward = in.mountForward;
        if (forward <= 0.0f) forward *= 0.25f;
        m.yaw = in.playerYaw;
        m.stepHeight = 1.0f;
        float len = std::sqrt(strafe * strafe + forward * forward);
        if (len > 1.0f) strafe /= len, forward /= len;
        m.controlled = true;
        m.rideX = (static_cast<double>(strafe) * std::cos(yawRad) - static_cast<double>(forward) * std::sin(yawRad)) * static_cast<double>(m.rideSpeed);
        m.rideZ = (static_cast<double>(forward) * std::cos(yawRad) + static_cast<double>(strafe) * std::sin(yawRad)) * static_cast<double>(m.rideSpeed);
        if (in.mountJump > 0.0f && (!camelKind(id) || m.dashCooldown <= 0)) m.jumpPending = in.mountJump;  // (onPlayerJump: kept until it stands on the ground)
        if (camelKind(id) && m.jumpPending > 0.0f && m.onGround) {  // Camel.executeRidersJump: a dash along the look, 22.2 x the bar x its speed, and up 1.43 x the bar x its jump
            const double scale = static_cast<double>(m.jumpPending);
            m.jumpPending = 0.0f;
            m.vx += -std::sin(yawRad) * 22.2222 * scale * static_cast<double>(m.rideSpeed);
            m.vz += std::cos(yawRad) * 22.2222 * scale * static_cast<double>(m.rideSpeed);
            m.vy = 1.4285 * scale * static_cast<double>(m.rideJump);
            m.dashCooldown = 55;
            if (host_.sound) host_.sound("entity." + id + ".dash", m.x, m.y, m.z, 1.0f, 1.0f, false);
            return;
        }
        if (m.jumpPending > 0.0f && m.onGround) {  // executeRidersJump: its jump strength times the bar, and forward 0.4 times the bar
            const double scale = static_cast<double>(m.jumpPending);
            m.jumpPending = 0.0f;
            m.vy = static_cast<double>(m.rideJump) * scale;
            if (forward > 0.0f) {
                m.vx += -0.4 * std::sin(yawRad) * scale;
                m.vz += 0.4 * std::cos(yawRad) * scale;
            }
            if (host_.sound) host_.sound(id == "donkey" || id == "mule" ? "entity." + id + ".jump" : std::string("entity.horse.jump"), m.x, m.y, m.z, 0.4f, 1.0f, false);
        }
        return;
    }
    if ((id == "pig" && m.saddled && in.playerHolding == "carrot_on_a_stick") || (id == "strider" && m.saddled && in.playerHolding == "warped_fungus_on_a_stick")) {
        float factor = 1.0f;
        if (m.boostTime > 0) {
            --m.boostTime;
            factor = 1.0f + 1.15f * std::sin(static_cast<float>(m.boostTotal - m.boostTime) / static_cast<float>(m.boostTotal) * 3.1415927f);
        }
        m.yaw = in.playerYaw;
        m.stepHeight = 1.0f;
        m.controlled = true;
        m.rideSpeed = m.species->speed * (id == "strider" ? 0.55f : 0.225f) * factor;  // (Strider.getRiddenSpeed: 0.55 of its speed)
        m.rideX = -std::sin(yawRad) * static_cast<double>(m.rideSpeed);
        m.rideZ = std::cos(yawRad) * static_cast<double>(m.rideSpeed);
    }
}

// AbstractContainerMenu.getRedstoneSignalFromContainer: how full it is, 0 to 15.
static int fullness(SimpleContainer& c) {
    double full = 0.0;
    for (int i = 0; i < c.size(); ++i) {
        if (const ItemStack& s = c.item(i); !s.isEmpty()) full += static_cast<double>(s.count) / static_cast<double>(std::max(1, s.maxStackSize()));
    }
    full /= std::max(1, c.size());
    return static_cast<int>(std::floor(full * 14.0)) + (full > 0.0 ? 1 : 0);
}

// AbstractMinecart.tick with the classic rails (OldMinecartBehavior): on a rail it is held on the rail's line and moves along it (a slope
// pulls it down, the rider nudges it when it is nearly still, an unpowered powered rail brakes it, a powered one pushes it on by 0.06 or
// starts it away from a wall), at most 0.4 a tick each way, slowing by 0.997 a tick with a rider and 0.96 without; off the rails it
// rolls and falls (0.5 on the ground, 0.95 in the air). ponytail: walls are found by the block at its feet (not the box). Mobs and other carts
// stop it and are pushed (Mobs::inWayOf, vehicleMeets). Chest and hopper carts carry cartItems (the session fills a hopper cart, GameSession::tickHoppers);
// a TNT cart is lit by a powered activator rail, fire, or a breaking blow while it runs, and blows up when its fuse is out, when it is
// thrown against a wall, or when it falls three blocks.
void Mobs::tickCart(Mob& m, const MobTick& in) {
    const Level& level = *in.level;
    const BlockRegistry& registry = blockRegistry();
    if (m.dead()) {
        m.deathTime = 100;  // (gone at once: no falling over)
        return;
    }
    const auto nameAt = [&](int x, int y, int z) -> const std::string& { return registry.type(level.block(x, y, z)).name; };
    int bx = fl(m.x), by = fl(m.y), bz = fl(m.z);
    const std::string_view kind = m.species->id;
    const bool tnt = kind == "tnt_minecart", furnace = kind == "furnace_minecart";
    if (furnace) {  // MinecartFurnace.tick: the fuel burns down (and with it the push); smoke now and then while it burns
        if (m.pushFromPlayer) {
            m.pushX = m.x - in.player[0];
            m.pushZ = m.z - in.player[2];
            m.pushFromPlayer = false;
        }
        if (m.cartFuel > 0) --m.cartFuel;
        if (m.cartFuel <= 0) m.pushX = m.pushZ = 0.0;
        if (m.cartFuel > 0 && randomInt(4) == 0 && host_.mobParticles) host_.mobParticles("smoke", m, 1);
    }
    if (tnt) {  // MinecartTNT.tick: the fuse burns down; fire or lava where it is lights it (ponytail: only the cells of its feet and above)
        if (m.cartFuse > 0) --m.cartFuse;
        else if (m.cartFuse == 0) return explodeCart(m, m.vx * m.vx + m.vz * m.vz);
        for (const std::string& cell : {nameAt(bx, by, bz), nameAt(bx, by + 1, bz)}) {
            if (cell == "fire" || cell == "soul_fire" || cell == "lava") {
                igniting = true;
                die(m);
                igniting = false;
                break;
            }
        }
    }
    if (!rails::isRail(nameAt(bx, by, bz)) && rails::isRail(nameAt(bx, by - 1, bz))) --by;
    const Block rail = level.block(bx, by, bz);
    const std::string& name = registry.type(rail).name;
    std::array<std::array<int, 3>, 2> e;
    const std::string shape(registry.get(rail, "shape"));
    if (!rails::isRail(name) || !rails::exits(shape, e)) {  // comeOffTrack
        m.vx = std::clamp(m.vx, -0.4, 0.4);
        m.vz = std::clamp(m.vz, -0.4, 0.4);
        m.vy -= 0.04;
        if (m.onGround) {
            m.vx *= 0.5;
            m.vz *= 0.5;
        }
        moveBody(level, m, m.vx, m.vy, m.vz, false, inWayOf(m, m.vx, m.vy, m.vz));
        if (tnt && m.horizontalCollision && m.vx * m.vx + m.vz * m.vz >= 0.01) return explodeCart(m, m.vx * m.vx + m.vz * m.vz);  // (a glancing blow: a head-on stop keeps no speed)
        if (m.onGround) {
            if (tnt && m.fallDistance >= 3.0) return explodeCart(m, m.fallDistance / 10.0 * (m.fallDistance / 10.0));  // MinecartTNT.causeFallDamage
            m.fallDistance = 0.0;
        }
        if (m.onGround) m.vy = 0.0;
        else {
            m.vx *= 0.95;
            m.vy *= 0.95;
            m.vz *= 0.95;
        }
        return;
    }
    m.fallDistance = 0.0;
    if (name == "activator_rail") {  // activateMinecart: a powered one lights a TNT cart, locks a hopper cart (an unpowered one frees it), throws out a rider
        const bool on = registry.get(rail, "powered") == "true";
        if (tnt && on && m.cartFuse < 0) primeCart(m);
        if (kind == "hopper_minecart") m.hopperLocked = on;
        if (kind == "minecart" && on && in.mount == m.id && host_.throwRider) host_.throwRider();
    }
    const bool poweredRail = name == "powered_rail";
    const bool powered = poweredRail && registry.get(rail, "powered") == "true";
    bool brake = poweredRail && !powered;
    if (shape == "ascending_east") m.vx -= 0.0078125;
    else if (shape == "ascending_west") m.vx += 0.0078125;
    else if (shape == "ascending_north") m.vz += 0.0078125;
    else if (shape == "ascending_south") m.vz -= 0.0078125;
    double d = e[1][0] - e[0][0], f = e[1][2] - e[0][2];
    const double len = std::sqrt(d * d + f * f);
    if (m.vx * d + m.vz * f < 0.0) d = -d, f = -f;
    const double h = std::min(2.0, std::sqrt(m.vx * m.vx + m.vz * m.vz));
    m.vx = h * d / len;
    m.vz = h * f / len;
    if (in.mount == m.id && in.mountForward > 0.0f && h < 0.01) {  // (the rider pushes a still cart the way they look)
        const double yawRad = static_cast<double>(in.playerYaw) / static_cast<double>(kDegrees);
        m.vx += -std::sin(yawRad) * 0.1;
        m.vz += std::cos(yawRad) * 0.1;
        brake = false;
    }
    if (brake) {
        if (std::sqrt(m.vx * m.vx + m.vz * m.vz) < 0.03) m.vx = m.vz = 0.0;
        else m.vx *= 0.5, m.vz *= 0.5;
    }
    // Onto the rail's line, then along it.
    const double p0x = bx + 0.5 + e[0][0] * 0.5, p0z = bz + 0.5 + e[0][2] * 0.5, lx = (e[1][0] - e[0][0]) * 0.5, lz = (e[1][2] - e[0][2]) * 0.5;
    const double t = ((m.x - p0x) * lx + (m.z - p0z) * lz) / (lx * lx + lz * lz);
    m.x = p0x + lx * t;
    m.z = p0z + lz * t;
    const double most = furnace ? (m.inWater ? 0.15 : 0.2) : m.inWater ? 0.2 : 0.4, load = ridden(m) ? 0.75 : 1.0;  // (getMaxSpeed; a rider weighs it down)
    double mx = std::clamp(m.vx * load, -most, most), mz = std::clamp(m.vz * load, -most, most);
    if (const std::vector<Aabb>* solids = inWayOf(m, mx, 0.0, mz)) {
        const Aabb box = m.box();
        const double wantX = mx, wantZ = mz;
        for (const Aabb& e : *solids) mx = stopAtBox(0, box, mx, e);
        for (const Aabb& e : *solids) mz = stopAtBox(2, box.moved(mx, 0.0, 0.0), mz, e);
        if (std::abs(mx - wantX) > 1.0e-5) m.vx = 0.0;
        if (std::abs(mz - wantZ) > 1.0e-5) m.vz = 0.0;
    }
    const double nx = m.x + mx, nz = m.z + mz;
    double ny = static_cast<double>(by) + 0.0625;  // (a sixteenth up: on top of the rail)
    const auto frac = [](double v) { return std::clamp(v, 0.0, 1.0); };
    if (shape == "ascending_east") ny += frac(nx - bx);
    else if (shape == "ascending_west") ny += frac(bx + 1 - nx);
    else if (shape == "ascending_north") ny += frac(bz + 1 - nz);
    else if (shape == "ascending_south") ny += frac(nz - bz);
    if (registry.state(level.block(fl(nx), fl(ny + 0.1), fl(nz))).has(kStateFullCollision)) {  // a wall
        m.vx = m.vz = 0.0;
    } else {
        m.x = nx;
        m.z = nz;
        m.y = ny;
    }
    m.vy = 0.0;
    m.onGround = true;
    // applyNaturalSlowdown: a rider keeps it rolling; a cart with goods slows the less the emptier it is
    double slow = ridden(m) ? 0.997 : 0.96;
    if (m.cartItems) slow = 0.98 + static_cast<double>(15 - fullness(*m.cartItems)) * 0.001;
    if (furnace && m.pushX * m.pushX + m.pushZ * m.pushZ <= 1.0e-4) slow *= 0.98;
    if (m.inWater) slow *= 0.95;
    if (furnace && m.pushX * m.pushX + m.pushZ * m.pushZ > 1.0e-4) {  // MinecartFurnace.applyNaturalSlowdown: the push, turned along the rail, a unit long
        if (m.vx * m.vx + m.vz * m.vz > 0.001 && m.pushX * m.vx + m.pushZ * m.vz < 0.0) m.pushX = m.vx, m.pushZ = m.vz;  // (it goes the way it moves)
        const double along = (m.pushX * d + m.pushZ * f) >= 0.0 ? 1.0 : -1.0, l = std::sqrt(d * d + f * f);
        m.pushX = along * d / l;
        m.pushZ = along * f / l;
        m.vx = m.vx * 0.8 + m.pushX * 0.04;  // (pushed up to its 0.2 a tick: getMaxSpeed 4 / 20)
        m.vz = m.vz * 0.8 + m.pushZ * 0.04;
    }
    m.vx *= slow;
    m.vz *= slow;
    if (powered) {
        const double speed = std::sqrt(m.vx * m.vx + m.vz * m.vz);
        if (speed > 0.01) {
            m.vx += m.vx / speed * 0.06;
            m.vz += m.vz / speed * 0.06;
        } else if (shape == "east_west") {
            if (registry.state(level.block(bx - 1, by, bz)).has(kStateFullCollision)) m.vx = 0.02;
            else if (registry.state(level.block(bx + 1, by, bz)).has(kStateFullCollision)) m.vx = -0.02;
        } else if (shape == "north_south") {
            if (registry.state(level.block(bx, by, bz - 1)).has(kStateFullCollision)) m.vz = 0.02;
            else if (registry.state(level.block(bx, by, bz + 1)).has(kStateFullCollision)) m.vz = -0.02;
        }
    }
    if (name == "detector_rail" && host_.cartOnRail) host_.cartOnRail(bx, by, bz);
    if (std::abs(m.vx) + std::abs(m.vz) > 0.001) m.yaw = static_cast<float>(std::atan2(m.vz, m.vx) * 180.0 / 3.14159265358979);
    if (shape.rfind("ascending_", 0) == 0) {  // tilted up the way the slope rises (ponytail: the game's pitch follows the motion, 45 here)
        const double ux = shape == "ascending_east" ? 1.0 : shape == "ascending_west" ? -1.0 : 0.0, uz = shape == "ascending_south" ? 1.0 : shape == "ascending_north" ? -1.0 : 0.0;
        const double yr = static_cast<double>(m.yaw) / static_cast<double>(kDegrees);
        m.headPitch = std::cos(yr) * ux + std::sin(yr) * uz >= 0.0 ? -45.0f : 45.0f;
    } else {
        m.headPitch = 0.0f;
    }
}

// MinecartTNT.primeFuse: four seconds.
void Mobs::primeCart(Mob& m) {
    m.cartFuse = 80;
    if (host_.sound) host_.sound("entity.tnt.primed", m.x, m.y, m.z, 1.0f, 1.0f, false);
}

// MinecartTNT.explode: power 4, and up to 1.5 more for each block a tick it ran (at most 5); the cart is gone before the blast. A lit
// cart's blast spares the rails and the blocks under them (MinecartTNT.getBlockExplosionResistance / shouldBlockExplode).
void Mobs::explodeCart(Mob& m, double speedSquared) {
    const double speed = std::min(std::sqrt(speedSquared), 5.0);
    const float power = static_cast<float>(4.0 + static_cast<double>(random()) * 1.5 * speed);
    const bool primed = m.cartFuse >= 0;
    m.health = 0.0f;
    m.deathTime = 100;
    if (host_.explode) host_.explode(m.x, m.y, m.z, power, true, primed);
}

int Mobs::tieToFence(int x, int y, int z, const std::array<double, 3>& player) {
    int tied = 0;
    for (Mob& m : mobs_) {
        if (m.leash != 1 || m.dead() || std::abs(m.x - player[0]) > 7.0 || std::abs(m.y - player[1]) > 7.0 || std::abs(m.z - player[2]) > 7.0) continue;
        m.leash = 2;
        m.knot = {x, y, z};
        ++tied;
    }
    if (tied > 0 && host_.sound) host_.sound("item.lead.tied", x + 0.5, y + 0.5, z + 0.5, 1.0f, 1.0f, false);
    return tied;
}

const char* const kDyeNames[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};

bool Mobs::undeadMob(const Mob& m) { return undead(m.species->id); }

std::vector<std::string> Mobs::thunderHit(double x, double y, double z, int difficulty) {
    std::vector<int> hit;
    std::vector<std::string> struck;
    for (const Mob& o : mobs_) {
        if (!o.dead() && std::abs(o.x - x) <= 3.0 + o.width / 2.0 && std::abs(o.z - z) <= 3.0 + o.width / 2.0 && o.y + o.height >= y - 3.0 && o.y <= y + 9.0) hit.push_back(o.id);
    }
    for (const int id : hit) {
        Mob* o = find(id);
        if (o == nullptr || o->dead()) continue;
        const std::string_view oid = o->species->id;
        struck.emplace_back(oid);
        if (oid == "creeper") {
            o->charged = true;
        } else if (oid == "pig" && difficulty > 0) {  // Pig.thunderHit: a zombified piglin with a golden sword
            o->species = mobSpecies("zombified_piglin");
            o->health = o->species->health;
            o->mainHand = "golden_sword";
            o->saddled = false;
            o->persistent = true;
        } else if (oid == "villager" && difficulty > 0) {  // Villager.thunderHit: a witch
            o->species = mobSpecies("witch");
            o->health = o->species->health;
            o->persistent = true;
            o->sleeping = false;
            o->profession.clear();
            o->trades.clear();
        } else if (oid == "turtle") {  // (Turtle.thunderHit: it dies of it)
            (void)hurt(id, 1.0e6f, x, z, 0.0f, false, true);
        } else if (oid == "copper_golem" && o->weather > 0) {  // CopperGolem.thunderHit: a stage younger (and then burnt, as the rest)
            --o->weather;
            o->weatherTicks = -1;
        } else if (oid == "mooshroom") {  // MushroomCow.thunderHit: red and brown swap (once a bolt)
            o->variant = o->variant == "brown" ? "red" : "brown";
            if (host_.sound) host_.sound("entity.mooshroom.convert", o->x, o->y, o->z, 2.0f, 1.0f, false);
        } else if ((o->species->traits & (kMobCart | kMobBoat | kMobCushion | kMobCrystal)) == 0) {
            if ((o->species->traits & kMobFireImmune) == 0) o->burn = std::max(o->burn, 160);
            (void)hurt(id, 5.0f, x, z, 0.0f, false, true);
        }
    }
    return struck;
}

// EvokerFangs.tick: it waits its warmup; then it snaps (the sound), and two ticks in it bites what stands in its box (6 through armour; not
// its evoker or another illager), and 20 ticks after that it is gone.
void Mobs::tickFangs(Mob& m) {
    m.xo = m.x, m.yo = m.y, m.zo = m.z;
    if (--m.fangWarmup >= 0) return;
    if (m.fangWarmup == -1 && host_.sound) host_.sound("entity.evoker_fangs.attack", m.x, m.y, m.z, 1.0f, random() * 0.2f + 0.85f, true);
    if (m.fangWarmup == -2) {
        std::vector<int> hit;
        for (const Mob& o : mobs_) {
            const std::string_view oid = o.species->id;
            if (o.dead() || o.id == m.owner || &o == &m || oid == "evoker" || oid == "vindicator" || oid == "pillager" || oid == "illusioner" || oid == "evoker_fangs" || oid == "vex") continue;
            if (std::abs(o.x - m.x) < 0.25 + o.width / 2.0 + 0.2 && std::abs(o.z - m.z) < 0.25 + o.width / 2.0 + 0.2 && o.y < m.y + 0.8 && o.y + o.height > m.y) hit.push_back(o.id);
        }
        for (const int id : hit) (void)hurt(id, 6.0f, m.x, m.z, 0.0f, false, true, m.owner);
        if (host_.hurtPlayerAt) host_.hurtPlayerAt(m.x, m.y, m.z, 0.5, 0.8, 6.0f);
    }
    if (--m.fangLife <= 0) m.deathTime = 100, m.health = 0.0f;
}

void Mobs::windPush(double x, double y, double z, float radius, double strength) {
    const double reach = 2.0 * static_cast<double>(radius);
    for (Mob& o : mobs_) {
        if (o.dead() || (o.species->traits & (kMobFangs | kMobCrystal | kMobCushion)) != 0) continue;
        // (ServerExplosion.hurtEntities: how far is measured to the feet, which way to the eyes)
        const double dx = o.x - x, dy = o.eyeY() - y, dz = o.z - z, d = std::sqrt(dx * dx + dy * dy + dz * dz);
        const double feet = std::sqrt(dx * dx + (o.y - y) * (o.y - y) + dz * dz);
        if (feet >= reach || d < 1.0e-6) continue;
        const double e = (1.0 - feet / reach) * strength;
        o.vx += dx / d * e, o.vy += dy / d * e, o.vz += dz / d * e;
    }
}

void Mobs::heardNoteBlock(int x, int y, int z) {
    for (Mob& m : mobs_) {
        if (m.dead() || std::string_view(m.species->id) != "allay") continue;
        const double dx = m.x - (x + 0.5), dy = m.y - (y + 0.5), dz = m.z - (z + 0.5);
        if (dx * dx + dy * dy + dz * dz > 16.0 * 16.0) continue;
        m.note = {x, y, z};
        m.noteTicks = 600;
    }
}

// Illusioner.aiStep: while it cannot be seen its four images jump to new places at a blow and every minute, and are drawn back to it as the blow wears off.
void Mobs::tickMirror(Mob& m) {
    MirrorImages& s = *m.mirror;
    if (s.moving > 0) --s.moving;
    if (m.effects.level("invisibility") < 0) return;
    if (m.hurtTime == 1 || m.age % 1200 == 0) {
        s.moving = 3;
        s.from = s.at;
        for (auto& to : s.at) {
            const int x = randomInt(13), y = randomInt(6), z = randomInt(13);
            to = {static_cast<float>(x - 6) * 0.5f, static_cast<float>(std::max(0, y - 4)), static_cast<float>(z - 6) * 0.5f};
        }
        if (host_.mobParticles) host_.mobParticles("cloud", m, 16);
        if (host_.sound) host_.sound("entity.illusioner.mirror_move", m.x, m.y, m.z, 1.0f, 1.0f, true);
    } else if (m.hurtTime == 9) {  // (hurtDuration less one)
        s.moving = 3;
        s.from = s.at;
        s.at = {};
    }
}

void Mobs::startAdmiring(Mob& m) {
    m.offHand = "gold_ingot";
    m.keepsGear[5] = true;  // (setGuaranteedDrop)
    m.admire = 119;  // (PiglinAi.ADMIRE_DURATION)
    m.target = 0;
    m.path.clear();
    if (host_.sound) host_.sound("entity.piglin.admiring_item", m.x, m.y, m.z, 1.0f, 1.0f, true);
}

int Mobs::interact(int id, const std::string& held, bool sneaking) {
    Mob* m = find(id);
    if (m != nullptr && !m->dead() && m->leash != 0) {  // Leashable: a click lets it go, and the lead drops
        m->leash = 0;
        if (host_.dropItem) {
            if (const auto lead = itemRegistry().find("lead")) host_.dropItem(ItemStack(*lead, 1), m->x, m->y + 0.5, m->z);
        }
        if (host_.sound) host_.sound("item.lead.untied", m->x, m->y, m->z, 1.0f, 1.0f, false);
        return 5;
    }
    // AgeableMob.mobInteract, a golden dandelion on a baby: it stays one, from the start of its childhood; another lets it grow again.
    if (m != nullptr && !m->dead() && held == "golden_dandelion" && m->lockTicks == 0) {
        const std::string_view id = m->species->id;
        const bool tadpole = id == "tadpole", never = id == "zombie_horse" || id == "skeleton_horse" || id == "villager";  // (#cannot_be_age_locked)
        if (tadpole || (m->growth < 0 && m->growth > -1000000 && !never)) {  // (a zombie's baby, which never grows, is not of this kind)
            m->ageLocked = !m->ageLocked;
            m->growth = tadpole ? 24000 : -24000;
            m->lockTicks = 40;
            m->persistent = m->persistent || m->ageLocked;
            if (host_.sound) host_.sound(m->ageLocked ? "item.golden_dandelion.use" : "item.golden_dandelion.unuse", fl(m->x) + 0.5, fl(m->y) + 0.5, fl(m->z) + 0.5, 1.0f, 1.0f, false);
            return 1;
        }
    }
    // SulfurCube.mobInteract (adults): flint and steel or a fire charge lights an explosive block (its fuse, 120), a swallowable item goes
    // in by hand, shears take the block out (nothing is swallowed for 5 s), and an empty bucket takes the cube (code 9), its block, name and
    // health with it (`carried` is the bucket: Bucketable.saveDefaultDataToBucketTag). A baby eats a slime ball and grows a tenth of what it has left.
    if (m != nullptr && !m->dead() && std::string_view(m->species->id) == "sulfur_cube" && m->growth < 0 && held == "slime_ball") {
        m->growth = std::min(-1, m->growth + static_cast<int>((-m->growth / 20) * 0.1f) * 20);
        if (host_.sound) host_.sound(mobSound(*m, "eat"), m->x, m->y, m->z, 1.0f, 1.0f, false);
        return 1;
    }
    if (m != nullptr && !m->dead() && std::string_view(m->species->id) == "sulfur_cube" && m->growth >= 0) {
        if ((held == "flint_and_steel" || held == "fire_charge") && primeCube(*m, false)) return held == "flint_and_steel" ? 3 : 1;
        if (held == "shears" && !m->body.isEmpty() && m->cartFuse < 0) {
            if (host_.dropItem) host_.dropItem(std::exchange(m->body, ItemStack()), m->x, m->y + m->height, m->z);
            m->heldTicks = 100;
            if (host_.sound) host_.sound("entity.sulfur_cube.eject", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 3;
        }
        if (m->cartFuse < 0 && held == "bucket") {
            if (const auto item = itemRegistry().find("sulfur_cube_bucket")) {
                char data[96];
                std::snprintf(data, sizeof data, "{Health:%gf,age:%d%s%s}", static_cast<double>(m->health), m->growth, m->ageLocked ? ",age_locked:1b" : "", m->noAi ? ",NoAI:1b" : "");
                m->carried = ItemStack(*item, 1);
                m->carried.customName = m->customName;
                m->carried.components = editComponents("", {}, "bucket_entity_data", data);
                if (!m->body.isEmpty()) m->carried.components = editComponents(m->carried.components, {}, "sulfur_cube_content", "{id:\"minecraft:" + m->body.type().name + "\",count:1}");
            }
            m->health = 0.0f;  // (gone at once, as a bucketed fish is; the game gives the bucket back filled)
            m->deathTime = 100;
            if (host_.sound) host_.sound("item.bucket.fill_sulfur_cube", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 9;
        }
        if (m->body.isEmpty() && host_.itemInTag && host_.itemInTag("sulfur_cube_swallowable", held)) {
            if (const auto item = itemRegistry().find(held)) {
                m->body = ItemStack(*item, 1);
                if (host_.sound) host_.sound("entity.sulfur_cube.absorb", m->x, m->y, m->z, 1.0f, 1.0f, false);
                return 1;
            }
        }
    }
    // Allay.mobInteract: a dancing allay given an amethyst shard (and not duplicated in the last 5 minutes) makes another; else an
    // allay takes what is held or gives back what it has (below).
    if (m != nullptr && !m->dead() && held == "amethyst_shard" && std::string_view(m->species->id) == "allay" && m->dancing && m->duplicateCooldown <= 0) {
        m->duplicateCooldown = 6000;
        if (Mob* twin = spawn("allay", m->x, m->y, m->z, true)) twin->duplicateCooldown = 6000;
        if (host_.mobParticles) host_.mobParticles("heart", *m, 3);
        if (host_.sound) host_.sound("entity.allay.item_given", m->x, m->y, m->z, 2.0f, 1.0f, false);
        return 1;
    }
    // Dolphin.mobInteract: a fish (#fishes) for a dolphin; it leads the way to treasure.
    if (m != nullptr && !m->dead() && std::string_view(m->species->id) == "dolphin" &&
        (held == "cod" || held == "salmon" || held == "tropical_fish" || held == "pufferfish" || held == "cooked_cod" || held == "cooked_salmon")) {
        m->gotFish = true;
        m->treasure.reset();
        if (m->growth < 0) m->growth += static_cast<int>(static_cast<float>(-m->growth / 20) * 0.1f) * 20;  // (ageUp by getSpeedUpSecondsWhenFeeding: a tenth of what is left)
        if (host_.sound) host_.sound("entity.dolphin.eat", m->x, m->y, m->z, 1.0f, 1.0f, false);
        return 1;
    }
    // PiglinAi.mobInteract: an adult piglin that is not angry takes a gold ingot to admire (and barter).
    if (m != nullptr && !m->dead() && held == "gold_ingot" && std::string_view(m->species->id) == "piglin" && m->growth >= 0 && m->angry <= 0 && m->admire <= 0) {
        startAdmiring(*m);
        return 1;
    }
    // CopperGolem.mobInteract: honeycomb waxes it, an axe takes the wax off, or else a stage of oxidation.
    if (m != nullptr && !m->dead() && std::string_view(m->species->id) == "copper_golem") {
        if (held == "shears" && m->poppy) {  // CopperGolem.shear
            m->poppy = false;
            if (host_.sound) host_.sound("entity.copper_golem.shear", m->x, m->y, m->z, 1.0f, 1.0f, false);
            if (const auto poppy = itemRegistry().find("poppy"); poppy && host_.dropItem) host_.dropItem(ItemStack(*poppy, 1), m->x, m->y + 1.5, m->z);
            return 3;
        }
        if (held == "honeycomb" && m->weatherTicks != -2) {
            m->weatherTicks = -2;
            if (host_.sound) host_.sound("item.honeycomb.wax_on", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        if (held.ends_with("_axe") && (m->weatherTicks == -2 || m->weather > 0)) {
            if (m->weatherTicks != -2) --m->weather;
            m->weatherTicks = -1;
            if (host_.sound) host_.sound("item.axe.scrape", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 3;
        }
    }
    if (m != nullptr && !m->dead() && held == "iron_ingot" && std::string_view(m->species->id) == "iron_golem" && m->health < m->species->health) {  // IronGolem.mobInteract
        m->health = std::min(m->species->health, m->health + 25.0f);
        if (host_.sound) host_.sound("entity.iron_golem.repair", m->x, m->y, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, false);
        return 1;
    }
    if (m != nullptr && !m->dead() && held == "shears" && std::string_view(m->species->id) == "snow_golem" && !m->sheared) {  // SnowGolem.shear: the pumpkin comes off (shearing/snow_golem)
        m->sheared = true;
        if (host_.sound) host_.sound("entity.snow_golem.shear", m->x, m->y, m->z, 1.0f, 1.0f, false);
        if (const auto pumpkin = itemRegistry().find("carved_pumpkin"); pumpkin && host_.dropItem) host_.dropItem(ItemStack(*pumpkin, 1), m->x, m->eyeY(), m->z);
        return 3;
    }
    if (m != nullptr && !m->dead() && held == "shears" && std::string_view(m->species->id) == "bogged" && !m->sheared) {  // Bogged.shear: two of its mushrooms
        m->sheared = true;
        if (host_.sound) host_.sound("entity.bogged.shear", m->x, m->y, m->z, 1.0f, 1.0f, false);
        if (host_.dropLoot) host_.dropLoot("shearing/bogged", m->x, m->y + static_cast<double>(m->height), m->z);
        return 3;
    }
    // MinecartFurnace.interact: coal or charcoal adds 3600 ticks of fuel (at most 32000), and it pushes away from the player.
    if (m != nullptr && !m->dead() && std::string_view(m->species->id) == "furnace_minecart") {
        if ((held == "coal" || held == "charcoal") && m->cartFuel + 3600 <= 32000) {
            m->cartFuel += 3600;
            m->pushFromPlayer = true;
            return 1;
        }
        if (m->cartFuel > 0) m->pushFromPlayer = true;
        return 5;
    }
    if (m != nullptr && !m->dead() && (m->species->traits & kMobCart) != 0) {  // AbstractMinecart.interact: in it goes the player; a chest or hopper cart opens
        return m->cartItems ? 7 : std::string_view(m->species->id) == "minecart" ? 6 : 0;
    }
    if (m != nullptr && !m->dead() && (m->species->traits & kMobBoat) != 0) return (m->passenger != 0) + (m->passenger2 != 0) < seatsOf(*m) ? 6 : 0;  // AbstractBoat.interact
    if (m != nullptr && !m->dead() && (m->species->traits & kMobCushion) != 0) {  // Cushion.interact: the player sits down (not sneaking)
        if (sneaking) return 0;
        if (host_.sound) host_.sound("entity.cushion.sit", m->x, m->y, m->z, 1.0f, 1.0f, false);
        return 6;
    }
    if (m != nullptr && !m->dead() && std::string_view(m->species->id) == "allay") {  // Allay.mobInteract: one of what is held, or the item back
        if (m->mainHand.empty() && !held.empty()) {
            m->mainHand = held;
            m->persistent = true;
            if (host_.sound) host_.sound("entity.allay.item_given", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        if (!m->mainHand.empty() && held.empty()) {
            if (host_.dropItem) {
                if (const auto it = itemRegistry().find(m->mainHand)) host_.dropItem(ItemStack(*it, 1 + m->temper), m->x, m->y, m->z);
            }
            m->mainHand.clear();
            m->temper = 0;
            if (host_.sound) host_.sound("entity.allay.item_taken", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 5;
        }
        return 0;
    }
    if (m != nullptr && !m->dead() && held == "lead" && leashable(*m)) {  // LeadItem / Mob.interact: held by the player now
        m->leash = 1;
        m->seat = static_cast<std::uint8_t>(seat);
        m->persistent = true;
        if (host_.sound) host_.sound("item.lead.tied", m->x, m->y, m->z, 1.0f, 1.0f, false);
        return 1;
    }
    // Horse / AbstractChestedHorse / AbstractHorse.mobInteract: a sneaking click opens a tamed adult's inventory; food is fed; anything
    // else in the hand of an untamed one makes it mad; a tamed adult takes a saddle (not a llama), horse armour (a horse), a carpet (a
    // llama) or a chest (donkey, mule, llama); otherwise the player gets on (an adult).
    // AbstractNautilus.mobInteract: a fish grows a baby; pufferfish tames a wild adult (one time in three); tamed, a fish heals it, then
    // sets it to love; it takes a saddle and nautilus armour (shears take them off again) and is mounted with anything else. 10: the fish
    // bucket becomes a water bucket. ponytail: no inventory screen.
    if (m != nullptr && !m->dead() && nautilusKind(m->species->id)) {
        const std::string sid = m->species->id;
        const bool adult = m->growth >= 0, bucket = isFishBucket(held);
        const bool food = !m->tamed && adult ? held == "pufferfish" || held == "pufferfish_bucket" : isFish(held) || bucket;
        m->persistent = true;
        const auto fed = [&] {
            if (host_.sound) host_.sound(mobSound(*m, "eat"), m->x, m->y, m->z, 1.0f, 1.0f, false);
            return bucket ? 10 : 1;
        };
        if (!adult) {
            if (!food) return 0;
            m->growth -= m->growth / 10;
            return fed();
        }
        if (food && !m->tamed) {
            m->tamed = randomInt(3) == 0;
            m->seat = static_cast<std::uint8_t>(seat);
            if (m->tamed) m->angry = m->targetMob = 0, tell("tame_animal", *m);
            if (host_.mobParticles) host_.mobParticles(m->tamed ? "heart" : "smoke", *m, 7);
            return fed();
        }
        if (!m->tamed) return 0;
        if (sneaking) return 8;  // (openCustomInventoryScreen)
        if (food && m->health < m->species->health) {
            m->health = std::min(m->species->health, m->health + 4.0f);
            return fed();
        }
        if (food && m->inLove <= 0 && m->growth == 0 && sid == "nautilus") {
            m->inLove = 600;
            if (host_.mobParticles) host_.mobParticles("heart", *m, 7);
            return fed();
        }
        if (held == "shears" && (!m->body.isEmpty() || m->saddled)) {
            if (host_.dropItem) {
                if (!m->body.isEmpty()) host_.dropItem(m->body, m->x, m->y + 0.5, m->z);
                else if (const auto saddle = itemRegistry().find("saddle")) host_.dropItem(ItemStack(*saddle, 1), m->x, m->y + 0.5, m->z);
            }
            if (!m->body.isEmpty()) m->body = ItemStack();
            else m->saddled = false;
            return 3;
        }
        if (held == "saddle" && !m->saddled) {
            m->saddled = true;
            if (host_.sound) host_.sound(m->inWater ? "item.nautilus_saddle_underwater_equip" : "item.nautilus_saddle_equip", m->x, m->y, m->z, 0.5f, 1.0f, false);
            return 1;
        }
        if (held.ends_with("_nautilus_armor") && m->body.isEmpty()) {
            if (const auto it = itemRegistry().find(held)) m->body = ItemStack(*it, 1);
            if (host_.sound) host_.sound("item.armor.equip_nautilus", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        return food ? 0 : 6;
    }
    if (m != nullptr && !m->dead() && horseKind(m->species->id)) {
        const std::string sid = m->species->id;
        const bool adult = m->growth >= 0;
        if (adult && m->horseTamed && sneaking) return 8;
        if (const int love = m->inLove; !held.empty() && feedHorse(*m, held)) {
            if (m->inLove > love && host_.mobParticles) host_.mobParticles("heart", *m, 7);
            if (host_.sound) host_.sound(mobSound(*m, "eat"), m->x, m->y, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, false);
            return 1;
        }
        if (!held.empty() && !m->horseTamed) {  // makeMad: it rears, angry
            if (m->standCounter == 0) m->standCounter = 1;
            if (host_.sound) host_.sound(mobSound(*m, "angry"), m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 5;
        }
        if (!adult) return 0;
        if (held == "shears" && !sneaking && (!m->body.isEmpty() || m->saddled)) {  // (shears take off the body item first, then the saddle)
            const bool body = !m->body.isEmpty();
            const std::string what = body ? m->body.type().name : "saddle";
            if (host_.dropItem) {
                if (body) host_.dropItem(m->body, m->x, m->y + 0.5, m->z);
                else if (const auto saddle = itemRegistry().find("saddle")) host_.dropItem(ItemStack(*saddle, 1), m->x, m->y + 0.5, m->z);
            }
            if (body) m->body = ItemStack();
            else m->saddled = false;
            if (host_.sound) host_.sound(!body ? "item.saddle.unequip" : isLlama(sid) ? "item.llama_carpet.unequip" : "item.horse_armor.unequip", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 3;
        }
        if (held == "saddle" && !m->saddled && !isLlama(sid)) {  // Saddleable: on it goes
            m->saddled = m->persistent = true;
            if (host_.sound) host_.sound(camelKind(sid) ? "entity." + sid + ".saddle" : std::string("entity.horse.saddle"), m->x, m->y, m->z, 0.5f, 1.0f, false);
            return 1;
        }
        const bool armour = sid == "horse" && held.ends_with("_horse_armor"), carpet = isLlama(sid) && held.ends_with("_carpet");
        if ((armour || carpet) && m->body.isEmpty()) {
            if (const auto it = itemRegistry().find(held)) m->body = ItemStack(*it, 1);
            if (host_.sound) host_.sound(armour ? "entity.horse.armor" : "entity.llama.swag", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        if (held == "chest" && chestedKind(sid) && !m->chested) {  // AbstractChestedHorse.equipChest
            m->chested = true;
            m->cartItems = std::make_shared<SimpleContainer>(15);
            if (host_.sound) host_.sound(mobSound(*m, "chest"), m->x, m->y, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, false);
            return 1;
        }
        return 6;  // doPlayerRide
    }
    if (m != nullptr && !m->dead() && m->growth >= 0 && (std::string_view(m->species->id) == "pig" || std::string_view(m->species->id) == "strider")) {
        if (held == "saddle" && !m->saddled) {  // Saddleable: on it goes
            m->saddled = true;
            m->persistent = true;
            if (host_.sound) host_.sound("entity." + std::string(m->species->id) + ".saddle", m->x, m->y, m->z, 0.5f, 1.0f, false);
            return 1;
        }
        if (m->saddled && held != "carrot" && held != "potato" && held != "beetroot" && held != "warped_fungus") return 6;  // Pig / Strider.mobInteract
    }
    // ZombieVillager.mobInteract: a golden apple to one with weakness starts the cure, 3600 to 6000 ticks (the weakness goes)
    if (m != nullptr && !m->dead() && held == "golden_apple" && std::string_view(m->species->id) == "zombie_villager" && m->weakness > 0 && m->conversion < 0) {
        m->conversion = 3600 + randomInt(2401);
        m->weakness = 0;
        m->persistent = true;
        (void)addEffect(m->id, StatusEffect{"strength", std::min(difficulty_ - 1, 0), m->conversion, false});  // (startConverting: strength while it cures; level I at most)
        const float volume = 1.0f + random();
        const float pitch = random() * 0.7f + 0.3f;
        if (host_.sound) host_.sound("entity.zombie_villager.cure", m->x, m->eyeY(), m->z, volume, pitch, true);
        return 1;
    }
    if (m != nullptr && !m->dead() && (held == "flint_and_steel" || held == "fire_charge") && (m->species->traits & kMobCreeper) != 0) {  // Creeper.mobInteract (#creeper_igniters)
        if (host_.sound) host_.sound(held == "fire_charge" ? "item.firecharge.use" : "item.flintandsteel.use", m->x, m->y, m->z, 1.0f, random() * 0.4f + 0.8f, false);
        m->ignited = true;
        return held == "fire_charge" ? 1 : 3;
    }
    if (m == nullptr || m->dead() || (m->species->kind != MobKind::Passive && m->species->id != std::string("wolf") && m->species->id != std::string("hoglin"))) return 0;
    const std::string species = m->species->id;
    if (species == "villager" || species == "wandering_trader") {  // Villager.mobInteract: a baby or one without trades shakes its head
        if (m->growth < 0 || m->trades.empty()) {
            if (host_.sound) host_.sound("entity.villager.no", m->x, m->y + 1.0, m->z, 1.0f, 1.0f, false);
            return 0;
        }
        return 4;
    }
    if (species == "happy_ghast") {  // HappyGhast.mobInteract: an adult takes a harness; shears take it off; harnessed, it is ridden; a ghastling eats snowballs and grows
        const bool harnessed = !m->body.isEmpty() && m->body.type().name.ends_with("_harness");
        if (m->growth >= 0) {  // (Entity.interact: the mobs on the player's leads are tied to it instead)
            int tied = 0;
            for (Mob& o : mobs_) {
                if (o.leash == 1 && !o.dead() && &o != m) o.leash = 3, o.leashHolder = m->id, ++tied;
            }
            if (tied > 0) {
                if (host_.sound) host_.sound("item.lead.tied", m->x, m->y, m->z, 1.0f, 1.0f, false);
                return 5;
            }
        }
        if (m->growth >= 0 && !harnessed && held.ends_with("_harness")) {
            if (const auto item = itemRegistry().find(held)) m->body = ItemStack(*item, 1);
            m->persistent = true;
            if (host_.sound) host_.sound("entity.happy_ghast.equip", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        if (harnessed && held == "shears") {
            if (host_.dropItem) host_.dropItem(m->body, m->x, m->y + 1.0, m->z);
            m->body = ItemStack();
            if (host_.sound) host_.sound("entity.happy_ghast.unequip", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 3;
        }
        if (harnessed && !sneaking) {  // (HappyGhast.addPassenger)
            if (host_.sound) host_.sound("entity.happy_ghast.harness_goggles_down", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 6;
        }
        if (held == "snowball" && m->growth < 0) {
            m->growth += static_cast<int>(static_cast<float>(-m->growth / 20) * 0.1f) * 20;
            if (host_.sound) host_.sound("entity.happy_ghast.ambient", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        return 0;
    }
    if (species == "parrot") {  // Parrot.mobInteract: seeds tame it one time in 10; a cookie poisons it to death; tamed, a click sits it down or up
        if (held == "cookie") {
            (void)addEffect(m->id, StatusEffect{"poison", 0, 900, false});
            m->invulnerable = 0;
            hurt(m->id, 1000.0f, m->x, m->z, 0.0f, true, true);
            return 1;
        }
        const bool seeds = held == "wheat_seeds" || held == "melon_seeds" || held == "pumpkin_seeds" || held == "beetroot_seeds" || held == "torchflower_seeds" || held == "pitcher_pod";
        if (!m->tamed && seeds) {
            if (host_.sound) host_.sound("entity.parrot.eat", m->x, m->y, m->z, 1.0f, 1.0f + (random() - random()) * 0.2f, false);
            if (randomInt(10) == 0) {
                m->tamed = true, m->seat = static_cast<std::uint8_t>(seat);
                tell("tame_animal", *m);
                m->sitting = true;
                m->persistent = true;
            }
            if (host_.mobParticles) host_.mobParticles(m->tamed ? "heart" : "smoke", *m, 7);
            return 1;
        }
        if (m->tamed) {
            m->sitting = !m->sitting;
            return 5;
        }
        return 0;
    }
    if (species == "wolf" || species == "cat") {  // Wolf / Cat.mobInteract
        const bool food = species == "wolf" ? held == "bone" : held == "cod" || held == "salmon";
        if (!m->tamed) {
            if (!food || m->angry > 0 || m->growth < 0) return 0;
            if (randomInt(3) == 0) {  // tamed one time in three: it sits, and a wolf's health becomes 40
                m->tamed = true, m->seat = static_cast<std::uint8_t>(seat);
                tell("tame_animal", *m);
                m->sitting = true;
                m->persistent = true;
                m->angry = 0;
                m->target = 0;
                if (species == "wolf") m->health = 40.0f;
                m->path.clear();
            }
            if (host_.mobParticles) host_.mobParticles(m->tamed ? "heart" : "smoke", *m, 7);  // (TamableAnimal.spawnTamingParticles)
            return 1;
        }
        if (species == "wolf" && held == "wolf_armor" && m->body.isEmpty() && m->growth >= 0) {  // Wolf.mobInteract: on it goes
            if (const auto it = itemRegistry().find(held)) m->body = ItemStack(*it, 1);
            if (host_.sound) host_.sound("item.armor.equip_wolf", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        if (species == "wolf" && held == "shears" && !m->body.isEmpty()) {
            if (host_.dropItem) host_.dropItem(std::exchange(m->body, ItemStack()), m->x, m->y + 0.5, m->z);
            if (host_.sound) host_.sound("item.armor.unequip_wolf", m->x, m->y, m->z, 1.0f, 1.0f, false);
            tell("player_sheared_equipment", *m, "wolf_armor");
            return 3;
        }
        if (species == "wolf" && held == "armadillo_scute" && m->sitting && m->body.isDamaged()) {  // an eighth of it mended
            m->body.damage = std::max(0, m->body.damage - m->body.maxDamage() / 8);
            if (host_.sound) host_.sound("item.wolf_armor.repair", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
        for (int c = 0; c < 16; ++c) {  // the collar takes a dye
            if (held != std::string(kDyeNames[static_cast<std::size_t>(c)]) + "_dye" || m->collar == c) continue;
            m->collar = c;
            return 1;
        }
        const float max = species == "wolf" ? 40.0f : m->species->health;
        if (isFoodOf(species, held) && m->health < max) {  // food heals (ponytail: by 4, not the food's nutrition)
            m->health = std::min(max, m->health + 4.0f);
            return 1;
        }
        if (!isFoodOf(species, held) || m->growth != 0 || m->inLove > 0) {
            m->sitting = !m->sitting;
            m->path.clear();
            m->targetMob = 0;
            return 5;
        }
    }
    if (species == "sheep" && held.ends_with("_dye") && !m->sheared) {  // DyeItem.interactLivingEntity: a sheep with its wool takes the dye
        for (int c = 0; c < 16; ++c) {
            if (held != std::string(kDyeNames[static_cast<std::size_t>(c)]) + "_dye" || m->color == c) continue;
            m->color = c;
            if (host_.sound) host_.sound("item.dye.use", m->x, m->y, m->z, 1.0f, 1.0f, false);
            return 1;
        }
    }
    if (species == "sheep" && held == "shears" && m->growth >= 0 && !m->sheared) {  // Sheep.shear: one to three wool
        m->sheared = true;
        if (host_.sound) host_.sound("entity.sheep.shear", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        const auto wool = itemRegistry().find(std::string(kDyeNames[static_cast<std::size_t>(std::clamp(m->color, 0, 15))]) + "_wool");
        const int n = 1 + randomInt(3);
        for (int i = 0; i < n && wool && host_.dropItem; ++i) host_.dropItem(ItemStack(*wool, 1), m->x, m->y + 1.0, m->z);
        return 3;
    }
    if ((species == "cow" || species == "mooshroom" || species == "goat") && held == "bucket" && m->growth >= 0) {  // Cow / Goat.mobInteract: milk
        if (host_.sound) host_.sound(species == "goat" ? mobSound(*m, "milk") : std::string("entity.cow.milk"), m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        return 2;
    }
    if (species == "mooshroom" && m->variant == "brown" && host_.stewOf && !held.empty()) {  // MushroomCow.mobInteract: a flower goes into its next bowl (kept as the stew it `carried`)
        if (ItemStack stew = host_.stewOf(held); !stew.isEmpty()) {
            if (!m->carried.isEmpty()) {  // (it has had one)
                if (host_.mobParticles) host_.mobParticles("smoke", *m, 2);
                return 0;
            }
            m->carried = std::move(stew);
            if (host_.mobParticles) host_.mobParticles("effect", *m, 4);
            if (host_.sound) host_.sound("entity.mooshroom.eat", m->x, m->y + 0.5, m->z, 2.0f, 1.0f, false);
            return 1;
        }
    }
    if (species == "mooshroom" && held == "bowl" && m->growth >= 0 && !m->carried.isEmpty()) {
        if (host_.sound) host_.sound("entity.mooshroom.suspicious_milk", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        return 13;
    }
    if (species == "mooshroom" && held == "bowl" && m->growth >= 0) {
        if (host_.sound) host_.sound("entity.mooshroom.milk", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        return 11;
    }
    if (species == "mooshroom" && held == "shears" && m->growth >= 0) {  // MushroomCow.shear: five of its mushrooms, and it is a cow
        if (host_.sound) host_.sound("entity.mooshroom.shear", m->x, m->y + 0.5, m->z, 1.0f, 1.0f, false);
        if (host_.mobParticles) host_.mobParticles("explosion", *m, 1);
        const auto mushroom = itemRegistry().find(m->variant == "brown" ? "brown_mushroom" : "red_mushroom");
        for (int i = 0; i < 5 && mushroom && host_.dropItem; ++i) host_.dropItem(ItemStack(*mushroom, 1), m->x, m->y + static_cast<double>(m->height), m->z);
        m->species = mobSpecies("cow");
        m->variant.clear();
        m->carried = ItemStack();
        return 3;
    }
    if (species == "armadillo" && held == "brush" && m->growth >= 0) {  // Armadillo.brushOffScute
        if (host_.sound) host_.sound("entity.armadillo.brush", m->x, m->y, m->z, 1.0f, 1.0f, false);
        if (const auto scute = itemRegistry().find("armadillo_scute"); scute && host_.dropItem) host_.dropItem(ItemStack(*scute, 1), m->x, m->y + 0.2, m->z);
        return 12;
    }
    if (!isFoodOf(species, held)) return 0;
    const int fed = species == "axolotl" ? 10 : 1;  // (its fish came in a bucket: the water is left)
    if (m->growth == 0 && m->inLove <= 0) {  // Animal.setInLove (entity event 18: seven hearts)
        m->inLove = 600;
        if (host_.mobParticles) host_.mobParticles("heart", *m, 7);
        return fed;
    }
    if (m->growth < 0) {  // Animal: food makes a baby grow a tenth of what it has left
        m->growth += static_cast<int>((-m->growth / 20) * 0.1f) * 20;
        return fed;
    }
    return 0;
}

// DifficultyInstance.calculateDifficulty: the world's age, how long players have been about the place, and the moon.
float Mobs::effectiveDifficulty(double x, double z) const {
    if (difficulty_ <= 0) return 0.0f;
    const long long day = std::max(0LL, dayTime_);
    const float g = std::clamp(static_cast<float>(day - 72000) / 1440000.0f, 0.0f, 1.0f) * 0.25f;
    static constexpr float kMoon[8] = {1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};
    float h = host_.inhabited ? std::clamp(static_cast<float>(host_.inhabited(x, z)) / 3600000.0f, 0.0f, 1.0f) * (difficulty_ == 3 ? 1.0f : 0.75f) : 0.0f;
    h += std::clamp(kMoon[(day / 24000) % 8] * 0.25f, 0.0f, g);
    if (difficulty_ == 1) h *= 0.5f;
    return static_cast<float>(difficulty_) * (0.75f + g + h);
}

float Mobs::specialMultiplier(const Mob& m) const {  // DifficultyInstance.getSpecialMultiplier
    const float effective = effectiveDifficulty(m.x, m.z);
    return effective < 2.0f ? 0.0f : effective > 4.0f ? 1.0f : (effective - 2.0f) / 2.0f;
}

// Mob.populateDefaultEquipmentEnchantments (the kinds whose finalizeSpawn calls it): the weapon one time in four and each piece of armour
// (feet first) one time in two, times the special multiplier, get the mob_spawn_equipment provider's enchantments, at a cost of 5 to
// 5 + 17 x that multiplier. ponytail: the enchanting table's enchantments stand in for #on_mob_spawn_equipment, as the loot's do.
void Mobs::enchantSpawnGear(Mob& m, bool always) {
    static const char* const kKinds[] = {"zombie", "husk", "drowned", "frostbite", "zombie_villager", "zombified_piglin", "skeleton", "stray", "bogged",
                                         "wither_skeleton", "piglin", "vindicator", "pillager"};
    const std::string_view id = m.species->id;
    const auto all = currentEnchantments();
    if (loading_ || !all || std::none_of(std::begin(kKinds), std::end(kKinds), [&](const char* k) { return id == k; })) return;
    const float special = specialMultiplier(m);
    for (std::size_t g : {4, 3, 2, 1, 0}) {
        const std::string& name = g == 4 ? m.mainHand : m.armor[g];
        if (name.empty() || (!always && random() >= (g == 4 ? 0.25f : 0.5f) * special)) continue;
        const auto item = itemRegistry().find(name);
        if (!item) continue;
        ItemStack stack(*item, 1);
        const int cost = 5 + randomInt(static_cast<int>(17.0f * special) + 1);
        worldgen::XoroshiroRandomSource r(static_cast<std::int64_t>(randomInt(1 << 30)) << 32 | randomInt(1 << 30));
        std::vector<std::pair<std::string, int>> list;
        const auto packs = all->spawnGear(r, stack, special);  // (a data pack's provider)
        for (const auto& [def, level] : packs ? *packs : all->select(r, stack, cost)) list.emplace_back(def->id, level);
        setEnchantments(stack, list);
        m.gearComponents[g] = {name, stack.components};
    }
}

// Mob.populateDefaultEquipmentSlots and each kind's own: armour by the local difficulty, and the weapon the kind holds.
void Mobs::equip(Mob& m) {
    const std::string id = m.species->id;
    if (id == "tadpole") m.growth = 24000;
    if (id == "parrot") {  // (Parrot.finalizeSpawn: one of the five colours)
        static const char* const kColours[5] = {"red_blue", "blue", "green", "yellow_blue", "gray"};
        m.variant = kColours[randomInt(5)];
    }
    if (id == "tropical_fish") {  // TropicalFish.finalizeSpawn: nine in ten are one of the 22 common fish, the rest any pattern in any two colours.
        // The variant is the game's packed int: shape (0 small, 1 large) | pattern << 8 | base dye << 16 | pattern dye << 24.
        static constexpr int kCommon[22][4] = {{1, 1, 1, 7},  {1, 0, 7, 7},  {1, 0, 7, 11}, {1, 5, 0, 7},  {0, 1, 11, 7}, {0, 0, 1, 0},  {0, 5, 6, 3},  {1, 3, 10, 4},
                                               {1, 5, 0, 14}, {0, 5, 0, 4},  {1, 2, 0, 7},  {1, 5, 0, 1},  {0, 3, 9, 6},  {0, 4, 5, 3},  {1, 4, 14, 0}, {0, 2, 7, 14},
                                               {1, 3, 14, 0}, {1, 0, 0, 4},  {0, 0, 14, 0}, {0, 1, 7, 0},  {0, 3, 9, 4},  {1, 0, 4, 4}};
        const int* c = kCommon[randomInt(22)];
        const int pick[4] = {randomInt(2), randomInt(6), randomInt(16), randomInt(16)};
        if (random() >= 0.9f) c = pick;
        m.variant = std::to_string(c[0] | c[1] << 8 | c[2] << 16 | c[3] << 24);
    }
    if (id == "turtle") m.home = std::array<int, 3>{fl(m.x), fl(m.y), fl(m.z)};  // (Turtle.finalizeSpawn: setHomePos)  // (Tadpole.ageUp at 24000 ticks: counted down in growth, which does not make it a baby)
    if (id == "zombie_nautilus" && host_.biomeIn && host_.biomeIn(fl(m.x), fl(m.y), fl(m.z), "spawns_coral_variant_zombie_nautilus")) m.variant = "warm";
    if (id == "goat") m.screaming = random() < 0.02f;  // (Goat.finalizeSpawn)
    if (id == "fox" && host_.pickVariant) m.variant = host_.pickVariant("fox", fl(m.x), fl(m.y), fl(m.z));  // (Fox.finalizeSpawn: snow in #spawns_snow_foxes)
    if (id == "axolotl") {  // (Axolotl.finalizeSpawn: lucy, wild, gold or cyan; blue one time in 1200)
        static const char* const kCommon[4] = {"lucy", "wild", "gold", "cyan"};
        m.variant = randomInt(1200) == 0 ? "blue" : kCommon[randomInt(4)];
    }
    if (id == "zombie" || id == "husk" || id == "frostbite" || id == "zombie_villager") m.breaksDoors = random() < specialMultiplier(m) * 0.1f;  // (Zombie.finalizeSpawn: setCanBreakDoors)
    if (id == "panda") {  // Panda.finalizeSpawn: two genes (Gene.getRandom: of 16, lazy, worried, playful and aggressive one each, weak five, brown two, normal five)
        const auto gene = [this] {
            const int i = randomInt(16);
            return std::string(i == 0 ? "lazy" : i == 1 ? "worried" : i == 2 ? "playful" : i == 4 ? "aggressive" : i < 9 ? "weak" : i < 11 ? "brown" : "normal");
        };
        m.variant = gene();
        m.hiddenGene = gene();
        if (pandaGene(m) == "weak") m.health = m.maxHealth = 10.0f;  // (Panda.setAttributes)
    }
    if ((id == "pig" || id == "cow" || id == "chicken" || id == "wolf" || id == "cat" || id == "frog") && host_.pickVariant) {  // (VariantUtils.selectVariantToSpawn)
        const std::string v = host_.pickVariant(id, fl(m.x), fl(m.y), fl(m.z));
        if (!v.empty()) m.variant = v;
    }
    if (const auto voices = voicesOf(id); !voices.empty()) {  // (each kind's SoundVariants.pickRandomSoundVariant: the classic one as likely as another)
        const int pick = randomInt(static_cast<int>(voices.size()) + 1);
        m.voice = pick == 0 ? "" : voices[static_cast<std::size_t>(pick) - 1];
    }
    if (id == "sheep") {  // Sheep.getRandomSheepColor: black, gray or light gray 5 % each, brown 3 %, pink 0.164 %, else white
        const int r = randomInt(100);
        m.color = r < 5 ? 15 : r < 10 ? 7 : r < 15 ? 8 : r < 18 ? 12 : randomInt(500) == 0 ? 6 : 0;
        return;
    }
    if (id == "vex") m.mainHand = "iron_sword";  // (Vex.populateDefaultEquipmentSlots)
    if (id == "sulfur_cube") {  // (SulfurCube.finalizeSpawn: a grown one; its babies come from a split)
        setSlimeSize(m, 2);
        return;
    }
    if ((m.species->traits & kMobSlime) != 0) {  // Slime.finalizeSpawn: 1, 2 or 4 (the bigger more likely on a harder place)
        int i = randomInt(3);
        if (i < 2 && random() < 0.5f * specialMultiplier(m)) ++i;
        setSlimeSize(m, 1 << i);
        return;
    }
    if (id == "horse") {  // Horse.finalizeSpawn: a coat and markings; AbstractHorse.randomizeAttributes: health 15..30, speed 0.1125..0.3375, jump strength 0.4..1.0
        const int coat = randomInt(7);
        m.coat = coat | randomInt(5) << 8;
        m.health = 15.0f + static_cast<float>(randomInt(8));
        m.health += static_cast<float>(randomInt(9));
        m.maxHealth = m.health;
        m.rideSpeed = (0.45f + random() * 0.3f + random() * 0.3f + random() * 0.3f) * 0.25f;
        m.rideJump = 0.4f + random() * 0.2f + random() * 0.2f + random() * 0.2f;
        return;
    }
    if (camelKind(id)) {  // (no taming: a saddle is enough)
        m.horseTamed = true;
        m.rideSpeed = 0.09f;
        m.rideJump = 0.42f;
        return;
    }
    if (id == "vex") {  // Vex.setLimitedLife: 30 to 119 seconds (ponytail: then it is gone, not hurt to death)
        m.despawnDelay = 20 * (30 + randomInt(90));
        return;
    }
    if (isLlama(id)) {  // Llama.finalizeSpawn: strength 1..3 (1..5 one time in 25), a coat, health 15..30; speed 0.175, jump 0.5
        const int top = random() < 0.04f ? 5 : 3;
        m.strength = 1 + randomInt(top);
        m.coat = randomInt(4);
    }
    if (id == "donkey" || id == "mule" || isLlama(id)) {  // AbstractChestedHorse: fixed speed 0.175 and jump 0.5
        m.health = 15.0f + static_cast<float>(randomInt(8));
        m.health += static_cast<float>(randomInt(9));
        m.maxHealth = m.health;
        m.rideSpeed = 0.175f;
        m.rideJump = 0.5f;
        return;
    }
    if (!loading_ && id == "strider" && m.growth >= 0) {  // Strider.finalizeSpawn: one in thirty is ridden by a zombified piglin, saddled; one in ten of the rest by its young
        if (difficulty_ > 0 && randomInt(30) == 0) {
            if (Mob* rider = spawn("zombified_piglin", m.x, m.y, m.z, m.persistent)) {
                rider->mainHand = "warped_fungus_on_a_stick";
                m.saddled = true;
                (void)seatRider(m, *rider);
            }
        } else if (randomInt(10) == 0) {
            loading_ = true;  // (the young one draws no rider of its own)
            Mob* young = spawn("strider", m.x, m.y, m.z, m.persistent);
            loading_ = false;
            if (young != nullptr) {
                young->growth = -24000;
                young->fitSize();
                (void)seatRider(m, *young);
            }
        }
        return;
    }
    if (id == "skeleton" || id == "stray" || id == "bogged") m.mainHand = "bow";
    else if (id == "wither_skeleton") m.mainHand = "stone_sword";
    else if (id == "zombified_piglin") m.mainHand = randomInt(20) == 0 ? "golden_spear" : "golden_sword";
    else if (id == "pillager") m.mainHand = "crossbow";
    else if (id == "illusioner") m.mainHand = "bow";
    else if (id == "vindicator") m.mainHand = "iron_axe";
    else if (id == "piglin") m.mainHand = random() < 0.5f ? "crossbow" : randomInt(10) == 0 ? "golden_spear" : "golden_sword";  // Piglin.createSpawnWeapon
    else if (id == "piglin_brute") m.mainHand = "golden_axe";
    // Spider.finalizeSpawn: a skeleton rides one in a hundred. Zombie.finalizeSpawn: one in twenty is a baby (it never grows up), and one
    // baby in twenty rides a chicken near (within 5 across, 3 up or down, not ridden), else one in twenty of the rest a new one. A baby
    // zombie is half again as fast (Zombie.SPEED_MODIFIER_BABY, in tickMob).
    if (!loading_ && id == "spider" && random() < 0.01f) {
        if (Mob* rider = spawn("skeleton", m.x, m.y, m.z, m.persistent)) (void)seatRider(m, *rider);
    }
    if (!loading_ && (id == "zombie" || id == "husk" || id == "zombie_villager" || id == "drowned" || id == "frostbite") && random() < 0.05f) {
        m.growth = -2000000000;  // (100,000 days: a zombie's baby stays one)
        m.fitSize();
        if (id != "drowned" && random() < 0.05f) {
            Mob* near = nullptr;
            for (Mob& c : mobs_) {
                if (!c.dead() && std::string_view(c.species->id) == "chicken" && c.passenger == 0 && std::abs(c.x - m.x) <= 5.0 && std::abs(c.y - m.y) <= 3.0 && std::abs(c.z - m.z) <= 5.0) {
                    near = &c;
                    break;
                }
            }
            if (near != nullptr && seatRider(*near, m)) near->persistent = m.persistent;
        } else if (id != "drowned" && random() < 0.05f) {
            if (Mob* chicken = spawn("chicken", m.x, m.y, m.z, m.persistent)) (void)seatRider(*chicken, m);
        }
    }
    if (id == "drowned") {  // Drowned: a trident or a fishing rod one time in ten
        if (random() > 0.9f) m.mainHand = randomInt(16) < 10 ? "trident" : "fishing_rod";
        if (random() < 0.03f) m.offHand = "nautilus_shell", m.keepsGear[5] = true;
        // Drowned.finalizeSpawn: half of the grown ones with a trident that came by themselves ride a zombie nautilus, but not in rivers.
        if (natural_ && m.mainHand == "trident" && m.growth >= 0 && m.vehicle == 0 && random() < 0.5f &&
            !(host_.biomeIn && host_.biomeIn(fl(m.x), fl(m.y), fl(m.z), "more_frequent_drowned_spawns"))) {
            if (Mob* mount = spawn("zombie_nautilus", m.x, m.y, m.z, m.persistent)) m.vehicle = mount->id, mount->passenger = m.id;  // (m is not in the list yet)
        }
        return;
    }
    if (id == "frostbite") {  // Frostbite.populateDefaultEquipmentSlots: an ice ball one time in four, no armour
        if (random() > 0.75f) m.mainHand = "ice_ball";
        m.canPickUpLoot = random() < 0.55f * specialMultiplier(m);
        return;
    }
    const bool zombie = id == "zombie" || id == "husk" || id == "zombie_villager";
    if (!zombie && id != "skeleton" && id != "stray" && id != "bogged") return;
    const float special = specialMultiplier(m);
    m.canPickUpLoot = random() < 0.55f * special;  // (Zombie / AbstractSkeleton.finalizeSpawn)
    if (random() < 0.15f * special) {
        int tier = randomInt(2);
        const float stop = difficulty_ == 3 ? 0.1f : 0.25f;
        for (int i = 0; i < 3; ++i) {
            if (random() < 0.095f) ++tier;
        }
        static const char* const kTiers[5] = {"leather_", "golden_", "chainmail_", "iron_", "diamond_"};
        static const char* const kPieces[4] = {"helmet", "chestplate", "leggings", "boots"};
        bool first = true;
        for (int slot = 3; slot >= 0; --slot) {  // feet, legs, chest, head
            if (!first && random() < stop) break;
            first = false;
            m.armor[static_cast<std::size_t>(slot)] = std::string(kTiers[std::min(tier, 4)]) + kPieces[slot];
        }
    }
    if (zombie && random() < (difficulty_ == 3 ? 0.05f : 0.01f)) {
        const int pick = randomInt(6);
        m.mainHand = pick == 0 ? "iron_sword" : pick == 1 ? "iron_spear" : "iron_shovel";
    }
}

namespace {
int gearSlotOf(const std::string& item) {  // 0 to 3: the armour slots from the head down; 4: the main hand; 5: the off hand
    static const char* const kPieces[4] = {"_helmet", "_chestplate", "_leggings", "_boots"};
    for (int i = 0; i < 4; ++i) {
        if (item.ends_with(kPieces[i])) return i;
    }
    return item == "shield" ? 5 : 4;
}
}  // namespace

void Mobs::lendGear(Mob& m, const std::vector<ItemStack>& items) {
    m.lentGear = true;
    for (const ItemStack& s : items) {
        if (s.isEmpty()) continue;
        setGear(m, static_cast<std::size_t>(gearSlotOf(s.type().name)), s);
    }
}

// Mob.equipItemIfPossible and canReplaceCurrentItem: armour by defence, then toughness; a hand's by the weapon its kind likes best, then the
// bigger blow; of two alike the one with more enchantments, then the less worn, then the named one. Nothing takes the off hand's place.
bool Mobs::offerItem(Mob& m, const ItemStack& item, ItemStack& swapped) {
    swapped = ItemStack();
    if (item.isEmpty() || m.dead()) return false;
    const auto slot = static_cast<std::size_t>(gearSlotOf(item.type().name));
    const ItemStack have = gearStack(m, slot);
    if (!have.isEmpty()) {
        if (slot == 5 || (slot < 4 && enchantmentLevel(have, "binding_curse") > 0)) return false;
        const auto alone = [&](const ItemStack& s, Attribute a) {
            AttributeBonuses b;
            const ItemStack none;
            std::array<const ItemStack*, 6> one;
            one.fill(&none);
            one[slot == 4 ? 0 : 5 - slot] = &s;  // (WornSlot: the main hand, the off hand, feet, legs, chest, head)
            b.update(one);
            return b.apply(a, 0.0);
        };
        const std::string_view id = m.species->id;
        const std::string likes = id == "skeleton" || id == "stray" || id == "bogged" || id == "parched" ? "skeleton"
                                  : id == "drowned" || id == "frostbite" || id == "piglin" || id == "pillager" ? std::string(id) : std::string();
        int better = 0;  // (above 0: the new one)
        const auto compare = [&better](double fresh, double old) {
            if (better == 0) better = fresh > old ? 1 : fresh < old ? -1 : 0;
        };
        if (slot == 4 && !likes.empty() && host_.itemInTag) {
            const std::string tag = likes + "_preferred_weapons";
            compare(host_.itemInTag(tag, item.type().name) ? 1.0 : 0.0, host_.itemInTag(tag, have.type().name) ? 1.0 : 0.0);
        }
        const Attribute first = slot == 4 ? Attribute::AttackDamage : Attribute::Armor;
        compare(alone(item, first), alone(have, first));
        if (slot < 4) compare(alone(item, Attribute::ArmorToughness), alone(have, Attribute::ArmorToughness));
        compare(static_cast<double>(enchantmentList(item).size()), static_cast<double>(enchantmentList(have).size()));
        compare(have.damage, item.damage);
        compare(item.customName.empty() ? 0.0 : 1.0, have.customName.empty() ? 0.0 : 1.0);
        if (better <= 0) return false;
    }
    swapped = have;
    setGear(m, slot, item);
    m.keepsGear[slot] = true;
    m.persistent = true;  // (Mob.pickUpItem: it stays)
    return true;
}

void Mobs::ownerFight(int id) {
    for (Mob& w : mobs_) {
        if (w.tamed && !w.sitting && !w.dead() && w.id != id && std::string_view(w.species->id) == "wolf") w.targetMob = id;
    }
}

// Animal.spawnChildFromBreeding: a baby between them, both parents wait five minutes, and one to seven points of experience.
// The horse family (Horse / Donkey / Llama.getBreedOffspring, AbstractHorse.setOffspringAttributes): a horse and a donkey make a mule;
// the foal's health, speed and jump strength come from its parents', a horse's coat and markings from one or the other (or new), a
// llama's strength up to the stronger parent's.
void Mobs::breed(Mob& a, Mob& b) {
    std::string id = a.species->id;
    if (id != std::string(b.species->id)) id = "mule";
    const double x = a.x, y = a.y, z = a.z;
    for (Mob* p : {&a, &b}) {
        p->growth = 6000;
        p->inLove = 0;
        p->breedTimer = 0;
    }
    if (host_.mobParticles) host_.mobParticles("heart", a, 7);  // (finalizeSpawnChildFromBreeding: entity event 18)
    tell("bred_animals", a, id);
    if (id == "frog" || id == "turtle") {  // (Frog.spawnChildFromBreeding / Turtle's breed goal: no baby; the one carries spawn or eggs to lay)
        a.hasEgg = true;
        if (host_.dropExperience) host_.dropExperience(1 + randomInt(7), x, y, z);
        return;
    }
    if (id == "sniffer") {  // Sniffer.spawnChildFromBreeding: an egg
        if (const auto egg = itemRegistry().find("sniffer_egg"); egg && host_.dropItem) host_.dropItem(ItemStack(*egg, 1), x, y + 0.5, z);
        if (host_.sound) host_.sound("block.sniffer_egg.plop", x, y, z, 1.0f, 0.4f + random() * 0.2f, false);
        if (host_.dropExperience) host_.dropExperience(1 + randomInt(7), x, y, z);
        return;
    }
    if (Mob* baby = spawn(id, x, y, z, false)) {
        if (id == "mooshroom") baby->variant = a.variant == b.variant && randomInt(1024) == 0 ? (a.variant == "brown" ? "red" : "brown") : randomInt(2) == 0 ? a.variant : b.variant;  // (MushroomCow.getOffspringVariant)
        if (id == "panda") {  // Panda.setGeneFromParents: one gene of each parent's two, which shows picked at random; one time in 32 each mutates
            const auto either = [this](const Mob& p) { return randomInt(2) == 0 ? p.variant : p.hiddenGene; };
            const bool first = randomInt(2) == 0;
            baby->variant = either(first ? a : b);
            baby->hiddenGene = either(first ? b : a);
            static const char* const kGenes[7] = {"normal", "lazy", "worried", "playful", "brown", "weak", "aggressive"};
            if (randomInt(32) == 0) baby->variant = kGenes[randomInt(7)];
            if (randomInt(32) == 0) baby->hiddenGene = kGenes[randomInt(7)];
            baby->health = baby->maxHealth = pandaGene(*baby) == "weak" ? 10.0f : 20.0f;
        }
        if (id == "axolotl") {
            static const char* const kCommon[4] = {"lucy", "wild", "gold", "cyan"};
            baby->variant = randomInt(1200) == 0 ? "blue" : random() < 0.5f ? a.variant : b.variant;
            if (baby->variant != "blue" && std::none_of(std::begin(kCommon), std::end(kCommon), [&](const char* c) { return baby->variant == c; })) baby->variant = kCommon[randomInt(4)];
        }
        baby->growth = -24000;
        baby->fitSize();
        if (id == "sheep") {  // (Sheep.getOffspringColor: the parents' two dyes crafted together, if a dye comes of it; else one parent's)
            // ponytail: the game's two-dye recipes written out (white, orange, magenta, light blue, yellow, lime, pink, gray, light gray, cyan,
            // purple, blue, brown, green, red, black are 0 to 15), not looked up: a data pack's recipe would be missed.
            static constexpr int kMix[][3] = {{7, 0, 8}, {15, 0, 7}, {11, 0, 3}, {13, 0, 5}, {14, 0, 6}, {14, 4, 1}, {10, 6, 2}, {11, 14, 10}, {11, 13, 9}};
            int mixed = -1;
            for (const auto& m : kMix) {
                if ((a.color == m[0] && b.color == m[1]) || (a.color == m[1] && b.color == m[0])) mixed = m[2];
            }
            baby->color = mixed >= 0 ? mixed : random() < 0.5f ? a.color : b.color;
        }
        if (id == "pig" || id == "cow" || id == "chicken" || id == "wolf" || id == "cat" || id == "fox") baby->variant = random() < 0.5f ? a.variant : b.variant;  // (getBreedOffspring: one parent's variant)
        if (id != "wolf") baby->voice.clear();  // (only a pup draws a voice of its own)
        if (horseFamily(id) && !camelKind(id)) {
            const auto rolls = [&] {
                const double r0 = random(), r1 = random(), r2 = random();
                return std::array<double, 3>{r0, r1, r2};
            };
            baby->maxHealth = static_cast<float>(horseOffspring(a.topHealth(), b.topHealth(), 15.0, 30.0, rolls()));
            baby->health = baby->maxHealth;
            baby->rideJump = static_cast<float>(horseOffspring(a.rideJump, b.rideJump, 0.4, 1.0, rolls()));
            baby->rideSpeed = static_cast<float>(horseOffspring(a.rideSpeed, b.rideSpeed, 0.1125, 0.3375, rolls()));
            if (id == "horse") {
                const int c = randomInt(9);
                const int coat = c < 4 ? (a.coat & 0xFF) : c < 8 ? (b.coat & 0xFF) : randomInt(7);
                const int k = randomInt(5);
                const int marks = k < 2 ? a.coat >> 8 : k < 4 ? b.coat >> 8 : randomInt(5);
                baby->coat = coat | marks << 8;
            } else if (isLlama(id)) {
                int s = randomInt(std::max(1, std::max(a.strength, b.strength))) + 1;
                if (random() < 0.03f) ++s;
                baby->strength = std::clamp(s, 1, 5);
                baby->coat = random() < 0.5f ? a.coat : b.coat;
            }
        }
    }
    if (host_.dropExperience) host_.dropExperience(1 + randomInt(7), x, y, z);
}

float RidingJump::tick(bool jumping) {
    float jump = 0.0f;
    if (ticks < 0 && ++ticks == 0) scale = 0.0f;
    if (was && !jumping) {
        ticks = -10;
        const int amount = static_cast<int>(std::floor(scale * 100.0f));
        jump = amount >= 90 ? 1.0f : 0.4f + 0.4f * static_cast<float>(amount) / 90.0f;
    } else if (!was && jumping) {
        ticks = 0;
        scale = 0.0f;
    } else if (was) {
        ++ticks;
        scale = ticks < 10 ? static_cast<float>(ticks) * 0.1f : 0.8f + 2.0f / static_cast<float>(ticks - 9) * 0.1f;
    }
    was = jumping;
    return jump;
}

std::string pandaGene(const Mob& m) {
    if (m.variant != "brown" && m.variant != "weak") return m.variant == "plains" ? std::string("normal") : m.variant;
    return m.variant == m.hiddenGene ? m.variant : std::string("normal");
}

std::string mobScoreHolder(const Mob& m) {
    char text[40];
    std::snprintf(text, sizeof text, "%08x-%04x-%04x-%04x-%012llx", static_cast<unsigned>(m.uuid >> 32), static_cast<unsigned>((m.uuid >> 16) & 0xFFFF), static_cast<unsigned>(m.uuid & 0xFFFF),
                  0x8000u, static_cast<unsigned long long>(m.uuid & 0xFFFFFFFFFFFFull));
    return text;
}

bool horseFamily(const std::string& id) { return id == "horse" || id == "donkey" || id == "mule" || isLlama(id) || camelKind(id); }
bool chestedKind(const std::string& id) { return id == "donkey" || id == "mule" || isLlama(id); }

double horseOffspring(double a, double b, double min, double max, const std::array<double, 3>& rolls) {
    a = std::clamp(a, min, max);
    b = std::clamp(b, min, max);
    const double margin = 0.15 * (max - min), range = std::abs(a - b) + margin * 2.0;
    const double v = (a + b) / 2.0 + range * ((rolls[0] + rolls[1] + rolls[2]) / 3.0 - 0.5);
    return v > max ? max - (v - max) : v < min ? min + (min - v) : v;
}

int horseColumns(const Mob& m) {
    if (!m.chested) return 0;
    return isLlama(m.species->id) ? std::clamp(m.strength, 1, 5) : 5;
}

std::optional<std::array<double, 3>> findRandomTeleportSpot(const Level& level, double x, double y, double z, int reach, std::mt19937& rng) {
    // ponytail: the spot is one cell (feet, head and the block under them), not the whole body box; the player stands in the cell's middle.
    const BlockRegistry& registry = blockRegistry();
    const int bx0 = static_cast<int>(std::floor(x)), by0 = static_cast<int>(std::floor(y)), bz0 = static_cast<int>(std::floor(z));
    std::uniform_int_distribution<int> offset(-reach, reach);
    for (int tries = 0; tries < 16; ++tries) {
        const int dx = offset(rng);
        const int dy = offset(rng);
        const int dz = offset(rng);
        const int bx = bx0 + dx, by = by0 + dy, bz = bz0 + dz;
        if (!level.isLoaded(bx, bz)) continue;
        if (registry.isAir(level.block(bx, by, bz)) && registry.isAir(level.block(bx, by + 1, bz)) && registry.state(level.block(bx, by - 1, bz)).has(kStateFullCollision)) {
            return std::array<double, 3>{bx + 0.5, static_cast<double>(by), bz + 0.5};
        }
    }
    return std::nullopt;
}

}  // namespace falcon
