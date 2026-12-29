#pragma once

#include "falcon/world/boat.hpp"

// The mobs of a singleplayer world: pigs and zombies, endermen and creepers, their bodies (the game's LivingEntity physics), their wits (goals: wander, look, flee, chase, strike, shoot,
// swell, teleport), their coming and going (NaturalSpawner and the despawn rules) and what they leave behind. Falcon's mobs are its own simplification of the game's brains: a mob
// walks a path it finds with A* over the blocks, not the game's PathNavigation, and a goal is a few lines, not a goal selector with priorities; the numbers (health, speed,
// damage, ranges, cooldowns, drops) are the game's.
//
// Nothing here draws: the session reads `mobs()` and gives each one to MobRenderer. Nothing here knows about the session either: what a mob needs from the world it asks of `MobsHost`.

#include "falcon/assets/nbt.hpp"
#include "falcon/net/protocol_data.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/effects.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mob_motion.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

enum class MobKind : std::uint8_t { Passive, Neutral, Hostile };

// What sets a species apart; the AI reads these.
enum MobTrait : std::uint32_t {
    kMobBurnsInDaylight = 1u << 0,    // zombie, skeleton: sunlight sets them on fire
    kMobCreeper = 1u << 1,            // swells when near the player and blows up
    kMobArcher = 1u << 2,             // shoots arrows from a distance
    kMobTeleports = 1u << 3,          // enderman
    kMobAngryWhenLookedAt = 1u << 4,  // enderman: a look at its head makes it hostile
    kMobFlies = 1u << 5,              // blaze, ghast: no walking, no gravity
    kMobHurtByWater = 1u << 6,        // enderman
    kMobFireImmune = 1u << 7,         // blaze, ghast, zombified piglin
    kMobNeutralInDaylight = 1u << 8,  // spider: only attacks when the light is dim, or once hit
    kMobLeaps = 1u << 9,              // spider: jumps at its target
    kMobClimbs = 1u << 10,            // spider: walls are no obstacle
    kMobFireballs = 1u << 11,         // blaze (small fireballs), ghast (a big one)
    kMobNoFallDamage = 1u << 12,      // chicken
    kMobLaysEggs = 1u << 13,
    kMobAngryWhenHurt = 1u << 14,     // zombified piglin: neutral until hit, then it and the others near it come for the player
    kMobSlowFall = 1u << 15,          // chicken: flaps its wings
    kMobDragon = 1u << 16,            // the Ender Dragon: circles the island, charges and spits fire, is healed by the crystals
    kMobCrystal = 1u << 17,           // an end crystal: does not move, goes off when it is hurt
    kMobSlime = 1u << 18,             // slime, magma cube: hops, comes in sizes, splits when it dies
    kMobPotions = 1u << 19,           // witch: throws splash potions
    kMobCart = 1u << 20,              // a minecart: no brain, runs on rails (Mobs::tickCart)
    kMobSwims = 1u << 21,             // guardian: in water it moves like a flyer
    kMobNoClip = 1u << 22,            // vex: flies through blocks
    kMobLavaWalker = 1u << 23,        // strider: floats up on lava
    kMobFangs = 1u << 25,             // evoker fangs: wait, snap shut once (6 to what stands in them), and are gone (Mobs::tickFangs)
    kMobBoat = 1u << 24,              // a boat or raft: no brain, floats and drifts (BoatBody); the player drives it while riding
    kMobCushion = 1u << 26,           // a cushion ("white_cushion" ...): stays where it was put, is sat on, breaks at any hit
    kMobStand = 1u << 27,             // an armor stand: no brain; it falls, wears armour, and a blast, fire or Mobs::hitStand breaks it
};

// What is no living thing: no brain, no health shown, not counted.
inline constexpr std::uint32_t kMobThings = kMobCart | kMobBoat | kMobCushion | kMobCrystal | kMobFangs | kMobStand;

extern const char* const kDyeNames[16];  // DyeColor's names by id

struct MobDrop {
    const char* item = nullptr;  // null ends the list
    int min = 0, max = 0;
    float chance = 1.0f;
};

// A mob's name with its length known: a tick asks each mob hundreds of times whether it is this or that, and every one counted the letters.
struct KindName : std::string_view {
    constexpr KindName(const char* name) : std::string_view(name) {}  // NOLINT: a literal's name
    operator std::string() const { return std::string(data(), size()); }
};

// How its kind takes a push (Entity.isPushable, by kind): worked out once, every pair of mobs that touch asks it.
enum class PushKind : std::uint8_t { Plain, Never, Vehicle, Parrot, Creaking, Warden, Horse, Shulker };

// Its box, how high its eyes are, where its rider sits (0: on its top) and how far ahead of its middle, and how far below that seat it sits itself when it rides.
struct MobSize {
    float width = 0.0f, height = 0.0f, eye = 0.0f, seat = 0.0f, ahead = 0.0f, hang = 0.0f;
};

struct MobSpecies {
    KindName id;  // "zombie"
    MobKind kind;
    float health;
    float speed;   // the movement speed attribute
    float attack;  // melee damage before the difficulty scales it (0: none)
    float follow;  // how far it notices a player, in blocks
    std::uint32_t traits;
    int xp;
    std::array<MobDrop, 4> drops;
    MobSize grown{}, young{};  // (young: no width, it has none of its own)
    PushKind push = PushKind::Plain;
};

[[nodiscard]] const MobSpecies* mobSpecies(const std::string& id);

// Cushion.wouldSurviveAt / canBePlacedAt: whether a cushion whose bottom is at `y` in the middle of the column (x, z) has an outline to rest
// on and is not buried in a whole block; `placing`: and is not put into something solid.
[[nodiscard]] bool cushionFits(const Level& level, int x, double y, int z, bool placing);

// GossipType, in the order of Mob::gossip: its weight in the reputation, its most, what a day takes off and what passing it on takes off.
enum GossipKind : int { kGossipMajorNegative, kGossipMinorNegative, kGossipMinorPositive, kGossipMajorPositive, kGossipTrading };
// GossipContainer.add (Gossips.add): a new value, or the sum up to the kind's most; below 2 it is forgotten.
void gossipAdd(std::array<int, 5>& g, int kind, int amount);
// GossipContainer.getReputation: the values by their weights (-5, -1, 1, 5, 1).
[[nodiscard]] int gossipReputation(const std::array<int, 5>& g);
// GossipContainer.decay: once a day each kind loses its share (10, 20, 1, 0, 2).
void gossipDecay(std::array<int, 5>& g);
// GossipContainer.transferFrom(other, random, 10): up to ten picks of `from`'s gossip by weighted value, each heard less its transfer
// decay (10, 20, 5, 20, 20), kept when more than what `to` has. `roll(n)` draws 0..n-1.
void gossipTransfer(std::array<int, 5>& to, const std::array<int, 5>& from, const std::function<int(int)>& roll);
// Schedule.VILLAGER_DEFAULT / VILLAGER_BABY: what a villager does at this time of day.
enum class VillagerActivity : std::uint8_t { Idle, Work, Meet, Rest, Play };
[[nodiscard]] VillagerActivity villagerActivity(long long dayTime, bool baby);
// Villager.countFoodPointsInInventory with its foodLevel: bread 4, the rest 1 each. Villager.canBreed wants 12.
struct Mob;
[[nodiscard]] int villagerFoodPoints(const Mob& m);
[[nodiscard]] const std::vector<MobSpecies>& allMobSpecies();

enum class SnowWalk : std::uint8_t { Never, Through, Over };  // how a mob's path takes powder snow: not at all, wading in, or on top
[[nodiscard]] bool walksOnSnow(std::string_view id);              // #powder_snow_walkable_mobs that stay on top of it

// An illusioner (Illusioner): the ages at which it may cast each spell again, whom it last blinded, and its four images: where each stands from
// it, where it stood before they last moved, and the ticks left of that move.
struct MirrorImages {
    int nextMirror = 0, nextBlindness = 0, lastBlinded = 0;
    int warmup = 0;         // ticks till the spell it raised its arms for works
    bool blinding = false;  // and which one that is
    int moving = 0;
    std::array<std::array<float, 3>, 4> at{}, from{};
    // Illusioner.getIllusionOffsets: where image i is drawn, `partial` into the tick.
    [[nodiscard]] std::array<double, 3> offset(std::size_t i, float partial) const {
        if (moving <= 0) return {at[i][0], at[i][1], at[i][2]};
        const double old = std::pow(static_cast<double>(std::clamp((static_cast<float>(moving) - partial) / 3.0f, 0.0f, 1.0f)), 0.25);
        return {at[i][0] * (1.0 - old) + from[i][0] * old, at[i][1] * (1.0 - old) + from[i][1] * old, at[i][2] * (1.0 - old) + from[i][2] * old};
    }
};

struct Mob {
    int id = 0;
    const MobSpecies* species = nullptr;
    bool shielded = false;   // nothing hurts it: an end crystal on a pillar built again while the dragon is being brought back
    bool respawned = false;  // a dragon brought back with crystals: 500 experience, not 12000
    float width = 0.6f, height = 1.8f, eyeHeight = 1.53f;
    double x = 0.0, y = 0.0, z = 0.0;  // the middle of the feet
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    float yaw = 0.0f, yawo = 0.0f;  // the body, degrees (0 faces south, +z)
    std::optional<BoatBody> boat;  // a boat's own motion state (AbstractBoat keeps its status between ticks)
    float headYaw = 0.0f;           // the head against the body
    float headPitch = 0.0f;
    float health = 20.0f;
    bool onGround = false, inWater = false, inLava = false, horizontalCollision = false;
    double fallDistance = 0.0;
    int age = 0;
    int hurtTime = 0, invulnerable = 0, deathTime = 0;
    // The dragon's own history: where it stood at the start of each of the last 31 ticks, y and yaw in a ring (world/mob.cpp pushes it
    // each tick; the renderer's neck and tail bend after the flight curve with it).
    std::array<std::array<float, 2>, 32> hist{};
    float lastHurt = 0.0f;
    int lastHurtBy = 0, lastHurtByAge = 0;  // LivingEntity.lastHurtByMob (-1 the player) and the age it was hurt at (it counts for 100 ticks)
    float limbSpeed = 0.0f, limbPos = 0.0f, limbSpeedO = 0.0f, limbPosO = 0.0f;  // the walk animation (LivingEntity.walkAnimation)
    bool persistent = false;  // never despawns (a /summoned mob, a mob that was named)
    bool ageLocked = false;  // a golden dandelion keeps it a baby
    int lockTicks = 0;       // the motes after one was given
    std::optional<std::array<int, 2>> patrolTo;  // a patrolling pillager's: where it is bound for (x, z)
    int growth = 0;     // AgeableMob's age: below 0 a baby growing up, above 0 a parent that cannot breed again yet
    int inLove = 0;     // Animal.inLove: ticks left of looking for a mate
    int breedTimer = 0; // BreedGoal: ticks spent beside the mate
    bool sheared = false;  // a sheep without its wool (it grows back when it eats grass)
    int color = 0;         // a sheep's wool (DyeColor id: 0 white .. 15 black)
    // A villager (VillagerData): its profession ("farmer"; empty: none, "nitwit" never takes one), its biome kind ("plains"), its trade
    // level (1..5) and experience, its offers, and the job site block it claimed.
    std::string voice;  // the sound variant drawn as it spawned ("picky", "moody", "big", ...); empty: the classic one, and every other kind
    std::string profession, variant = "plains";
    int villagerLevel = 1, villagerXp = 0;
    std::vector<net::TradeOffer> trades;
    std::optional<std::array<int, 3>> jobSite;
    std::optional<std::array<int, 3>> jobCandidate;  // POTENTIAL_JOB_SITE: a free site it walks to, claimed once within 2 (YieldJobSite aside)
    int jobCandidateTicks = 0;
    // A villager's work at its site (WorkAtPoi, Villager.shouldRestock): ticks to its next look there, its visits that restocked today, and when the last did.
    int workWait = 0, restocksToday = 0;
    bool trading = false;  // the player has its offers open
    long long lastRestock = 0;
    // Villager life (world/mob.cpp MobBrain::villager): what it has heard of the player (GossipContainer with one target, the player:
    // kGossip* values), when it last gossiped; its bed (HOME) and the village bell (MEETING_POINT); asleep in that bed; the food it
    // carries (bread, carrots, potatoes, beetroots) and has eaten (Villager.foodLevel); the villager it walks to or breeds with, and the
    // ticks of their love (below 0: a wait after no free bed was found); the bed a baby is to get.
    std::array<int, 5> gossip{};
    long long lastGossip = -1200;
    std::optional<std::array<int, 3>> home, meetingPoint;
    bool sleeping = false;
    long long wokenAt = -1000;  // (LAST_WOKEN: it does not lie down again within 100 ticks)
    std::array<int, 4> food{};
    int foodLevel = 0, mate = 0, loveTimer = 0;
    std::array<int, 6> farmItems{};  // and the wheat seeds, beetroot seeds, wheat, bone meal, torchflower seeds and pitcher pods it carries
    // A farmer: the farmland near it (SecondaryPoiSensor, the cells above), HarvestFarmland's cells round it, the one it works on, the
    // ticks it has worked, and the tick before which it does not start again.
    std::vector<std::array<int, 3>> farmland, farmCells;
    std::optional<std::array<int, 3>> farmAt;
    int farmWorked = 0;
    long long farmNext = 0;
    std::array<int, 3> loveBed{};
    // A zombie villager: ticks left of its cure (ZombieVillager.villagerConversionTime; -1: not being cured); ticks of weakness on it.
    int conversion = -1, weakness = 0;
    // A piglin admiring gold (PiglinAi.ADMIRE_DURATION, ticks left; the bartering loot comes at the end), and a piglin's, brute's or
    // hoglin's time out of the Nether (it turns into a zombified piglin or a zoglin at 300).
    int admire = 0, zombify = 0;
    // The Wither's side heads: whom each looks at (a mob id, -1 the player, 0 none) and ticks to its next skull; ticks until it breaks
    // the blocks round it after a hurt (WitherBoss.destroyBlocksTick).
    std::array<int, 2> sideTarget{}, sideShot{}, sideIdle{};  // the Wither's side heads: target, ticks to the next look, idle looks
    std::array<float, 2> sideYaw{}, sidePitch{};  // and where each looks (WitherBoss.yHeadRots, xHeadRots: degrees, turned with the world)
    int destroyBlocks = 0;
    MobMotion motion;  // the looks that only the picture goes by
    int wakeFriends = 0;  // a silverfish: ticks until the infested blocks round it wake, 20 after a hit by a mob or player (Silverfish.hurtServer)
    // The Warden's keyframed moments, ticks left of each (WardenAi: the roar 84, sniffing 83, the sonic boom 60; the blow's swing 7).
    int roaring = 0, sniffing = 0, booming = 0, swinging = 0;
    int stunned = 0;        // a ravager a shield stopped: ticks left (40), then it roars (roaring, 20)
    int drinkTicks = 0;     // a witch: ticks left of the potion she drinks (32)
    const char* drinking = nullptr;
    bool charged = false;
    bool ignited = false;  // a creeper lit with flint and steel
    // An evoker casting (SpellcasterIllager.spellCastingTickCount, ticks left) and its spell's colour (0xRRGGBB, for the particles); a
    // vex's or fangs' evoker (Vex.owner, EvokerFangs.owner; 0: none); fangs: ticks before they snap (warmupDelayTicks), then their life.
    int casting = 0;
    int armSwing = 0;  // LivingEntity.swing: ticks left of the arm's swing at a blow or a throw (6)
    std::shared_ptr<struct MirrorImages> mirror;  // an illusioner's spells and images (null for every other kind)
    // A shulker: the face of the block it clings to (0 down, 1 up, 2 north, 3 south, 4 west, 5 east), how far its lid is open (0..1, and
    // the last tick's), where it is opening to (0..100) and for how long, and a teleport owed (Shulker.hurtServer).
    int attach = 0;
    // An allay: dancing to a jukebox near, ticks until it can duplicate again, and the note block it last heard (its ticks left: 600).
    bool dancing = false;
    // A phantom's flight (PhantomMoveControl.speed) and its circle (PhantomCircleAroundAnchorGoal: distance, height, which way round).
    float flySpeed = 0.1f, circleDistance = 10.0f, circleHeight = 5.0f;
    int clockwise = 1;
    int duplicateCooldown = 0, noteTicks = 0;
    std::array<int, 3> note{};
    // A guardian's spikes (1 out, 0 in: in while it swims) and tail (its swing and swing speed), this tick's and the last
    // (Guardian.clientSideSpikesAnimation / clientSideTailAnimation).
    float spikes = 1.0f, spikesO = 1.0f, tail = 0.0f, tailO = 0.0f, tailSpeed = 0.0f;
    float peek = 0.0f, peekO = 0.0f;
    int peekTarget = 0, peekTime = 0;
    bool teleportOwed = false;
    std::uint32_t castColor = 0;
    int owner = 0;
    int fangWarmup = 0, fangLife = 22;
    int wololoTarget = 0;  // the blue sheep an evoker is turning red (EvokerWololoSpellGoal)  // a creeper struck by lightning (Creeper.isPowered: twice the blast, the energy swirl)
    int despawnDelay = 0;  // a wandering trader and its llamas: ticks until it leaves (0: never)
    // What it wears and holds (item names; empty: nothing): helmet, chestplate, leggings, boots, and the main hand.
    std::array<std::string, 4> armor;
    std::string mainHand;
    // The components of what it wears and holds (armour, then the main hand), with the item they were given for: its enchantments, so the
    // glint shows and its drops keep them (gearComponentsOf: only while that item is still there; the many places that swap gear need not know).
    // Slot 5 is the off hand; `damage` is the piece's wear.
    struct GearParts {
        std::string first, second;
        int damage = 0;
    };
    std::array<GearParts, 6> gearComponents;
    std::string offHand;  // an armor stand's second hand, a drowned's nautilus shell, the gold a piglin looks at, a shield picked up
    // A copper golem's transport (CopperGolemAi): the stack it carries (empty: none), the chest it goes to, and the ticks until it may go again.
    int weather = 0;  // a copper golem's oxidation, 0 unaffected .. 3 oxidized (WeatheringCopper.WeatherState)
    int weatherTicks = -1;  // ticks to its next stage; -1: not drawn yet, -2: waxed
    long long weatherSeen = 0;  // the game time weatherTicks was last counted at (the copper goes on weathering while its chunk is away)
    bool poppy = false;         // a copper golem with an iron golem's poppy on its antenna
    bool camelSits = false;     // a camel sitting down or sat, and for how many ticks it has sat or stood
    int poseTicks = 1000;
    bool lying = false;         // a cat beside its sleeping owner; how far it lies, its tail and its head at ease (0..1), and the ticks it has been there
    float lie = 0.0f, lieO = 0.0f, lieTail = 0.0f, lieTailO = 0.0f, relax = 0.0f, relaxO = 0.0f;
    int bedTicks = 0;
    ItemStack carried;
    std::optional<std::array<int, 3>> chestTarget;
    int transportCooldown = 0, transportAt = 0;  // (ticks it has stood at its chest: 60 before it takes or puts)
    std::vector<std::array<int, 3>> fullChests;  // chests that would not take what it carries: skipped until it carries nothing
    int size = 0;        // a slime's or magma cube's size (1, 2, 4 ...; 0 for every other kind)
    int standHitAge = -1000;  // an armor stand: the age of its last hit (a hit within five ticks of it breaks it)
    int standBurn = 0;        // an armor stand in fire: ticks left before it breaks (100, five seconds, once lit)
    bool showArms = false;    // an armor stand: its arms show (NBT ShowArms); its hands take items only then (ArmorStand.isDisabled)
    int phantomSize = 0;  // Phantom.getPhantomSize: 1 + 0.15 a size bigger, a bite of 6 + size (0 when spawned; /summon's Size)
    int jumpDelay = 0;   // a slime: ticks until its next hop
    // Riding (AbstractHorse, Pig): a saddle on; a horse's own taming (not TamableAnimal's), temper, speed and jump strength; the step it
    // climbs; a pig's carrot boost; set each tick it is steered (the input already turned to the world, scaled by its speed).
    bool saddled = false, horseTamed = false, controlled = false;
    int temper = 0, boostTime = 0, boostTotal = 0;
    float rideSpeed = 0.0f, rideJump = 0.0f, stepHeight = 0.6f;
    double rideX = 0.0, rideZ = 0.0;
    // The horse family (AbstractHorse): its own top health (0: the species'), the jump the rider released and it has yet to make
    // (playerJumpPendingScale), the body slot (horse armour, a llama's carpet), a chest (AbstractChestedHorse: its 15 slots are cartItems),
    // the coat (the game's Variant: a horse's coat | markings << 8, a llama's 0..3), a llama's strength (1..5: its chest's columns) and the
    // llama of a caravan it follows (FollowCaravanGoal; 0: none).
    float maxHealth = 0.0f, jumpPending = 0.0f;
    ItemStack body;
    bool chested = false;
    int coat = 0, strength = 0, caravanHead = 0;
    int collar = 14;               // a tamed wolf's or cat's collar (DyeColor id: red)
    bool trap = false;             // a skeleton horse that lightning left (SkeletonHorse.isTrap): a player within ten blocks springs it
    int trapTime = 0;              // and how long it has waited (it is gone after 18000)
    int playDead = 0, huntWait = 0;  // an axolotl: ticks left of playing dead; ticks until it hunts fish again
    int giftWait = 600, giftTicks = 0;  // a villager: ticks until its next gift to a hero, and how long it has stood before them
    float speedScale = 1.0f, attackBonus = 0.0f;  // what /attribute made of its speed (a share) and its blow (more damage)
    [[nodiscard]] float topHealth() const { return std::max(1.0f, (maxHealth > 0.0f ? maxHealth : species->health) + gearHealth); }
    std::vector<std::string> tags;        // its command tags (/tag, Entity.getTags)
    std::uint64_t uuid = 0;               // its lasting name for scores (the game's UUID; saved), never 0 once spawned
    std::string origin;                   // a mob out of the game's own files: what Firecrest keeps nothing of, packed (world/game_entities.hpp)
    std::string customName;               // CustomName (a name tag's, /summon's): shown over it when looked at, or always with customNameVisible
    bool customNameVisible = false;
    bool noAi = false;                    // NoAI: it neither thinks nor moves (Mob.isEffectiveAi), though it can be hurt
    int anger = 0;                        // a warden's anger at the player (AngerManagement: 40 agitated, 80 angry, at most 150)
    int listenCooldown = 0, sniffCooldown = 0;  // a warden: until it hears another vibration (40) / sniffs again (100..200)
    int emerging = 0, digging = 0;        // a warden coming up out of the ground (134 ticks) / going down into it (100)
    bool disturbed = false;               // a warden has somewhere it heard something (disturbX ..)
    double disturbX = 0.0, disturbY = 0.0, disturbZ = 0.0;
    int dashCooldown = 0;                 // a camel after a dash (Camel.dashCooldown: 55 ticks)
    int standCounter = 0;                 // a horse rearing (AbstractHorse.standCounter: 1..20, 0 not)
    float standAnim = 0.0f, standAnimO = 0.0f;  // and how far up it is (0..1), this tick and the last
    int vehicle = 0, passenger = 0;       // a jockey: the mob it rides (its AI steers that one) / the one riding it
    int passenger2 = 0;                   // the one in the seat behind (a camel's, a boat's): see seatRider and leaveSeat
    int celebrating = 0;                  // a raider cheering a lost raid: ticks left (it jumps and cheers, and does nothing else)
    bool captain = false, inRaid = false;  // a patrol's or a raid's leader (Raider.isPatrolLeader); one of a raid's
    int bossInvul = 0;           // the wither's charging ticks after it is made (WitherBoss.invulnerableTicks)
    std::uint8_t seat = 0;       // splitscreen: which of the two players (0, 1) it means by "the player": Mobs::chooseSeats
    int leash = 0;               // Leashable: 0 none, 1 held by the player, 2 tied to the fence knot at `knot`, 3 held by the mob `leashHolder`
    int leashHolder = 0;
    int portalWait = 0;          // Entity.portalCooldown: ticks before a portal takes it (again)
    double leashSpin = 0.0;      // Leashable.angularMomentum: the lead's pull turns it, and the turn dies away by friction
    std::array<int, 3> knot{};
    bool tamed = false, sitting = false;  // a wolf or cat of the player's (TamableAnimal): it follows, sits when told, and (a wolf) fights for them
    int targetMob = 0;                    // a tamed wolf: the mob it is attacking (0: none)
    // A chest or hopper minecart's slots (27, 5; null for every other kind: shared, so an open window keeps them while the mobs move in
    // memory); a TNT minecart's fuse (MinecartTNT.fuse: -1 not lit); a hopper minecart locked by a powered activator rail.
    std::shared_ptr<SimpleContainer> cartItems;
    int pushQuiet = 0;  // a sulfur cube with a block in it: ticks till its next push sound
    int cartFuse = -1;  // (a sulfur cube's fuse too: ticks left, -1 unlit)
    int cartFuel = 0;                     // a furnace minecart: ticks of fuel left
    double pushX = 0.0, pushZ = 0.0;      // and the way it pushes itself (MinecartFurnace.push)
    bool pushFromPlayer = false;          // fuelled just now: it pushes away from the player (set on its next tick)
    bool hopperLocked = false;
    int offerFlower = 0, offerTo = 0;     // an iron golem holding out a poppy (OfferFlowerGoal): ticks left, and to which villager
    bool canPickUpLoot = false;          // Mob.canPickUpLoot (set at spawn by the difficulty)
    std::array<bool, 6> keepsGear{};     // a piece it picked up: always dropped when it dies (armour slots, then the hands)
    float gearSpeed = 1.0f, gearHealth = 0.0f;  // what the attribute modifiers of its gear make of its speed (a share) and top health (more)
    bool lentGear = false;               // an ominous trial's: it never drops what it wears or holds
    StatusEffects effects;               // LivingEntity.activeEffects (Mobs::addEffect, ticked in tickMob)
    float absorbed = 0.0f;               // how much of the Absorption effect's points blows have used up

    // goals
    std::vector<std::array<int, 3>> path;
    std::size_t pathIndex = 0;
    std::array<int, 3> pathGoal{0, 0, 0};
    int repathTimer = 0;
    int stuckTimer = 0;
    double stuckX = 0.0, stuckZ = 0.0;
    float moveSpeed = 0.0f;  // the speed modifier of the goal that moves it (0: standing)
    bool wantsJump = false;
    int wanderTimer = 0;
    int panic = 0;
    int hostile = 0;      // a villager: the nearest visible monster near enough to run from (VillagerHostilesSensor's memory), its id
    int target = 0;       // 1: the player (the only thing a mob hunts)
    int angry = 0;        // ticks of anger left (neutral mobs)
    int unseen = 0;       // ticks the target has been out of sight
    int pacified = 0;     // a hoglin beside a #hoglin_repellents block: ticks left in which it leaves the player be
    std::optional<std::array<int, 3>> repellent;  // and the nearest such block, looked for every 20 ticks
    int attackCooldown = 0;
    int shootCooldown = 0;
    // RangedBowAttackGoal: ticks in sight (below 0: out of it), strafing ticks (-1: walking to the target), its ways, and the bow drawn
    // (-1: not drawn). moveAngle: degrees off its facing that it walks (MoveControl.strafe), set each tick.
    int seeTime = 0, strafeTime = -1, drawTicks = -1;
    bool strafeClockwise = false, strafeBackwards = false;
    float moveAngle = 0.0f;
    int burn = 0;         // ticks it will burn
    int idle = 0;         // ticks without a player near (despawning)
    int ambientTimer = 0;
    int fuse = 0;         // creeper: ticks of swelling, 0..30
    int fuseDir = -1;     // +1 swelling, -1 calming
    int teleportTimer = 0;
    int eggTimer = 0;
    float flyAngle = 0.0f;
    int flames = 0;           // (the dragon on the portal: how many times it has breathed since it landed)
    float sitHurt = 0.0f;     // (and the damage it took there: past a quarter of its health it takes off)
    int healCrystal = 0;  // the Ender Dragon: the end crystal healing it (EnderDragon.nearestCrystal), whose beam is drawn to it
    double flyTargetX = 0.0, flyTargetY = 0.0, flyTargetZ = 0.0;
    double anchorX = 0.0, anchorY = 0.0, anchorZ = 0.0;  // a phantom: what it circles (Phantom.anchorPoint)
    bool anchored = false, swooping = false;
    int flyTimer = 0;       // (a bat: 0 until it has a spot to flutter to)
    bool resting = false;   // a bat hanging from a block above (Bat.isResting)
    int lookTimer = 0;      // LookAtPlayerGoal / RandomLookAroundGoal: ticks of looking left
    // The body as drawn (LivingEntity.tickHeadTurn: it follows the way it moves by 0.3 of the difference a tick; NaN: not yet set).
    float bodyYaw = std::numeric_limits<float>::quiet_NaN(), bodyYawO = 0.0f;
    float lookYaw = 0.0f;
    int dry = 0;              // a water animal: ticks out of the water (WaterAnimal / Axolotl air supply; a dolphin's moistness)
    int puff = 0, inflate = 0, deflate = 0;  // a pufferfish: 0 small, 1 half, 2 full; ticks something scary has been near, ticks since it left
    int leader = 0, schoolSize = 1, schoolTicks = 0;  // a cod, salmon or tropical fish: the fish it follows, its school's size, ticks before it looks for one
    bool throwing = false;    // a frostbite at throwing distance (RangedZombie.isRanged)
    int wet = 0, chill = 0;   // ticks its head has been under water; ticks of cold from powder snow (Mobs::tickSurroundings)
    bool callsHelp = false;   // a zombie that was just hurt (Mobs::callReinforcement), and its chance of being heard (below 0: not drawn yet)
    float reinforce = -1.0f;
    int air = 4800;           // a dolphin's breath: one less a tick under water, full again above it; it drowns from -20
    bool gotFish = false, withPlayer = false;  // a dolphin was fed a fish (it leads to treasure); it swims along with the player
    int treasureTicks = 0;
    // A parrot: on the player's shoulder (1 left, 2 right, 0 none) and its ticks there; ticks since it was last put down (it may land
    // again after 100: ShoulderRidingEntity.canSitOnShoulder); its wings (Parrot.calculateFlapping); dancing to a jukebox within 3.46.
    int shoulder = 0, shoulderTicks = 0, shoulderWait = 0;
    bool climbing = false;  // on a ladder or in vines, or a spider against a wall (LivingEntity.onClimbable): nothing pushes it
    int touchWait = 0;  // a warden: ticks until being touched angers it again
    int stillTimeout = 0;  // a happy ghast with a player standing on it: ticks it keeps still (HappyGhast.serverStillTimeout)
    float flap = 0.0f, flapO = 0.0f, flapSpeed = 0.0f, flapSpeedO = 0.0f, flapping = 1.0f;
    bool cold = false;       // a strider out of lava: it shivers, turns purple and slows down
    bool goingHome = false;
    // A bee: its hive and the flower it is at; ticks inside the hive (0: out) and how long it stays; nectar; it has stung (and will die);
    // ticks before it may go back in, of pollinating, without nectar, since it stung; crops grown since its last flower; search cooldowns.
    std::optional<std::array<int, 3>> hive, flower, savedFlower;  // (savedFlower: the last it pollinated at, Bee.savedFlowerPos)
    int flowerTravel = 0, hiveTravel = 0;                         // ticks spent flying to the saved flower and to the hive
    int inHive = 0, hiveStay = 0, stayOut = 0, pollinate = 0, noNectar = 0, stingAge = 0, cropsGrown = 0, hiveSearch = 0, flowerSearch = 0;
    bool nectar = false, stung = false;  // a turtle on its way home (to the spot it was spawned at: home)
    std::optional<std::array<int, 3>> treasure;
    int moreCarrotTicks = 0;
    // A goat's ram (RamTarget): ticks until the next (600 to 6000), its stage (0 none, 1 going to its start, 2 charging), the ticks in
    // that stage, where it starts from and which way it charges. A sniffer's dig: ticks until the next and of the dig. An armadillo:
    // ticks it stays rolled up.
    int ramCooldown = -1, ramStage = 0, ramTicks = 0;
    std::array<int, 3> ramStart{};
    float ramYaw = 0.0f;
    int digCooldown = 0, digTicks = 0;
    int rolled = 0;  // a rabbit: ticks before it wants another carrot (Rabbit.moreCarrotTicks)   // the way it looks around (NaN: at the player)
    // An armadillo: ticks in its shell since rolling up (rolled below 0: unrolling, 30 ticks), till its next scute. A goat's horns (1 left, 2 right)
    // and whether it screams. A frog's tongue (ticks of it shown); a frog or turtle carrying spawn or eggs, and a turtle's ticks digging them in.
    // A fox: how far it crouches (0..3), asleep, in the air from a pounce, till it may sleep again (a panda: sit again), ticks since it last ate.
    // A panda's hidden gene, ticks sitting (eating), rolling, sneezing, of a head shake; lying on its back; bitten back. A zombie that can break
    // doors and ticks spent on one; the door a villager opened (shut once it is past).
    int shellTicks = 0, scuteTicks = 0;
    int peekWait = 0;  // an armadillo rolled up with something near: ticks until it peeks out
    // LongJumpToRandomPos (frogs and goats): ticks until the next leap (below 0: not drawn yet), of crouching before it, and whether it is in
    // the air of one (no drag then: LivingEntity.setDiscardFriction).
    int leapWait = -1, leapCrouch = 0;
    bool leaping = false;
    std::array<double, 3> leapPush{};
    int crystalAge = -20;           // when it last rang an amethyst block with its step, and how loud that has become (Entity.playAmethystStepSound)
    float crystalIntensity = 0.0f;
    int horns = 3;
    bool screaming = false;
    int tongue = 0;
    bool hasEgg = false;
    int layTicks = 0;
    float crouch = 0.0f;
    bool foxSleeping = false, pouncing = false;
    int cooldown = 0, heldTicks = 0;
    std::string hiddenGene = "normal";
    int sitTicks = 0, rollTicks = 0, sneezeTicks = 0, unhappy = 0;
    bool lieOnBack = false, didBite = false;
    bool breaksDoors = false;
    int doorTicks = 0;
    std::optional<std::array<int, 3>> openedDoor;
    int burst = 0;  // blaze: fireballs left in this volley
    double stepDist = 0.0;  // how far it has walked since its last footstep sound

    [[nodiscard]] bool dead() const { return health <= 0.0f; }
    [[nodiscard]] Aabb box() const {
        const double h = static_cast<double>(width) / 2.0;
        const Aabb b{x - h, y, z - h, x + h, y + static_cast<double>(height), z + h};
        return peek > 0.0f ? opened(b, peek) : b;
    }
    [[nodiscard]] double eyeY() const { return y + static_cast<double>(eyeHeight); }
    void fitSize();  // Entity.refreshDimensions: the box and the eyes for its age, size and pose; after any of them changes
    [[nodiscard]] Aabb opened(Aabb shut, float open) const;  // Shulker.getProgressAabb: as far as its shell is up, away from what it clings to
};

// Entity.startRiding and stopRiding for two mobs: the first free of the mount's two seats, and whoever is behind moves up. `seatRider` does not ask how
// many the mount carries (Mobs::seatsOf).
inline bool seatRider(Mob& mount, Mob& rider) {
    int& seat = mount.passenger == 0 ? mount.passenger : mount.passenger2;
    if (seat != 0) return false;
    seat = rider.id;
    rider.vehicle = mount.id;
    return true;
}
inline void leaveSeat(Mob& mount, int rider) {
    if (mount.passenger == rider) mount.passenger = std::exchange(mount.passenger2, 0);
    else if (mount.passenger2 == rider) mount.passenger2 = 0;
}

// The item in mob gear slot g: 0-3 the armour, 4 the main hand, 5 the off hand.
[[nodiscard]] inline const std::string& gearName(const Mob& m, std::size_t g) { return g < 4 ? m.armor[g] : g == 4 ? m.mainHand : m.offHand; }
[[nodiscard]] inline std::string& gearName(Mob& m, std::size_t g) { return g < 4 ? m.armor[g] : g == 4 ? m.mainHand : m.offHand; }
// Its stack (name, components and wear), and putting one there.
[[nodiscard]] ItemStack gearStack(const Mob& m, std::size_t g);
void setGear(Mob& m, std::size_t g, const ItemStack& stack);
// Raid.getOminousBannerInstance: the banner a patrol's or a raid's captain wears; whether a stack is one; and giving it to a new captain.
[[nodiscard]] const ItemStack& ominousBanner();
[[nodiscard]] bool isOminousBanner(const ItemStack& stack);
void makeCaptain(Mob& m);

// The components of a gear slot, when they were given for the item there now; "" otherwise.
[[nodiscard]] inline const std::string& gearComponentsOf(const Mob& m, std::size_t g) {
    static const std::string kNone;
    const std::string& name = gearName(m, g);
    return !name.empty() && m.gearComponents[g].first == name ? m.gearComponents[g].second : kNone;
}

// EnderDragon.findClosestNode: the 24 points the dragon flies between, twelve 60 blocks out, eight 40 and four 20, each a little over the
// top of what stands there (`top`: the y above it), never under 73.
[[nodiscard]] std::array<std::array<double, 3>, 24> dragonNodes(const std::function<int(int x, int z)>& top);
[[nodiscard]] Aabb dragonPartBox(const Mob& m, int part);  // where a part of the dragon is: 0 the head, 1 the neck, 2 the body, 3 and 4 the wings
// EnderDragon.findPath: the points after `from` on the shortest way to `to`, by the ones each leads on to, from number `first` up; to the
// one nearest `to` when it cannot be reached. Empty: it is there.
[[nodiscard]] std::vector<int> dragonPath(const std::array<std::array<double, 3>, 24>& nodes, int from, int to, int first);

// A shot: an arrow (from a skeleton) or a fireball (blaze: small, ghast: large).
struct Projectile {
    enum class Kind : std::uint8_t { Arrow, SmallFireball, LargeFireball, Potion, ShulkerBullet, WitherSkull, WindCharge, DragonFireball, Snowball, LlamaSpit, Egg, EnderPearl, EyeOfEnder, Firework, XpBottle, IceBall };
    Kind kind = Kind::Arrow;
    int id = 0;
    double x = 0.0, y = 0.0, z = 0.0;
    double vx = 0.0, vy = 0.0, vz = 0.0;
    double xo = 0.0, yo = 0.0, zo = 0.0;
    int age = 0;
    int stuck = 0;  // arrow: ticks since it hit a block (0: in flight)
    float damage = 2.0f;
    int ownerId = 0;  // -1: the player
    std::string potion;      // a splash potion's potion ("harming")
    bool leftOwner = false;  // Projectile.leftOwner: it can hit the one who threw it once it has been clear of them
    bool lingering = false;  // a lingering potion: leaves a cloud
    bool crit = false;       // a fully drawn bow's arrow (AbstractArrow.isCritArrow)
    bool pickup = false;     // the player can pick it up once it is stuck (AbstractArrow.Pickup.ALLOWED)
    bool creativeOnly = false;  // only a creative player clears it away (Pickup.CREATIVE_ONLY: shot in creative, with infinity, multishot's side arrows)
    ItemStack ammo;             // the arrow that was shot, picked up again as it is (empty: a plain one)
    std::array<int, 3> cell{};   // where the block it hit is, and which one it was (AbstractArrow.lastState): once that changes the arrow may fall
    Block stuckIn = Block::Air;
    float yaw = 0.0f, pitch = 0.0f, yawO = 0.0f, pitchO = 0.0f;  // an arrow's heading (degrees): it turns a fifth of the way to its flight each tick
    bool flame = false;      // shot from a bow with flame: sets what it hits on fire (5 seconds)
    float punch = 0.0f;      // more knockback (punch: its level)
    // An arrow's effects on what it hits (Arrow.doPostHurtEffects): `potion` a tipped arrow's (an eighth of their time), `effect` one of its own
    // (a spectral arrow's glowing, a stray's slowness, a bogged's poison; empty id: none).
    StatusEffect effect;
    bool spectral = false;
    ItemStack item;            // a thrown trident (an Arrow kind): the trident itself, picked up again as it is
    bool dealtDamage = false;  // a trident that has hit something (it hits nothing more; loyalty brings it back)
    int loyalty = 0;           // a trident's loyalty level
    bool returning = false;    // a loyal trident flying back through blocks
    std::array<double, 3> target{};  // an eye of ender: where it flies (EyeOfEnder.signalTo); `crit` here: it drops when it ends
    // FireworkRocketEntity: its explosions (the fireworks component's list, SNBT; `damage` 5 + 2 a star, 0 for none), the tick it goes off,
    // shot from a crossbow or a dispenser (flies straight, no lift), or held by the gliding player (follows them; the blast is theirs).
    std::string fireworks;
    int lifetime = 0;
    bool angled = false, attached = false;
    // AbstractArrow pierceLevel (a crossbow's piercing): the arrow goes through that many mobs more, each hit once.
    int pierce = 0;
    std::vector<int> pierced;
    bool crossbow = false;            // shot from one, and the kinds of what it has killed (for the advancements)
    std::vector<std::string> killed;
    std::uint8_t seat = 0;            // splitscreen: whose shot it is, when a player's
    bool breezes = false;             // a breeze's wind charge the player struck back
    int impaling = 0;         // a thrown trident's impaling level (2.5 a level more to #sensitive_to_impaling)
    bool channeling = false;  // a thrown trident with channeling (lightning on what it hits in a thunderstorm)
};

// AbstractHurtingProjectile.applyInertia for a fireball or wither skull: one tick's change to its velocity (blocks a tick), before it moves.
// `inertia` is the air's (0.95; a dangerous wither skull's is 0.73); in water it is 0.8.
void hurtingInertia(double& vx, double& vy, double& vz, bool inWater, double inertia = 0.95);

// #minecraft:sensitive_to_impaling (#aquatic): the mobs impaling hurts more.
[[nodiscard]] bool sensitiveToImpaling(std::string_view species);
// A llama or a trader llama (TraderLlama extends Llama).
// The food an animal breeds on and follows (each Animal.isFood).
[[nodiscard]] bool isFoodOf(const std::string& species, const std::string& item);
[[nodiscard]] inline bool isLlama(std::string_view id) { return id == "llama" || id == "trader_llama"; }

// AreaEffectCloud from a lingering potion: radius 3 shrinking to nothing over its 600 ticks (and by 0.5 each time it works on something),
// waiting 10 ticks first; every 5 ticks it works on what stands in it, each at most once a second.
struct EffectCloud {
    double x = 0.0, y = 0.0, z = 0.0;
    float radius = 3.0f;
    int age = 0;
    std::string potion;
    std::vector<std::pair<int, int>> victims;  // (mob id, -1 the player; the tick it may be touched again)
    static constexpr int kWait = 10, kDuration = 600;
};

// What the world gives and takes: the session sets it up once.
// One entry of a biome's natural spawns (the game's data: attributes "minecraft:gameplay/natural_mob_spawns"): a species by weight, in groups.
struct MobSpawnChoice {
    std::string id;  // "zombie" (species Falcon does not have are kept: picking one spawns nothing, as often as the game would spawn it)
    int weight = 1, minCount = 1, maxCount = 1;
};

// A copper golem's chest search (Horizon's find_target): a chest in the box 32 each side across and 8 up and down of the golem's block.
inline bool inChestSearchBox(const std::array<int, 3>& pos, double x, double y, double z) {
    return std::abs(pos[0] + 0.5 - x) <= 32.0 && std::abs(pos[1] + 0.5 - y) <= 8.0 && std::abs(pos[2] + 0.5 - z) <= 32.0;
}

// What a block inside makes of a sulfur cube (the game's sulfur_cube_archetype registry): how it takes a blow, bounces, slides and falls, whether
// it floats, the power of a blow across and up, its sounds and its push sound's pause and least push, and what else it does.
struct CubeKind {
    std::vector<std::string> items;  // the items that make it: "dirt", or "#sulfur_cube_archetype/hot" for an item tag
    float resistance = 0.0f, bounce = 0.0f, friction = 0.0f, drag = 0.0f;  // (knockback resistance; friction and air drag: what is added to a factor of 1)
    bool floats = false;
    float across = 0.4125f, up = 0.09f, quiet = 0.0f, least = 0.0f;
    std::string hit, push;  // the sounds' events
    float blast = 0.0f;     // it can be lit: how strong its explosion is, and its fuse. ponytail: a data pack's causes_fire starts no fire
    int fuse = 120;
    float burns = 0.0f;     // what touching it hurts
    bool freezes = false;   // it turns the water round it to ice
};

struct MobsHost {
    std::function<long long(double x, double z)> inhabited;  // how long players have been about there, in ticks (ChunkAccess.getInhabitedTime)
    std::function<bool(int x, int y, int z, const char* tag)> biomeIn;  // whether the biome there is in a biome tag
    std::function<std::vector<CubeKind>()> cubeKinds;  // the sulfur_cube_archetype registry, the world's data packs with it (none, or empty: the game's own, built in)
    std::function<bool()> tntExplodes;  // the tnt_explodes rule (an explosive sulfur cube is lit only with it)
    std::function<bool(int x, int y, int z)> powered;  // redstone power at the block (it lights one too)
    std::function<void(double x, double y, double z, double fell)> landed;  // a mob came down after more than three blocks: bits of the block fly
    std::function<void(const std::string& event, double x, double y, double z, float volume, float pitch, bool hostile)> sound;
    std::function<void(double x, double y, double z, int frequency)> vibration;  // a mob's game event that has no sound (its landing, its splash, its swimming); see Mobs::setListened
    std::function<void(float amount, double fromX, double fromZ, float knockback)> hurtPlayer;
    // An explosion (Level.explode): `blocks` false leaves the blocks (a mob's blast without mob_griefing); `railProof` spares rails and what
    // they stand on (a lit TNT minecart's, MinecartTNT.getBlockExplosionResistance).
    std::function<void(double x, double y, double z, float power, bool blocks, bool railProof)> explode;
    std::function<void(double x, double y, double z)> crystalBlast;  // an end crystal's (a block's blast by the game rules, not a mob's)
    std::function<void(double x, double y, double z, bool blocks)> dangerousSkullBlast;
    // LivingEntity.pushEntities: whether these two may push each other (`b` -1: the player), by their teams' collision rules; unset: always.
    std::function<bool(int a, int b)> mayPush;
    std::function<void(double dx, double dy, double dz)> flingPlayer;  // the player is thrown (a ravager's strongKnockback)
    std::function<void(double dx, double dy, double dz)> carryPlayer;  // the player is moved by that much, as far as the blocks let them (a shulker opens under them)
    std::function<void(double dx, double dz)> pushPlayer;  // the player is pushed by a mob it stands in  // a blue wither skull's blast (power 1, resistances capped at 0.8)
    std::function<void(ItemStack stack, double x, double y, double z)> dropItem;
    std::function<void(int x, int y, int z)> stepOnIce;  // a mob stands on brittle ice there
    std::function<void(int x, int y, int z)> witherBreak;  // the Wither breaks the block there (unless #wither_immune), with drops
    std::function<void(const std::string& table, double x, double y, double z)> dropLoot;
    // What it drops on death from its entity loot table (byPlayer, the killer's looting); none: the table is not there (the built-in drops).
    std::function<std::optional<std::vector<ItemStack>>(const Mob& m, bool byPlayer, int looting)> deathLoot;  // a loot table rolled there (a piglin's barter)
    std::function<void(int points, double x, double y, double z)> dropExperience;
    std::function<bool(int points, double x, double y, double z)> catalystTakes;  // a mob died there: a sculk catalyst near took its experience (it drops none)
    // Something an advancement may ask for: the player's kill or blow (`amount`), a birth (`subject`: the young one's kind), a taming, an item taken (`subject`).
    std::function<void(const char* event, const Mob& mob, const std::string& subject, float amount)> advancement;
    // The biome's spawns at a place for a category ("monster", "creature"); null: no table (Falcon's own lists are used).
    std::function<const std::vector<MobSpawnChoice>*(const char* category, int x, int y, int z)> spawnTable;
    // EatBlockGoal: a sheep at (x, y, z) eats the grass there or the grass block below; true if it did.
    std::function<bool(int x, int y, int z)> eatGrass;
    std::function<void(int x, int y, int z, Block b)> setBlock;  // (a rabbit eating a carrot crop down: no drops)
    std::function<bool(int x, int y, int z, Block b)> canStay;  // that block could stand there (BlockState.canSurvive)
    std::function<void(int x, int y, int z)> placeSnow;  // a snow golem's trail: a snow layer there if the cell is air and snow can stay (mob_griefing)
    std::function<bool(int x, int y, int z)> rainingAt;
    // The variant a pig, cow, chicken, wolf or cat born or spawned at (x, y, z) takes (its <kind>_variant registry's spawn_conditions:
    // the biome, a structure, the moon; the highest priority that holds, ties at random); empty: the default.
    std::function<std::string(const std::string& kind, int x, int y, int z)> pickVariant;
    std::function<std::string(int x, int y, int z)> villagerTypeAt;  // VillagerType.byBiome there ("plains", "snow", "taiga" ...)  // Level.isRainingAt (rain hurts endermen and snow golems)
    std::function<void(const char* item, double x, double y, double z)> ballBits;  // eight bits of a thrown item that broke
    std::function<bool(int x, int y, int z)> meltsSnowGolems;  // the biome there is too warm for a snow golem (gameplay/snow_golem_melts)
    std::function<void(int ticks)> burnPlayer;
    std::function<void(int seat)> sit;  // splitscreen: what follows about "the player" is about this one (0, 1), and Mobs::seat says so
    // A splash potion broke at (x, y, z): its effects on the player, if near enough (`direct`: it hit them).
    std::function<void(const std::string& potion, double x, double y, double z, bool direct, bool lingering)> splashPlayer;
    // A cloud works on the player: the potion's lasting effects for `durationScale` of their time, the instant ones by `instantScale`.
    std::function<void(const std::string& potion, float durationScale, float instantScale)> potionOnPlayer;
    std::function<void(double x, double y, double z)> trapBolt;  // a skeleton horse trap springs: lightning that harms nothing
    std::function<void()> axolotlHelped;  // Axolotl.applySupportingEffects: the player killed what an axolotl was fighting
    std::function<void()> throwRider;  // an untamed horse threw the player off
    std::function<void(int x, int y, int z)> cartOnRail;
    std::function<bool(int x, int y, int z)> heartAt;
    std::function<void(int x, int y, int z)> creakingHurt;  // a creaking its heart at (x, y, z) keeps from harm was hit (CreakingHeartBlockEntity.creakingHurt)
    // The player's ender pearl came down at (x, y, z) (ThrownEnderpearl.onHit): the player goes there.
    std::function<void(double x, double y, double z)> pearlLanded;
    std::function<void(const Projectile& rocket)> fireworkBurst;
    // A channeling trident hit a mob standing at (x, y, z) (block false) or the block at (x, y, z) (true): lightning if it storms there.
    std::function<void(double x, double y, double z, bool block)> channel;  // a firework rocket went off (its sparks and bangs)
    // A farmer at (x, y, z): nullptr breaks the crop there as a player would (its drops lie there), else that block is planted.
    std::function<void(int x, int y, int z, const char* block)> villagerFarm;
    // A farmer at its composter: `item` put in (ComposterBlock.insertItem), or null to take out the bone meal of a full one; the
    // composter's level after (-1: not a composter).
    std::function<int(int x, int y, int z, const char* item)> compost;
    std::function<bool(int x, int y, int z)> boneMeal;  // a farmer's bone meal on the crop there (true if it took)
    // A copper golem's chests (its transport): the nearest copper chest holding something (copper) or the nearest chest or trapped chest in a box
    // 32 blocks across and 8 up and down, not one of `skip`; what it takes out (up to 16 of the first stack there); what it puts in (`stack` is
    // left with what would not go).
    std::function<std::optional<std::array<int, 3>>(double x, double y, double z, bool copper, const std::vector<std::array<int, 3>>& skip)> findChest;
    std::function<ItemStack(int x, int y, int z)> takeFromChest;
    std::function<void(int x, int y, int z, ItemStack& stack)> putInChest;
    // `count` particles of a kind ("heart", "smoke") spread round a mob (Entity.getRandomX(1) / getRandomY() + 0.5): love, taming.
    std::function<void(const char* type, const Mob& m, int count)> mobParticles;
    std::function<void(const Mob& m, std::uint32_t rgb)> spellParticles;
    // One puff of the dragon's breath, and how it moves.
    std::function<void(double x, double y, double z, double vx, double vy, double vz)> breathPuff;
    std::function<void(const char* type, double x, double y, double z)> particle;  // one still particle, at the place itself
    std::function<void(double x, double y, double z, double halfWidth, double height, float amount)> hurtPlayerAt;
    // A wind charge's burst (AbstractWindCharge: an explosion that hurts nothing and breaks nothing; `thrown`: the item's, of radius 1.2 that
    // pushes 1.22 times as hard and spares the player's fall, else a breeze's of radius 3): what is near is thrown,
    // doors, trapdoors, gates, levers and buttons are worked, bells ring, candles go out.
    std::function<void(double x, double y, double z, bool thrown)> windBurst;
    std::function<void(double x, double y, double z)> weaveCobwebs;  // two or three cobwebs there (the weaving effect's end)
    std::function<void(const Mob& cushion, bool byPlayer)> cushionBroken;  // Cushion.dropItem: its bits of wool, and the item
    std::function<void(int hx, int hy, int hz, const Mob& creaking)> creakingTrail;  // a guarded creaking was hit: resin bits and a trail to its heart  // fangs: the player in that box takes it, through armour  // a casting illager's hands give off its spell's colour
    // An allay's errands: the nearest item lying within r of (x, y, z) of that kind (x, y, z, its id), and taking it (how many).
    // (a name starting with '#' is an item tag: the nearest item in it, as `itemInTag` says)
    std::function<std::optional<std::array<double, 4>>(const std::string& item, double x, double y, double z, double r)> findItem;
    std::function<bool(const std::string& tag, const std::string& item)> itemInTag;  // an item in an item tag ("sulfur_cube_swallowable"), from the game's data
    std::function<ItemStack(const std::string& flower)> stewOf;  // the suspicious stew that flower makes (empty: none)
    std::function<int(int id)> takeItem;  // a creaking heart is still at (x, y, z)
    std::function<std::optional<std::array<int, 3>>(int x, int y, int z)> treasureNear;  // the nearest #dolphin_located structure within 50 chunks
    std::function<ItemStack(int id)> grabItem;  // (a fox's: the item lying there, taken whole; findItem with no name finds any)
    std::function<void(const std::string& effect, int amplifier, int duration)> effectOnPlayer;  // (an elder guardian's curse, a shulker bullet)  // a minecart is on the detector rail at (x, y, z) this tick
    // A shot hit the block at (bx, by, bz), going from `from` to `to` (a target block lights up).
    std::function<void(Projectile::Kind kind, int bx, int by, int bz, const std::array<double, 3>& from, const std::array<double, 3>& to, bool fastTrident, bool byPlayer)> shotHitBlock;  // (fastTrident: a thrown trident above 0.6 a tick, which breaks pointed dripstone)
    std::function<int(int x, int z)> surfaceY;
    std::function<bool(const char* tag, Block block)> blockInTag;  // a block in a block tag of the game's data ("goats_spawnable_on"); none: grass only
    std::function<bool(int x, int y, int z)> slimeSurface;  // the biome there allows slimes on the surface (#allows_surface_slime_spawns)                                  // the highest block of a column that is not air
    std::function<void(int x, int y, int z, int& sky, int& block)> light;      // the light stored at a cell (the sky light as it is by day)
    // Villagers: a bed within reach of (x, y, z) that no villager has claimed (VillagerMakeLove's vacant bed), and a bed's occupied
    // state set (false when no bed is there any more).
    std::function<std::optional<std::array<int, 3>>(int x, int y, int z)> freeBed;
    std::function<bool(int x, int y, int z, bool occupied)> setBedOccupied;
    std::function<void(Mob& villager)> villagerWorks;  // it is at its job site: the sound of its trade, and its offers restocked when they need it
    std::function<void(int x, int y, int z, const std::string& name)> nameBlock;  // a block entity's custom name (a named copper golem's statue)
};

[[nodiscard]] int wolfArmorCrack(const ItemStack& armour);  // Crackiness.WOLF_ARMOR: 0 whole .. 3 nearly gone

// What a tick knows about the world and the player.
// Entity.playAmethystStepSound: a step on #crystal_sound_blocks chimes, once a second at most, louder and higher the more often.
[[nodiscard]] inline bool crystalSoundBlock(std::string_view name) { return name == "amethyst_block" || name == "budding_amethyst"; }
inline void crystalStep(float& intensity, int ticksSince, float roll, float& volume, float& pitch) {
    intensity = std::min(1.0f, intensity * static_cast<float>(std::pow(0.997, ticksSince)) + 0.07f);
    pitch = 0.5f + intensity * roll * 1.2f;
    volume = 0.1f + intensity * 1.2f;
}

// What a mob knows of the player it has to do with.
struct MobPlayer {
    std::array<double, 3> player{};  // the player's feet
    std::array<double, 3> playerVelocity{};  // (a lead held by the player pulls with it: Leashable's relative velocity)
    std::array<int, 3> bedFoot{}, bedHead{};  // (the two halves of that bed)
    std::array<double, 3> playerLook{0.0, 0.0, 1.0};  // where the player looks (a creaking freezes in sight)
    std::uint8_t playerEffects = 0;  // bit 0 slowness, 1 poison, 2 weakness (what a witch throws next)
    std::string playerHolding;  // the item in the player's hand ("wheat"): animals follow their food (TemptGoal); empty for a spectator
    double playerEyeY = 0.0;
    float playerYaw = 0.0f, playerPitch = 0.0f;
    float playerWidth = 0.6f, playerHeight = 1.8f;
    bool playerTargetable = false;   // alive, in survival or adventure
    bool playerPushable = false;     // on its feet: alive, not a spectator, not riding, not asleep
    bool playerThere = false, playerClimbing = false;  // alive and no spectator (it pushes mobs, also as it rides); on a ladder (then nothing pushes it)
    float playerHealth = 20.0f;
    bool playerSneaking = false;
    bool playerSprinting = false;  // (an armadillo rolls up at a sprinting player)
    bool playerSwimming = false;   // (a dolphin swims along with a swimming player)
    bool playerSleeping = false;   // (a cat comes to the bed)
    bool playerHero = false;       // has the hero of the village effect (villagers give presents)
    // A tamed parrot may land on the player's shoulder (on the ground, not flying, not in water, riding nothing: LandOnOwnersShoulderGoal,
    // ServerPlayer.setEntityOnShoulder); those on it get off (ServerPlayer.handleShoulderEntities: falling, in water, flying, asleep; hurt;
    // dead; a spectator).
    bool shoulderLand = false, shoulderDrop = false;
    bool playerWearsGold = false;    // a piece of #piglin_safe_armor worn (piglins leave the player be)
    int mount = 0;                         // the mob the player rides (0: none)
    int trading = 0;                       // the one they trade with (it murmurs about it)
    float mountForward = 0.0f, mountStrafe = 0.0f;  // the keys, -1..1
    float mountJump = 0.0f;  // the jump bar released this tick (PlayerRideableJumping.getPlayerJumpPendingScale: 0.4..1; 0 none)
};

struct MobTick : MobPlayer {
    const Level* level = nullptr;
    bool spectating = false;         // (nothing comes by itself round a spectator)
    bool thundering = false;       // (a worried panda cowers)
    std::optional<std::array<double, 3>> worldSpawn;  // (nothing comes by itself within 24 of it)
    long long gameTime = 0;
    bool night = false;                                // (a creaking goes back into its heart by day)
    std::optional<std::array<double, 3>> raidCentre;  // a raid is on: its middle (raiders with nobody to fight go there)
    int difficulty = 2;              // 0 peaceful .. 3 hard
    long long dayTime = 0;
    float darkSteps = 0.0f;          // how many levels of sky light the night takes away
    int dimension = 0;               // 0 overworld, 1 the Nether, 2 the End, 3 and up a data pack's
    bool zombify = true;             // piglins and hoglins turn here (the dimension type's piglins_zombify)
    bool heat = false;               // snow golems melt here (snow_golem_melts)
    // A data pack's dimension (3 and up), from its dimension type: the floor, the highest spot under a roof (0: open sky) and how
    // dark monsters need it.
    int minY = -64, roof = 0;
    int monsterBlockLight = 0, monsterLightMin = 0, monsterLightMax = 7;
    // LevelReader.getMaxLocalRawBrightness of a spot with this light of the sky and of blocks.
    [[nodiscard]] int rawLight(int sky, int block) const { return std::max(block, sky - static_cast<int>(darkSteps)); }
    bool spawnMobs = true, spawnMonsters = true, mobGriefing = true, daylightBurns = true;
    int maxCramming = 24;         // the game rules max_entity_cramming (0: no limit) and universal_anger
    bool universalAnger = false;
    int renderDistance = 12;
    std::vector<std::array<int, 3>> jukeboxes;  // the jukeboxes playing a song (an allay within 10 dances)
    std::function<bool(int chunkX, int chunkZ)> isChunkRendered;
};

// MaceItem.getAttackDamageBonus: 4 a block for the first three blocks fallen, 2 for the next five, 1 after that; Density adds 0.5 a level a block.
[[nodiscard]] inline float maceSmashDamage(double fall, int densityLevel) {
    const double base = fall <= 3.0 ? 4.0 * fall : fall <= 8.0 ? 12.0 + 2.0 * (fall - 3.0) : 22.0 + (fall - 8.0);
    return static_cast<float>(base + 0.5 * densityLevel * fall);
}
// CombatRules.getDamageAfterAbsorb: the share of a blow the armour takes, protection / 25, less Breach's 0.15 a level (kept in 0 to 1).
[[nodiscard]] inline float armorEffectiveness(float protection, int breachLevel) {
    return std::clamp(protection / 25.0f - 0.15f * static_cast<float>(breachLevel), 0.0f, 1.0f);
}

class Mobs {
public:
    explicit Mobs(MobsHost host, std::uint64_t seed = 0);

    // Puts a mob in the world; null for a type that is not in the table.
    void discard(int id);  // gone without a death: no drops, no explosion
    Mob* spawn(const std::string& type, double x, double y, double z, bool persistent = false);
    // One game tick for every mob and shot, then the coming and going of mobs.
    // `second`: splitscreen's other player (null: there is one). Each mob then has to do with one of the two, told to MobsHost::sit before its turn.
    void tick(const MobTick& in, const MobTick* second = nullptr);
    int seat = 0;  // the player whose blows, shots and hands these are now (MobsHost::sit; the session's own changes too)

    [[nodiscard]] std::vector<Mob>& mobs() { return mobs_; }
    [[nodiscard]] const std::vector<Mob>& mobs() const { return mobs_; }
    [[nodiscard]] const std::vector<Projectile>& projectiles() const { return shots_; }
    [[nodiscard]] std::vector<Projectile>& projectiles() { return shots_; }
    // The game is frozen (/tick freeze): everything drawn where it stands, not between two ticks.
    void standStill() {
        for (Mob& m : mobs_) m.xo = m.x, m.yo = m.y, m.zo = m.z, m.yawo = m.yaw, m.limbSpeedO = m.limbSpeed, m.limbPosO = m.limbPos;
        for (Projectile& p : shots_) p.xo = p.x, p.yo = p.y, p.zo = p.z, p.yawO = p.yaw, p.pitchO = p.pitch;
    }
    // Mob.equip from an equipment loot table (an ominous trial spawner's): each stack in its slot, never dropped.
    static void lendGear(Mob& m, const std::vector<ItemStack>& items);
    // A structure's entity at (x, y, z) is put in the world once: true the first time (it is then remembered, and saved).
    bool placeOnce(int x, int y, int z) { return placed_.insert({x, y, z}).second; }
    // The nearest live mob whose box the line meets within `maxDistance`; its id, or -1.
    [[nodiscard]] int pick(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    // Every live mob whose box the line meets between minDistance and maxDistance along it (a spear's stab), nearest first.
    [[nodiscard]] std::vector<int> pickAll(const std::array<double, 3>& eye, const std::array<double, 3>& look, double minDistance, double maxDistance) const;
    // The player hits a mob (or an explosion or a fall does): damage after armor, the knockback's strength, and where it came from. True when it counted.
    // Armour takes its share (CombatRules.getDamageAfterAbsorb) unless the kind of damage goes through it (a fall, fire, drowning).
    // `byMob`: the mob that dealt it (0: none), which a hostile or neutral one turns on (HurtByTargetGoal) instead of the player.
    // `breachLevel`: the Breach levels of the weapon, which thin the armour (armorEffectiveness).
    bool hurt(int id, float amount, double fromX, double fromZ, float knockback, bool byPlayer, bool bypassArmor = false, int byMob = 0, int breachLevel = 0, bool magic = false);
    bool hitStand(int id, bool creative, bool dropsStand = true);  // a player's blow on an armor stand: the first wobbles it, a second within five ticks breaks it
    bool standHandSwap(int id, ItemStack& hand, bool creative);  // a stand's hands with its arms shown (ArmorStand.swapItem): see mob.cpp
    // Whether a live mob or armor stand (not the player) has a box overlapping `box`: a stand cannot be placed there.
    [[nodiscard]] bool occupied(const Aabb& box) const;
    // LivingEntity.knockback on its own: a push of this strength away from the direction (towardX, towardZ) (the blow of a sprinting player pushes a second time, along where they look).
    // MobEffect.onMobHurt / onMobRemoved, for a mob or the player: infested lets silverfish out of a hurt one time in ten; one that dies
    // wind charged bursts, weaving leaves cobwebs (`webs`: may it change blocks), oozing two slimes.
    void infestedHurt(const StatusEffects& effects, double x, double y, double z);
    void deathEffects(const StatusEffects& effects, double x, double y, double z, double height, bool webs);
    void forgivePlayer();  // NeutralMob.playerDied: the angry ones let it go (the game rule forgive_dead_players)
    void dropPearls();     // the player's ender pearls in the air vanish (ender_pearls_vanish_on_death)
    [[nodiscard]] int playerCrowd() const { return playerCrowd_; }  // how many mobs stood in the player last tick (max_entity_cramming)
    int playerLooting = 0;  // the looting of the player's weapon while their blow lands (set by the session round Mobs::hurt)
    float dealtResisted = 0.0f, dealtAbsorbed = 0.0f;  // what mobs' Resistance and Absorption took off the player's blows, until the statistics read it
    bool unprovoked = false;  // the blow being dealt angers nobody (a wind charge on the kinds that let it pass)
    bool igniting = false;  // the blow is fire's (a burning arrow): a TNT minecart it breaks is lit instead (MinecartTNT.damageSourceIgnitesTnt)
    void push(int id, float strength, double towardX, double towardZ);
    void angerPiglins(double x, double y, double z);
    void setListened(bool on) { listened_ = on; }  // a sculk sensor or a warden is near: MobsHost::vibration is told
    // Allay.vibration: allays within 16 of a note block that sounded remember it 30 s and bring what they gather there.
    void heardNoteBlock(int x, int y, int z);
    // The mobs within 2 x radius are thrown from (x, y, z) by 1 - distance / (2 x radius) (a wind burst's push; no damage).
    void windPush(double x, double y, double z, float radius, double strength);
    // LightningBolt.tick / Entity.thunderHit: the mobs within the bolt's box (3 round it, 3 below to 9 above) are struck: a creeper is
    // charged, a pig turns into a zombified piglin and a villager into a witch, a mooshroom changes colour, the rest burn 8 s and take 5.
    std::vector<std::string> thunderHit(double x, double y, double z, int difficulty);  // (what it struck, by their kinds before)
    [[nodiscard]] Mob* find(int id);
    void wakeVillager(Mob& m);
    bool wakeVillagerIn(const std::array<int, 3>& bedHead);  // AbstractBedBlock.kickVillagerOutOfBed: false when none sleeps there
    // Slime.setSize: its health (size squared), box, speed and blow. For /summon {Size:n} (n + 1) and saves.
    void resize(int id, int size);
    // WorldgenRandom.seedSlimeChunk(x, z, seed, 987234911).nextInt(10) == 0: slimes spawn below y 40 in this chunk.
    [[nodiscard]] static bool slimeChunk(int chunkX, int chunkZ, std::int64_t seed);
    // Animal.mobInteract / Cow / Sheep: what a right click with `held` does to mob `id`. 0 nothing, 1 one of the item is used (fed),
    // 2 the bucket becomes milk, 3 the shears wear by one (a sheep or a snow golem was shorn), 4 a villager's trades open, 5 a pet sat down or stood up,
    // 6 the player gets in, 7 a chest or hopper minecart's window opens (its cartItems).
    // 8 the horse inventory opens (a sneaking click on a tamed adult of the horse family).
    int interact(int id, const std::string& held, bool sneaking = false);
    // Mob.pickUpItem / canReplaceCurrentItem: whether mob `m` takes one of `item` (armour into its slot when better, a weapon into the
    // hand when it hits harder, anything into an empty hand). True when it did; `swapped` is what it let go ("" for nothing). `components`: the
    // offered stack's; `swappedComponents` gets those of what it let go.
    bool offerItem(Mob& m, const ItemStack& item, ItemStack& swapped);
    [[nodiscard]] int count(MobKind kind) const;
    // OwnerHurtTargetGoal / OwnerHurtByTargetGoal: the player hit mob `id`, or it hit the player: tamed wolves that stand go for it.
    void ownerFight(int id);
    // The mob whose tick is running now (0 outside one): who a hurtPlayer from that tick came from.
    [[nodiscard]] int attacker() const { return attacker_; }
    // The projectile in flight now: the mob that shot it (0: none, or no mob's) and its damage type's message id ("arrow", "fireball").
    [[nodiscard]] int shooter() const { return shooter_; }
    [[nodiscard]] const char* shotCause() const { return shotCause_; }
    [[nodiscard]] const Projectile* shot() const { return shot_; }  // and itself
    // Player.deflectProjectile (#redirectable_projectile): a ghast's fireball or a wind charge within `reach` along the view flies off where the player looks, theirs now.
    bool turnShot(const std::array<double, 3>& eye, const std::array<double, 3>& look, double reach);
    // /kill and /gamemode peaceful: removes the mobs the test selects, returning how many.
    int remove(const std::function<bool(const Mob&)>& which);
    void clear();
    // A shot from outside (the player's bow, a dispenser): not used yet.
    void shoot(Projectile::Kind kind, double x, double y, double z, double vx, double vy, double vz, float damage, int ownerId);
    // The player's stuck arrows within reach of their feet at (x, y, z) are taken out of the world; how many (AbstractArrow.playerTouch).
    // AbstractArrow.playerTouch: the arrows in the ground within the player's reach. `take` puts one away (false: no room, it stays);
    // a creative player also clears those nobody else can pick up. How many went.
    int pickUpArrows(double x, double y, double z, bool creative, const std::function<bool(ItemStack)>& take);
    // A vibration at (x, y, z) set off by the player (GameEvent): the wardens within 16 that are listening grow angrier by `anger` (35; a
    // projectile's 10) and go to look there.
    void hearVibration(double x, double y, double z, int anger);
    // A warden summoned by a shrieker climbs out of the ground first (Warden.applyEmergingPose: 134 ticks).
    void emerge(int id);
    // ThrownTrident.tryPickup: the tridents stuck or come back near the player are taken; the ones the player may keep are returned.
    std::vector<ItemStack> pickUpTridents(double x, double y, double z);
    [[nodiscard]] Projectile& lastShot() { return shots_.back(); }
    // A cloud of a potion at (x, y, z) (dragon's breath: "dragon_breath").
    void addCloud(const std::string& potion, double x, double y, double z) {
        EffectCloud c;
        c.x = x;
        c.y = y;
        c.z = z;
        c.potion = potion;
        clouds_.push_back(std::move(c));
    }
    // LivingEntity.addEffect on mob `id`: refused for what it cannot have (canBeAffected: no poison or regeneration for the undead, no
    // poison for spiders, no wither for withers and wither skeletons, nothing for the dragon); the instant ones act at once, by `scale`.
    bool addEffect(int id, const StatusEffect& e, float scale = 1.0f, bool byPlayer = false);
    // A potion's effects on mob `id`: the lasting ones for `durationScale` of their time (a splash rounds and drops 20 ticks or less), the
    // instant ones by `instantScale`.
    void potionOnMob(int id, const std::string& potion, double durationScale, double instantScale, bool splash, bool byPlayer);
    // ServerExplosion.hurtEntities for the mobs: each within the blast's reach (its diameter) is hurt by (e^2 + e) / 2 x 7 x diameter + 1 and
    // pushed by e, e = (1 - distance / diameter) x how much of its box the blast sees (`seen`). Carts and boats too (a TNT cart is lit).
    void explosion(double x, double y, double z, float radius, const std::function<float(const Aabb&)>& seen);
    // Ravager.blockedByItem: the player's shield stopped mob `id`'s blow; a ravager is stunned one time in two, else it throws the player.
    void blockedByShield(int id);
    // A mob made by a block that breaks during a mob tick (a wither's break, a blast): it joins after the tick, as spawn() would reallocate mobs_ under the walk.
    // ponytail: such a mob is persistent (the pending list spawns that way), so it never despawns.
    void queueSpawn(const std::string& type, double x, double y, double z) { pending_.push_back({type, x, y, z}); }
    // A thrown splash potion (ThrownSplashPotion); ownerId -1 for the player.
    void throwPotion(const std::string& potion, double x, double y, double z, double vx, double vy, double vz, int ownerId, bool lingering = false);
    [[nodiscard]] const std::vector<EffectCloud>& clouds() const { return clouds_; }
    bool takeBreath(const Aabb& player);  // a bottle filled at a cloud of dragon's breath within 2 blocks, which shrinks: true if there was one
    // LeadItem.bindPlayerMobs: the mobs the player holds within 7 blocks of the fence at (x, y, z) are tied to a knot there; how many.
    int tieToFence(int x, int y, int z, const std::array<double, 3>& player);
    // ItemSteerable.boost: a carrot on a stick spurs the saddled pig being ridden; false if it is already running.
    bool boost(int id);
    [[nodiscard]] static int seatsOf(const Mob& m);  // how many it carries (a camel and a boat two, a chest boat and the rest one)
    // The seat (EntityType passengerAttachments): how high over its feet the rider sits.
    void camelPose(Mob& m, bool sit);  // a camel sits down or gets up, unless it already does
    [[nodiscard]] static double seatHeight(const Mob& m);  // (Entity.getPassengerAttachmentPoint)
    [[nodiscard]] static double seatAhead(const Mob& m);
    [[nodiscard]] float effectiveDifficulty(double x, double z) const;  // DifficultyInstance.getEffectiveDifficulty at a place

    // CatRelaxOnOwnerGoal.stop: the player at (x, y, z) slept the night; a cat that kept them company leaves a present, 7 times in 10.
    void morningGifts(const Level& level);

    // Saving: the mobs as they are and the chunks that already had their animals.
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& tag);
    // A mob going to another dimension, with what rides it: taken out of this world (its lead drops), as toNbt keeps them; and put into the
    // world again at (x, y, z): the id of the first (0: none).
    [[nodiscard]] NbtTag takeOut(int id);
    int bring(const NbtTag& list, double x, double y, double z);
    void markPopulated(int cx, int cz) { populated_.emplace(cx, cz); }  // its animals are there already (a chunk the game made)
    std::vector<int> loadList(const NbtTag& list);  // (their ids, 0 for one that could not be made)
    [[nodiscard]] static NbtTag copyOf(const Mob& m) { return listToNbt({&m}); }  // (as takeOut gives it; it stays)

private:
    friend struct MobBrain;
    [[nodiscard]] static NbtTag listToNbt(const std::vector<const Mob*>& list);
    void splash(const Projectile& p, int directMob, bool directPlayer, const MobTick& in);
    void tickClouds(const MobTick& in);
    void tickEffects(Mob& m);
    // Who pushes whom (Entity.push and LivingEntity.pushEntities; measured against the game, 2026-12-28).
    struct Spot {
        float x, z, half;
    };
    std::vector<Spot> spots_;  // where each mob is and half its width: near enough to look at its box
    std::vector<int> solid_;   // the places in mobs_ of those that others bump into: boats, shulkers, grown happy ghasts
    std::vector<Aabb> inWay_;
    int playerCrowd_ = 0;
    const MobTick* now_ = nullptr;
    [[nodiscard]] Aabb playerBox() const;
    [[nodiscard]] int rootOf(const Mob& m);        // what it rides on, at the bottom; itself when it rides nothing
    [[nodiscard]] int playerRoot();
    [[nodiscard]] bool pushable(const Mob& m) const;
    [[nodiscard]] bool ridden(const Mob& m) const;
    [[nodiscard]] const std::vector<Aabb>* inWayOf(const Mob& m, double dx, double dy, double dz);  // the boxes it bumps into on that way; null: none
    void apart(Mob* self, Mob* by, bool onClient);  // the two go apart; null: the player, who goes only when that is worked out on their own machine
    void pushBy(Mob& self, Mob* by, bool onClient);  // self.push(by)
    void cartPushBy(Mob& cart, Mob* by);
    void pushFrom(std::size_t at);     // a mob's own turn, at the end of its tick: all that touch it
    void pushFromPlayer();
    void chooseSeats(const MobTick& first, const MobTick& second);
    void turnTo(int who) { if (seat != who && host_.sit) host_.sit(who); }
    const MobTick* first_ = nullptr;  // (during tick, as the next)
    const MobTick* second_ = nullptr;
    void vehicleMeets(Mob& v);         // a boat or cart: who touches it gets in, or is pushed
    [[nodiscard]] bool boards(Mob& v, const Mob& r) const;
    bool universalAnger_ = false;
    int maxCramming_ = 24;
    void flingPlayerFrom(const Mob& m);
    std::array<double, 3> playerAt_{};
    bool griefing_ = true;  // mob_griefing this tick (a mob's blast breaks blocks only with it)
    std::vector<EffectCloud> clouds_;
    long long cloudTicks_ = 0;
    [[nodiscard]] float random() { return static_cast<float>(static_cast<std::uint32_t>(rng_() >> 40)) * (1.0f / 16777216.0f); }  // (std::uniform_real_distribution goes through long double)
    [[nodiscard]] int randomInt(int bound) { return bound <= 0 ? 0 : static_cast<int>(random() * static_cast<float>(bound)) % bound; }

    void tickMob(Mob& m, const MobTick& in);
    void startAdmiring(Mob& m);
    void tickSurroundings(Mob& m, const MobTick& in);
    void callReinforcement(Mob& m, const MobTick& in);
    bool chargedBlast_ = false;  // a charged creeper is going off: the first it kills leaves its head
    [[nodiscard]] static bool undeadMob(const Mob& m);  // a piglin takes gold to admire (PiglinAi.holdInOffHand)
    void tickRidden(Mob& m, const MobTick& in);
    void tickCart(Mob& m, const MobTick& in);
    void tickFangs(Mob& m);
    void tickDragonDying(Mob& m);  // (EnderDragon.tickDeath: the dragon's own dying phase, instead of the fall to its side)
    void primeCart(Mob& m);
    void explodeCart(Mob& m, double speedSquared);
    struct Pending {
        std::string type;
        double x, y, z;
        int targetMob = 0;  // a vex: the mob its evoker casts at (VexCopyOwnerTargetGoal)
        std::function<void(Mob&)> setUp;  // what the new mob is given (a zombie villager the villager's data, a baby its bed)
    };
    std::vector<Pending> pending_;  // mobs made during the tick (an evoker's vexes): they join after it
    void tickShots(const MobTick& in);
    void naturalSpawning(const MobTick& in);
    void tickHived(Mob& m, const MobTick& in);
    // Parrot.imitateNearbyMobs: one time in two, the sound of a monster within 20 that a parrot can imitate; true when it made one.
    bool imitateNearby(const Mob& m);
    void populateNests(int cx, int cz, const Level& level);

public:
    // BeehiveBlock: the hive at (x, y, z) was harvested without smoke or broken: its bees come out angry, and those near turn on the player.
    void angerBees(int x, int y, int z, bool released, bool angry = true);  // (not angry: a dispenser took the honey)
    // A hive broken with silk touch: the bees inside leave the world with it (their number; ponytail: not each bee's own data, they come back as plain bees).
    int takeBees(int x, int y, int z);
    // A hive item put down with bees in it: they are inside, as if they had just gone in (BeehiveBlockEntity.addOccupant from the bees component).
    void putBees(int x, int y, int z, int count);

private:
    bool pickFromTable(const char* category, int x, int y, int z, std::string& id, int& count);
    void populateChunks(const MobTick& in);
    void despawn(const MobTick& in);
    void die(Mob& m);
    [[nodiscard]] bool darkEnough(const MobTick& in, int sky, int block);
    int spawnGroup(const std::string& id, int count, int x, int y, int z, const MobTick& in, bool monster, bool exact = false);

    MobsHost host_;
    bool listened_ = false;
    std::vector<Mob> mobs_;
    std::vector<Projectile> shots_;
    std::set<std::pair<int, int>> populated_;  // chunks whose animals have been placed
    std::set<std::array<int, 3>> placed_;      // where a structure's own entities were put (a village's villagers, a mineshaft's cart): once only
    std::mt19937_64 rng_;
    int nextId_ = 1;
    bool natural_ = false;  // (spawnGroup is at work: the mob comes by itself)
    bool loading_ = false;  // (fromNbt: what spawn would roll, a jockey or a baby, comes from the save instead)
    int pathBudget_ = 0;  // paths that may still be found this tick
    void breed(Mob& a, Mob& b);
    void equip(Mob& m);
    [[nodiscard]] const CubeKind* cubeKind(const Mob& m);  // of a sulfur cube with a block in it; null for any other mob
    bool primeCube(Mob& m, bool soon);
    void knockCube(Mob& m, const CubeKind& kind, float amount, double fromX, double fromZ, bool byPlayer, int byMob);
    void rollCubes(const MobTick& in);
    void tickMirror(Mob& m);
    void moveCube(Mob& m, const CubeKind& kind, const Level& level);
    std::vector<CubeKind> kinds_;                       // the archetypes, read when first asked for
    std::map<std::string, const CubeKind*> cubeKinds_;  // by the item inside, each looked up once
    std::optional<std::array<double, 7>> aim_;          // the player's eyes, the way they look, and their feet's height, as of the last tick
    std::array<double, 3> playerWas_{};  // the player's place a tick ago
public:
    void say(const Mob& m, const char* what);  // (LivingEntity.makeSound: "yes", "no")
private:
    void sayAs(const Mob& m, const std::string& event, bool hostile);  // one of its voice's sounds, at its volume and pitch
    [[nodiscard]] std::string ambientOf(const Mob& m, const MobTick& in);
    void stepSound(Mob& m, const Level& level);
    void setSlimeSize(Mob& m, int size);
    void setPhantomSize(Mob& m, int size);
    [[nodiscard]] float specialMultiplier(const Mob& m) const;
    void enchantSpawnGear(Mob& m, bool always = false);
    void tickTraps(const MobTick& in);
    std::vector<Mob> splits_;   // the small slimes a big one broke into this tick (added after the tick)
    std::int64_t worldSeed_ = 0;
    int difficulty_ = 2;
    int attacker_ = 0;
    int shooter_ = 0;
    const char* shotCause_ = nullptr;
    const Projectile* shot_ = nullptr;
    void tell(const char* event, const Mob& m, const std::string& subject = {}, float amount = 0.0f) { if (host_.advancement) host_.advancement(event, m, subject, amount); }
    // The way a dragon flies (its phase's Path and target), and how it turns.
    struct DragonRoute {
        int id = 0;
        int phase = -1;                        // the phase (Mob::burst) this belongs to
        std::vector<std::array<int, 3>> path;  // still to come
        bool planned = false;                  // a path was made in this phase
        std::array<std::array<double, 3>, 24> points{};  // the 24, once `placed`
        bool placed = false;
        std::array<double, 3> target{};
        bool flying = false, clockwise = false;  // flying: `target` holds where to
        int count = 0;                         // the strafe's fireball charge, the ticks since the charge got there
        float turning = 0.0f;                  // EnderDragon.yRotA
        double drag = 1.0;                     // what the next move keeps of its speed
        bool inWall = false;
    };
    std::vector<DragonRoute> dragonRoutes_;
    DragonRoute& dragonRoute(int id);
    long long dayTime_ = 0;
    long long tickCount_ = 0;
};

// LocalPlayer.aiStep's riding jump: the bar fills while jump is held (a tenth a tick to 0.9, then it falls back) and on release gives the
// mount its jump (`tick` returns the scale, 0.4..1; 0 on other ticks); the bar shows the charge for 10 ticks after.
struct RidingJump {
    int ticks = 0;
    float scale = 0.0f;
    bool was = false;
    float tick(bool jumping);
};
// The horse family: horse, donkey, mule, llama, camel (AbstractHorse); the ones that carry a chest (AbstractChestedHorse).
[[nodiscard]] bool horseFamily(const std::string& id);
// A mob's score holder (its lasting uuid in the game's UUID form): its scores and team membership go by it.
[[nodiscard]] std::string mobScoreHolder(const Mob& m);
// Panda.getVariant: the gene a panda shows (brown and weak are recessive: shown only when both genes are it; otherwise normal).
[[nodiscard]] std::string pandaGene(const Mob& m);

[[nodiscard]] bool chestedKind(const std::string& id);
// AbstractHorse.createOffspringAttribute: a foal's stat from its parents' (a, b), kept in [min, max] by folding back, `rolls` the three
// random doubles it draws.
[[nodiscard]] double horseOffspring(double a, double b, double min, double max, const std::array<double, 3>& rolls);
// The columns of the horse inventory's chest (AbstractHorse.getInventoryColumns): 5 for a chested donkey or mule, a chested llama's strength.
[[nodiscard]] int horseColumns(const Mob& m);

// A path over the blocks (Falcon's own A*, not the game's PathNavigation): the cells a mob of this size can stand on from its feet to near `goal`, the nearest it could get if the goal is
// out of reach. Empty when it is already there or nothing is walkable. `maxNodes` bounds the search.
[[nodiscard]] std::vector<std::array<int, 3>> findMobPath(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, float width, float height, int maxNodes,
                                                          bool canSwim, bool opensDoors = false,  // (opensDoors: through closed wooden doors)
                                                          SnowWalk snow = SnowWalk::Never);
// HappyGhast.getRiddenInput with travel's speed: what a tick of the rider's keys adds to a harnessed happy ghast's motion (it then moves and keeps 0.91 of it).
// Entity.push: what a body (dx, dz) away from another gets from it in a tick; the other gets the opposite.
[[nodiscard]] std::array<double, 2> entityPush(double dx, double dz);
[[nodiscard]] std::array<double, 3> happyGhastPush(float yawDegrees, float pitchDegrees, float forward, float strafe, bool jump);
// A flyer's path through the air (open, dry, safe cells) to next to `goal`; the nearest it got if out of reach.
[[nodiscard]] std::vector<std::array<int, 3>> findFlyPath(const Level& level, const std::array<int, 3>& from, const std::array<int, 3>& goal, int maxNodes);
// Whether a cell stops a walking mob (a full block) and whether it hurts one (lava, fire, a cactus ...).
void indexMobBlocks();  // works out what each block is to a walking mob now, not when the first one walks
[[nodiscard]] bool mobBlocks(Block b);
[[nodiscard]] bool mobHazard(Block b);
// A spot for a player taken at random near (x, y, z) (ChorusFruit: TeleportRandomlyConsumeEffect): up to 16 cells within `reach` blocks each way, with air at feet and head and
// a full block under the feet. Its cell centre is returned; empty when no try finds one.
[[nodiscard]] std::optional<std::array<double, 3>> findRandomTeleportSpot(const Level& level, double x, double y, double z, int reach, std::mt19937& rng);

}  // namespace falcon
