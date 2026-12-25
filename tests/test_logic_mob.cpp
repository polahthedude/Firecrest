// The mobs' path finder (world/mob_path.cpp) on a flat world of stone with walls and steps built on it, and the species table.
#include "falcon/render/entity_model.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/villager_trades.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>

namespace {

using namespace falcon;

// Chunks -2..2 of stone below y = 0 (the ground is the blocks at y = -1; a mob stands in the cells at y = 0).
Level flatWorld(Block stone) {
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);  // y -64 to -1
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

bool pathTouches(const std::vector<std::array<int, 3>>& path, int x, int y, int z) {
    return std::any_of(path.begin(), path.end(), [&](const std::array<int, 3>& c) { return c[0] == x && c[1] == y && c[2] == z; });
}

}  // namespace

void testMobPath() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;

    // Open ground: straight along.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(path.size() >= 5);
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2]) <= 1);
        for (const auto& c : path) LCHECK(c[1] == 0);
    }
    // A wall two blocks high across the way: it goes round the end of it, and never through.
    {
        Level level = flatWorld(*stone);
        for (int z = -4; z <= 4; ++z) {
            for (int y = 0; y <= 1; ++y) level.setBlock(3, y, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 0, 0}, 0.6f, 1.8f, 800, false);
        LCHECK(!path.empty());
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && std::abs(path.back()[2]) <= 1);
        LCHECK(std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return std::abs(c[2]) > 4; }));
        for (const auto& c : path) LCHECK(!(c[0] == 3 && std::abs(c[2]) <= 4 && c[1] <= 1));
    }
    // A step of one block: it climbs it.
    {
        Level level = flatWorld(*stone);
        for (int z = -6; z <= 6; ++z) {
            for (int x = 3; x <= 8; ++x) level.setBlock(x, 0, z, *stone);
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 1, 0}, 0.6f, 1.8f, 300, false);
        LCHECK(!path.empty());
        LCHECK(pathTouches(path, 3, 1, 0) || std::any_of(path.begin(), path.end(), [](const std::array<int, 3>& c) { return c[1] == 1; }));
        LCHECK(std::abs(path.back()[0] - 6) <= 1 && path.back()[1] == 1);
    }
    // A step of two blocks cannot be climbed: the path stops where it can go no further.
    {
        Level level = flatWorld(*stone);
        for (int z = -32; z <= 47; ++z) {  // (all across: no way round it)
            for (int x = 3; x <= 8; ++x) {
                for (int y = 0; y <= 1; ++y) level.setBlock(x, y, z, *stone);
            }
        }
        const auto path = findMobPath(level, {0, 0, 0}, {6, 2, 0}, 0.6f, 1.8f, 600, false);
        for (const auto& c : path) LCHECK(c[0] < 3);
    }
    // Already there: nothing to walk.
    {
        Level level = flatWorld(*stone);
        const auto path = findMobPath(level, {0, 0, 0}, {0, 0, 0}, 0.6f, 1.8f, 100, false);
        LCHECK(path.empty());
    }
    // The species table: the ones the game spawns have the game's health.
    const MobSpecies* zombie = mobSpecies("zombie");
    const MobSpecies* dragon = mobSpecies("ender_dragon");
    LCHECK(zombie != nullptr && zombie->health == 20.0f && zombie->attack == 3.0f);
    LCHECK(dragon != nullptr && dragon->health == 200.0f);
    LCHECK(mobSpecies("pig") != nullptr && mobSpecies("pig")->kind == MobKind::Passive);
    LCHECK(mobSpecies("not_a_mob") == nullptr);
}

// How fast a mob walks and how far a blow throws it, measured on flat stone tick by tick against what the game does. A walking mob speeds itself up by its speed attribute times its own
// forward input (Mob.setSpeed makes that the attribute too, times 0.98): a zombie (0.23) gets 0.23 * 0.23 * 0.98 = 0.052 a tick, and the ground's 0.546 a tick holds it back, which
// ends at 0.114 blocks a tick: 2.3 blocks a second. A blow throws a mob 0.4 a tick from rest (LivingEntity.knockback), which the air (0.91 a tick) takes down slowly.
void testMobMovement() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    const auto makeTick = [&](const Level& level) {
        MobTick in;
        in.level = &level;
        in.player = {20.5, 0.0, 0.5};
        in.playerEyeY = 1.62;
        in.playerTargetable = true;
        in.difficulty = 2;
        in.dayTime = 18000;
        in.daylightBurns = false;
        in.spawnMobs = false;
        in.spawnMonsters = false;
        return in;
    };
    // A zombie after the player: its speed once it has got going.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr);
        if (zombie == nullptr) return;
        const int id = zombie->id;
        const MobTick in = makeTick(level);
        double at40 = 0.0, at100 = 0.0;
        for (int t = 1; t <= 100; ++t) {
            mobs.tick(in);
            if (t == 20) at40 = mobs.find(id)->x;
            if (t == 80) at100 = mobs.find(id)->x;
        }
        const double perSecond = (at100 - at40) / 3.0;  // (60 ticks)
        std::printf("  a zombie chasing: %.2f blocks a second\n", perSecond);
        LCHECK(perSecond > 2.0 && perSecond < 2.6);
    }
    // A villager in the open runs from a zombie 5 blocks off (VillagerHostilesSensor: zombies within 8) and is farther off after 3 seconds.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        const int vid = mobs.spawn("villager", 5.5, 0.0, 0.5, true)->id;
        MobTick in = makeTick(level);
        in.playerTargetable = false;
        for (int t = 0; t < 60; ++t) mobs.tick(in);
        const Mob* v = mobs.find(vid);
        if (v != nullptr) std::printf("  a villager running from a zombie: x %.2f (hostile %d)\n", v->x, v->hostile);
        LCHECK(v != nullptr && v->x > 9.0);
    }
    // A zombie with no player to go for goes for a villager and hurts it (NearestAttackableTargetGoal<AbstractVillager>); a cow is left alone.
    // (In a pen: in the open a villager runs faster than a zombie walks.)
    {
        Level level = flatWorld(*stone);
        for (int i = -1; i <= 7; ++i) {
            for (int y = 0; y <= 1; ++y) {
                level.setBlock(i, y, -1, *stone), level.setBlock(i, y, 2, *stone);
                if (i <= 1) level.setBlock(-1, y, i, *stone), level.setBlock(7, y, i, *stone);
            }
        }
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* zombie = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        Mob* villager = mobs.spawn("villager", 6.5, 0.0, 0.5, true);
        LCHECK(zombie != nullptr && villager != nullptr);
        if (zombie == nullptr || villager == nullptr) return;
        const int vid = villager->id, zid = zombie->id;
        const float full = villager->health;
        MobTick in = makeTick(level);
        in.playerTargetable = false;  // (a spectator, say: nothing to go for but the villager)
        float lowest = full;
        bool targeted = false;
        for (int t = 0; t < 200; ++t) {
            mobs.tick(in);
            if (const Mob* v = mobs.find(vid)) lowest = std::min(lowest, v->health);
            if (const Mob* z = mobs.find(zid); z != nullptr && z->targetMob == vid) targeted = true;
        }
        LCHECK(targeted);
        LCHECK(lowest < full);
    }
    // A blow on a pig standing still, from the west: it goes east, a metre or so in the first half second.
    {
        Level level = flatWorld(*stone);
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
        LCHECK(pig != nullptr);
        if (pig == nullptr) return;
        const int id = pig->id;
        MobTick in = makeTick(level);
        in.player = {-3.0, 0.0, 0.5};
        for (int t = 0; t < 5; ++t) mobs.tick(in);  // (it lands and settles)
        const double before = mobs.find(id)->x;
        LCHECK(mobs.hurt(id, 1.0f, -3.0, 0.5, 0.4f, true));
        double at10 = 0.0, at30 = 0.0, fastest = 0.0;
        for (int t = 1; t <= 30; ++t) {
            mobs.tick(in);
            fastest = std::max(fastest, std::abs(mobs.find(id)->x - mobs.find(id)->xo));
            if (t == 10) at10 = mobs.find(id)->x - before;
            if (t == 30) at30 = mobs.find(id)->x - before;
        }
        std::printf("  a pig hit: %.2f blocks away after 10 ticks, %.2f after 30 (fastest tick %.2f blocks)\n", at10, at30, fastest);
        LCHECK(at10 > 1.0 && at10 < 3.0);  // (after that it runs off the way it chooses, in panic: no more to say about where it is)
        LCHECK(fastest < 0.6);
    }
}

// Breeding: two cows fed wheat find each other and make a calf (a baby, half size, that drops nothing); the parents wait; wheat makes a
// calf grow; a bucket milks a cow.
void testMobBreeding() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    int xp = 0;
    MobsHost host;
    host.dropExperience = [&](int points, double, double, double) { xp += points; };
    Mobs mobs(host, 7);
    Mob* a = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
    LCHECK(a != nullptr);
    if (a == nullptr) return;
    const int ia = a->id;
    Mob* b = mobs.spawn("cow", 2.5, 0.0, 0.5, true);  // (the first pointer may move now: ids from here on)
    LCHECK(b != nullptr);
    if (b == nullptr) return;
    const int ib = b->id;
    LCHECK(mobs.interact(ia, "carrot") == 0);  // (not cow food)
    LCHECK(mobs.interact(ia, "wheat") == 1 && mobs.interact(ib, "wheat") == 1);
    LCHECK(mobs.interact(ia, "wheat") == 0);  // (already in love)
    MobTick in;
    in.level = &level;
    in.player = {40.5, 0.0, 40.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    for (int t = 0; t < 200 && mobs.mobs().size() < 3; ++t) mobs.tick(in);
    LCHECK(mobs.mobs().size() == 3);
    if (mobs.mobs().size() != 3) return;
    const int calf = mobs.mobs().back().id;
    LCHECK(mobs.find(calf)->growth < -23000 && mobs.find(calf)->height < 1.0f && xp >= 1 && xp <= 7);
    LCHECK(mobs.find(ia)->growth > 5000 && mobs.interact(ia, "wheat") == 0);  // (the parent waits)
    const int before = mobs.find(calf)->growth;
    LCHECK(mobs.interact(calf, "wheat") == 1 && mobs.find(calf)->growth > before);
    LCHECK(mobs.interact(ib, "bucket") == 2);
    // A wandering trader leaves when its time is up (and is saved with what is left of it).
    if (Mob* trader = mobs.spawn("wandering_trader", 3.5, 0.0, 3.5, true)) {
        const int it = trader->id;
        trader->despawnDelay = 5;
        mobs.tick(in);
        LCHECK(mobs.toNbt().get("mobs") != nullptr);
        for (int t = 0; t < 30; ++t) mobs.tick(in);
        LCHECK(mobs.find(it) == nullptr);
    } else {
        LCHECK(false);
    }
    // Shears on a sheep: wool (one to three), and it is shorn until it eats grass.
    int wool = 0;
    MobsHost sheepHost;
    sheepHost.dropItem = [&](ItemStack stack, double, double, double) { wool += stack.count; };
    Mobs flock(sheepHost, 3);
    Mob* sheep = flock.spawn("sheep", 0.5, 0.0, 0.5, true);
    LCHECK(sheep != nullptr);
    if (sheep == nullptr) return;
    const int is = sheep->id;
    LCHECK(flock.interact(is, "shears") == 3 && flock.find(is)->sheared);
    LCHECK((wool >= 1 && wool <= 3) || !itemRegistry().find("white_wool"));  // (the minimal registry of this test may have no wool item)
    LCHECK(flock.interact(is, "shears") == 0);

    // Illagers and piglins: the game's spawn weapons (a piglin's crossbow or golden sword is a coin toss).
    if (Mob* p = flock.spawn("pillager", 8.5, 0.0, 8.5, true)) LCHECK(p->mainHand == "crossbow" && p->health == 24.0f);
    if (Mob* v = flock.spawn("vindicator", 8.5, 0.0, 8.5, true)) LCHECK(v->mainHand == "iron_axe");
    if (Mob* b = flock.spawn("piglin_brute", 8.5, 0.0, 8.5, true)) LCHECK(b->mainHand == "golden_axe" && b->health == 50.0f);
    if (Mob* g = flock.spawn("piglin", 8.5, 0.0, 8.5, true)) LCHECK(g->mainHand == "crossbow" || g->mainHand == "golden_sword" || g->mainHand == "golden_spear");
    LCHECK(flock.spawn("zoglin", 8.5, 0.0, 8.5, true) != nullptr);

    // Gear: a skeleton holds a bow; armour takes its share of a blow (diamond chestplate, 8 defence: 10 becomes 8.4), a fall goes through.
    if (Mob* skel = flock.spawn("skeleton", 4.5, 0.0, 4.5, true); skel != nullptr && itemRegistry().find("diamond_chestplate")) {
        LCHECK(skel->mainHand == "bow");
        const int ik = skel->id;
        skel->armor[1] = "diamond_chestplate";
        flock.hurt(ik, 10.0f, 4.5, 4.5, 0.0f, false);
        LCHECK(std::abs(flock.find(ik)->health - (20.0f - 8.4f)) < 0.01f);
        flock.find(ik)->invulnerable = 0;
        flock.hurt(ik, 5.0f, 4.5, 4.5, 0.0f, false, true);
        LCHECK(std::abs(flock.find(ik)->health - (20.0f - 8.4f - 5.0f)) < 0.01f);
        // Picking up: better armour replaces worse, a weaker weapon is left lying, anything fills an empty hand.
        Mob& k = *flock.find(ik);
        const auto stack = [](const char* name, const char* components = "") {
            ItemStack s(*itemRegistry().find(name), 1);
            s.components = components;
            return s;
        };
        ItemStack swapped;
        LCHECK(flock.offerItem(k, stack("iron_chestplate"), swapped) == false);
        LCHECK(flock.offerItem(k, stack("leather_helmet"), swapped) && swapped.isEmpty() && k.armor[0] == "leather_helmet" && k.keepsGear[0] && k.persistent);
        // An enchanted piece keeps its components (the glint, and the drop), and gives them back when swapped out; they go with that item only.
        LCHECK(flock.offerItem(k, stack("iron_helmet", "[enchantments={protection:1}]"), swapped) && swapped.type().name == "leather_helmet" && swapped.components.empty());
        LCHECK(gearComponentsOf(k, 0) == "[enchantments={protection:1}]" && !flock.offerItem(k, stack("iron_helmet"), swapped));  // (a plain one of the same kind is no better)
        LCHECK(flock.offerItem(k, stack("diamond_helmet"), swapped) && swapped.components == "[enchantments={protection:1}]" && gearComponentsOf(k, 0).empty());
        k.gearComponents[0] = {"diamond_helmet", "[enchantments={protection:2}]"};
        k.armor[0] = "iron_helmet";  // (gear swapped by code that does not know of components)
        LCHECK(gearComponentsOf(k, 0).empty());
        LCHECK(flock.offerItem(k, stack("iron_sword"), swapped) && swapped.type().name == "bow" && !flock.offerItem(k, stack("golden_sword"), swapped));
        ItemStack old = stack("iron_sword");  // (of two alike the less worn is taken, and it keeps its wear)
        old.damage = 40;
        LCHECK(!flock.offerItem(k, old, swapped));
        setGear(k, 4, old);
        LCHECK(flock.offerItem(k, stack("iron_sword"), swapped) && swapped.damage == 40 && gearStack(k, 4).damage == 0);
        LCHECK(flock.offerItem(k, stack("shield"), swapped) && k.offHand == "shield" && k.mainHand == "iron_sword");
        k.mainHand.clear();
        LCHECK(flock.offerItem(k, stack("dirt"), swapped) && k.mainHand == "dirt");
    } else {
        LCHECK(skel != nullptr);  // (no assets)
    }

    // Taming: bones tame a wolf one time in three (it sits); a click makes it stand; the owner's fights become its own; its owner's
    // blow does not anger it.
    if (Mob* wolf = flock.spawn("wolf", 6.5, 0.0, 6.5, true)) {
        const int iw = wolf->id;
        for (int i = 0; i < 60 && !flock.find(iw)->tamed; ++i) LCHECK(flock.interact(iw, "bone") == 1);
        LCHECK(flock.find(iw)->tamed && flock.find(iw)->sitting && flock.find(iw)->health == 40.0f);
        LCHECK(flock.interact(iw, "") == 5 && !flock.find(iw)->sitting);
        flock.ownerFight(999);
        LCHECK(flock.find(iw)->targetMob == 999);
        flock.hurt(iw, 1.0f, 6.5, 6.5, 0.0f, true);
        LCHECK(flock.find(iw)->angry == 0 && flock.find(iw)->target == 0);
        LCHECK(flock.interact(iw, "cooked_beef") == 1 && flock.find(iw)->health == 40.0f);  // (healed)
    } else {
        LCHECK(false);
    }

    // A villager trades only with offers; they are saved; the payment slots find the offer in either order.
    Mob* v = flock.spawn("villager", 2.5, 0.0, 2.5, true);
    LCHECK(v != nullptr);
    if (v == nullptr) return;
    const int iv = v->id;
    LCHECK(flock.interact(iv, "") == 0);
    net::TradeOffer offer;
    offer.costA = ItemStack(static_cast<Item>(1), 20);
    offer.result = ItemStack(static_cast<Item>(2), 1);
    offer.maxUses = 16;
    net::TradeOffer two = offer;
    two.costB = ItemStack(static_cast<Item>(3), 1);
    v->profession = "farmer";
    v->trades = {offer, two};
    LCHECK(flock.interact(iv, "") == 4);
    const ItemStack pay(static_cast<Item>(1), 25), extra(static_cast<Item>(3), 2);
    LCHECK(merchantOfferFor(v->trades, pay, ItemStack(), -1) == 0 && merchantOfferFor(v->trades, ItemStack(), pay, -1) == 0);
    LCHECK(merchantOfferFor(v->trades, pay, extra, 0) == 1 && merchantOfferFor(v->trades, extra, pay, -1) == 1);
    LCHECK(merchantOfferFor(v->trades, ItemStack(static_cast<Item>(1), 19), ItemStack(), -1) == -1);
    Mobs reloaded(sheepHost, 4);
    reloaded.fromNbt(flock.toNbt());
    const auto back = std::find_if(reloaded.mobs().begin(), reloaded.mobs().end(), [](const Mob& m) { return m.profession == "farmer"; });
    LCHECK(back != reloaded.mobs().end() && back->trades.size() == 2 && back->trades[1].costB.count == 1 && back->trades[0].maxUses == 16);
    {  // What a save once lost: a sheep's colour, a creeper's charge, a shulker's wall, a turtle's beach, an offer's enchantments.
        for (const char* kind : {"sheep", "creeper", "shulker", "turtle"}) {
            Mob* m = flock.spawn(kind, 3.5, 65.0, 3.5, true);
            LCHECK(m != nullptr);
            if (m != nullptr) m->color = 11, m->charged = true, m->attach = 4, m->home = std::array<int, 3>{7, 64, -9};
        }
        for (Mob& m : flock.mobs()) {
            if (m.profession == "farmer") m.trades[0].result.components = "[enchantments={\"minecraft:mending\":1}]";
        }
        Mobs again(sheepHost, 4);
        again.fromNbt(flock.toNbt());
        const auto one = [&](std::string_view kind) {
            return std::find_if(again.mobs().begin(), again.mobs().end(), [&](const Mob& m) { return kind == m.species->id && m.color == 11; });
        };
        const auto end = again.mobs().end();
        LCHECK(one("sheep") != end && one("creeper") != end && one("creeper")->charged && one("shulker") != end && one("shulker")->attach == 4);
        LCHECK(one("turtle") != end && one("turtle")->home == (std::array<int, 3>{7, 64, -9}));
        const auto seller = std::find_if(again.mobs().begin(), end, [](const Mob& m) { return m.profession == "farmer"; });
        LCHECK(seller != end && seller->trades[0].result.components.find("mending") != std::string::npos);
    }
    LCHECK(VillagerTrades::xpToLevelUp(1) == 10 && VillagerTrades::xpToLevelUp(4) == 250 && VillagerTrades::xpToLevelUp(5) == 0);
    LCHECK(VillagerTrades::professionOfJobSite("composter") == "farmer" && VillagerTrades::professionOfJobSite("stone").empty());
    // The world's random sequences: one per id and seed, the same again for the same seed, and a saved one goes on where it was.
    {
        RandomSequences sa, sb, sc;
        sa.setWorldSeed(42), sb.setWorldSeed(42), sc.setWorldSeed(43);
        const int seq1 = sa.get("minecraft:trade_set/farmer/level_1").nextInt(1000000), seq2 = sb.get("minecraft:trade_set/farmer/level_1").nextInt(1000000);
        LCHECK(seq1 == seq2 && sc.get("minecraft:trade_set/farmer/level_1").nextInt(1000000) != seq1 && sb.get("minecraft:trade_set/farmer/level_2").nextInt(1000000) != seq1);
        RandomSequences saved;
        saved.fromNbt(sa.toNbt());
        LCHECK(saved.get("minecraft:trade_set/farmer/level_1").nextInt(1000000) == sa.get("minecraft:trade_set/farmer/level_1").nextInt(1000000));
    }
}

// Splash potions (ThrownSplashPotion): harming hurts a pig it breaks on (6, whole) and heals a zombie (undead), one 2 blocks off by half;
// the player is told of the splash.
void testMobSplash() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    std::string told;
    MobsHost host;
    host.splashPlayer = [&](const std::string& potion, double, double, double, bool, bool) { told = potion; };
    Mobs mobs(host, 3);
    const Mob* pig = mobs.spawn("pig", 0.5, 0.0, 0.5, true);
    const Mob* far = mobs.spawn("pig", 2.5, 0.0, 0.5, true);
    Mob* zombie = mobs.spawn("zombie", -1.5, 0.0, 0.5, true);
    LCHECK(pig != nullptr && far != nullptr && zombie != nullptr);
    if (pig == nullptr || far == nullptr || zombie == nullptr) return;
    const int ip = pig->id, ifar = far->id, iz = zombie->id;
    zombie->health = 10.0f;
    mobs.throwPotion("harming", 0.5, 0.5, 0.5, 0.0, 0.0, 0.0, -1);
    MobTick in;
    in.level = &level;
    in.player = {40.5, 0.0, 40.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    mobs.tick(in);
    LCHECK(told == "harming");
    LCHECK(mobs.projectiles().empty());
    LCHECK(mobs.find(ip) != nullptr && std::abs(mobs.find(ip)->health - 4.0f) < 0.01f);    // 10 - 6
    LCHECK(mobs.find(ifar) != nullptr && std::abs(mobs.find(ifar)->health - 7.0f) < 0.15f);  // 10 - 6 * (1 - 2 / 4) (the potion breaks a little above the feet)
    LCHECK(mobs.find(iz) != nullptr && mobs.find(iz)->health > 10.0f);                       // undead: healed

    // A lingering potion leaves a cloud: nothing for 10 ticks, then half of harming (3) on the pig standing in it, and 0.5 off the radius.
    const Mob* lone = mobs.spawn("pig", 20.5, 0.0, 20.5, true);
    LCHECK(lone != nullptr);
    if (lone == nullptr) return;
    const int il = lone->id;
    mobs.throwPotion("harming", 20.5, 0.5, 20.5, 0.0, 0.0, 0.0, -1, true);
    mobs.tick(in);
    LCHECK(mobs.clouds().size() == 1 && std::abs(mobs.find(il)->health - 10.0f) < 0.01f);  // (a lingering potion hurts nothing when it breaks)
    for (int t = 0; t < 10; ++t) mobs.tick(in);
    LCHECK(mobs.find(il) != nullptr && std::abs(mobs.find(il)->health - 7.0f) < 0.01f);
    LCHECK(!mobs.clouds().empty() && mobs.clouds().front().radius < 2.5f);
}

// Phantom: circling 20 blocks up, it sweeps down within a second and bites the player (6 on normal), then climbs back.
void testPhantom() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    float bitten = 0.0f;
    int firstBite = -1;
    MobsHost host;
    host.hurtPlayer = [&](float amount, double, double, float) { bitten += amount; };
    Mobs mobs(host, 5);
    const Mob* p = mobs.spawn("phantom", 0.5, 20.0, 0.5, true);
    LCHECK(p != nullptr);
    if (p == nullptr) return;
    const int id = p->id;
    MobTick in;
    in.level = &level;
    in.player = {6.5, 0.0, 6.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    for (int t = 0; t < 200 && firstBite < 0; ++t) {
        mobs.tick(in);
        if (bitten > 0.0f) firstBite = t;
    }
    LCHECK(firstBite >= 0 && firstBite < 200);
    LCHECK(std::abs(bitten - 6.0f) < 0.01f);
    LCHECK(mobs.find(id) != nullptr && !mobs.find(id)->swooping);
    for (int t = 0; t < 60; ++t) mobs.tick(in);
    LCHECK(mobs.find(id) != nullptr && mobs.find(id)->y > 4.0);  // (back up towards its anchor)
}

// Leads: a cow takes one (a zombie does not); held from 9 blocks it is pulled nearer; past 12 the lead snaps and drops.
void testLeads() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    int dropped = 0;
    MobsHost host;
    host.dropItem = [&](ItemStack, double, double, double) { ++dropped; };
    Mobs mobs(host, 9);
    const Mob* cow = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
    const Mob* zombie = mobs.spawn("zombie", 3.5, 0.0, 0.5, true);
    LCHECK(cow != nullptr && zombie != nullptr);
    if (cow == nullptr || zombie == nullptr) return;
    const int ic = cow->id, iz = zombie->id;
    LCHECK(mobs.interact(iz, "lead") == 0);
    LCHECK(mobs.interact(ic, "lead") == 1 && mobs.find(ic)->leash == 1);
    MobTick in;
    in.level = &level;
    in.player = {9.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    for (int t = 0; t < 20; ++t) mobs.tick(in);
    LCHECK(mobs.find(ic)->x > 1.5);  // (pulled towards the player)
    in.player = {mobs.find(ic)->x + 13.0, 0.0, 0.5};
    mobs.tick(in);
    LCHECK(mobs.find(ic)->leash == 0);
    LCHECK(dropped == 1 || !itemRegistry().find("lead"));  // (the minimal registry of this test may have no lead item)
}

// Riding: a tamed, saddled horse goes where the rider faces; an untamed one (temper 0) throws the rider and gets more temper; a saddled
// pig moves only for a carrot on a stick.
void testRiding() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    int thrown = 0;
    MobsHost host;
    host.throwRider = [&] { ++thrown; };
    Mobs mobs(host, 11);
    Mob* horse = mobs.spawn("horse", 0.5, 0.0, 0.5, true);
    LCHECK(horse != nullptr && horse->rideSpeed >= 0.1125f && horse->rideSpeed <= 0.3375f);
    if (horse == nullptr) return;
    const int ih = horse->id;
    LCHECK(mobs.interact(ih, "saddle") == 0 || !horse->saddled);  // (not tamed: no saddle)
    horse->horseTamed = true;
    horse->rideSpeed = 0.225f;
    LCHECK(mobs.interact(ih, "saddle") == 1 && mobs.find(ih)->saddled);
    LCHECK(mobs.interact(ih, "") == 6);
    MobTick in;
    in.level = &level;
    in.player = {0.5, 1.0, 0.5};
    in.playerEyeY = 2.62;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    in.mount = ih;
    in.mountForward = 1.0f;
    in.playerYaw = 0.0f;  // (south, +z)
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    LCHECK(mobs.find(ih)->z > 5.0 && std::abs(mobs.find(ih)->x - 0.5) < 0.5);

    Mob* wild = mobs.spawn("horse", 20.5, 0.0, 20.5, true);
    LCHECK(wild != nullptr);
    if (wild == nullptr) return;
    const int iw = wild->id;
    in.mount = iw;
    for (int t = 0; t < 400 && thrown == 0; ++t) mobs.tick(in);
    LCHECK(thrown == 1 && !mobs.find(iw)->horseTamed && mobs.find(iw)->temper == 5);

    Mob* pig = mobs.spawn("pig", -20.5, 0.0, -20.5, true);
    LCHECK(pig != nullptr);
    if (pig == nullptr) return;
    const int ip = pig->id;
    LCHECK(mobs.interact(ip, "saddle") == 1 && mobs.interact(ip, "carrot_on_a_stick") == 6);
    in.mount = ip;
    in.mountForward = 0.0f;
    in.playerHolding = "carrot_on_a_stick";
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    LCHECK(mobs.find(ip)->z > -19.0);

    // A boat paddles by its rider's keys in the sim's own tick, and keeps where it was a tick ago (the frames between two ticks draw it from there).
    Mob* boat = mobs.spawn("oak_boat", 40.5, 1.0, 40.5, true);
    LCHECK(boat != nullptr);
    if (boat == nullptr) return;
    const int ib = boat->id;
    in.mount = ib;
    in.mountForward = 1.0f;
    for (int t = 0; t < 20; ++t) mobs.tick(in);
    const Mob* b = mobs.find(ib);
    LCHECK(std::hypot(b->x - 40.5, b->z - 40.5) > 0.05 && std::hypot(b->x - b->xo, b->z - b->zo) > 0.0);
}

// The player's arrows: one at 3 blocks a tick through a pig hurts it (ceil(speed x 2) = 6) and is gone; one into the ground can be picked up.
void testArrows() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    {  // a jockey: the skeleton sits on its spider wherever it goes, and is still up there after a save; loading rolls no new ones
        Mobs mobs(MobsHost{}, 8);
        Mob* spider = mobs.spawn("spider", 0.5, 0.0, 0.5, true);
        Mob* skeleton = mobs.spawn("skeleton", 0.5, 0.0, 0.5, true);
        skeleton->vehicle = spider->id;
        spider->passenger = skeleton->id;
        const int sid = spider->id, kid = skeleton->id;
        Level flat = flatWorld(*blockRegistry().find("stone"));
        MobTick in;
        in.level = &flat;
        in.player = {30.5, 0.0, 30.5};
        in.playerEyeY = 1.62;
        in.spawnMobs = in.spawnMonsters = false;
        in.daylightBurns = false;
        mobs.find(sid)->vx = 0.3;
        for (int t = 0; t < 5; ++t) mobs.tick(in);
        const Mob* s = mobs.find(sid);
        const Mob* k = mobs.find(kid);
        LCHECK(s != nullptr && k != nullptr && s->x > 0.6 && std::abs(k->x - s->x) < 1e-9 && std::abs(k->y - (s->y + 0.065)) < 1e-9);
        Mobs reloaded(MobsHost{}, 9);
        reloaded.fromNbt(mobs.toNbt());
        int riders = 0;
        for (const Mob& m : reloaded.mobs()) riders += m.vehicle != 0;
        LCHECK(reloaded.mobs().size() == mobs.mobs().size() && riders == 1);
        NbtTag many = NbtTag::compound();
        std::vector<NbtTag> list;
        for (int i = 0; i < 200; ++i) {
            NbtTag t = NbtTag::compound();
            t.put("id", NbtTag::ofString("spider")).put("x", NbtTag::ofInteger(NbtTag::Type::Int, i)).put("y", NbtTag::ofInteger(NbtTag::Type::Int, 0)).put("z", NbtTag::ofInteger(NbtTag::Type::Int, 0));
            list.push_back(std::move(t));
        }
        many.put("mobs", NbtTag::ofList(std::move(list)));
        Mobs loadedMany(MobsHost{}, 10);
        loadedMany.fromNbt(many);
        LCHECK(loadedMany.mobs().size() == 200);
    }
    {  // a structure's entity is put there once, and that is remembered through a save (a village made again brings no more villagers)
        Mobs once(MobsHost{}, 3);
        LCHECK(once.placeOnce(4, 70, -9) && !once.placeOnce(4, 70, -9) && once.placeOnce(5, 70, -9));
        Mobs reloaded(MobsHost{}, 4);
        reloaded.fromNbt(once.toNbt());
        LCHECK(!reloaded.placeOnce(4, 70, -9) && !reloaded.placeOnce(5, 70, -9) && reloaded.placeOnce(6, 70, -9));
    }
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    Mobs mobs(MobsHost{}, 13);
    const Mob* pig = mobs.spawn("pig", 0.5, 0.0, 6.5, true);
    LCHECK(pig != nullptr);
    if (pig == nullptr) return;
    const int ip = pig->id;
    mobs.shoot(Projectile::Kind::Arrow, 0.5, 0.5, 0.5, 0.0, 0.0, 3.0, 2.0f, -1);
    mobs.lastShot().pickup = true;
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    for (int t = 0; t < 4; ++t) mobs.tick(in);
    LCHECK(mobs.find(ip) != nullptr && std::abs(mobs.find(ip)->health - 4.0f) < 0.01f);
    LCHECK(mobs.projectiles().empty());
    mobs.shoot(Projectile::Kind::Arrow, 0.5, 1.0, -0.5, 0.0, -0.5, 0.0, 2.0f, -1);  // (straight down into the floor beside the player)
    mobs.lastShot().pickup = true;
    for (int t = 0; t < 20; ++t) mobs.tick(in);
    LCHECK(mobs.projectiles().size() == 1 && mobs.projectiles().front().stuck > 0);
    // (0.05 above the floor's face; no room: it stays; its block gone: it drops to the next one down and sticks again)
    LCHECK(std::abs(mobs.projectiles().front().y - 0.05) < 1.0e-6);
    LCHECK(mobs.pickUpArrows(0.5, 0.0, 0.5, false, [](ItemStack) { return false; }) == 0 && mobs.projectiles().size() == 1);
    level.setBlock(0, -1, -1, Block::Air);
    for (int t = 0; t < 3; ++t) mobs.tick(in);
    LCHECK(mobs.projectiles().size() == 1 && mobs.projectiles().front().stuck == 0 && mobs.projectiles().front().y < 0.0);
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    LCHECK(mobs.projectiles().size() <= 1);
    mobs.shoot(Projectile::Kind::Arrow, 0.5, 1.0, 1.5, 0.0, -0.5, 0.0, 2.0f, -1);
    mobs.lastShot().creativeOnly = true;  // (shot in creative: a survival player leaves it, a creative one clears it)
    for (int t = 0; t < 20; ++t) mobs.tick(in);
    int given = 0;
    const auto take = [&given](ItemStack) { return ++given, true; };
    (void)mobs.pickUpArrows(0.5, -1.0, -0.5, false, take);
    LCHECK(mobs.projectiles().size() == 1 && mobs.pickUpArrows(0.5, 0.0, 1.5, false, take) == 0);
    LCHECK(mobs.pickUpArrows(0.5, 0.0, 1.5, true, take) == 1 && mobs.projectiles().empty());
    // A thrown trident: 8 to the pig and it bounces off (still there), falls and sticks; it is not an arrow to pick up, but comes back as itself.
    const ItemStack trident(static_cast<Item>(7), 1);
    if (Mob* first = mobs.find(ip)) first->x = 40.0;  // (the first pig runs in a panic after its arrow: out of the trident's way)
    Mob* pig2 = mobs.spawn("pig", 0.5, 0.0, 6.5, true);
    LCHECK(pig2 != nullptr);
    if (pig2 == nullptr) return;
    pig2->health = 10.0f;
    const int ip2 = pig2->id;
    mobs.shoot(Projectile::Kind::Arrow, 0.5, 0.5, 0.5, 0.0, 0.0, 2.5, 8.0f, -1);
    mobs.lastShot().item = trident;
    mobs.lastShot().pickup = true;
    for (int t = 0; t < 30; ++t) mobs.tick(in);
    LCHECK(mobs.find(ip2) != nullptr && std::abs(mobs.find(ip2)->health - 2.0f) < 0.01f);
    LCHECK(mobs.projectiles().size() == 1 && mobs.projectiles().front().stuck > 0 && mobs.projectiles().front().dealtDamage);
    LCHECK(mobs.pickUpArrows(0.5, 0.0, 6.0, false, take) == 0);
    const std::vector<ItemStack> back = mobs.pickUpTridents(0.5, 0.0, 6.0);
    LCHECK(back.size() == 1 && back[0].item == trident.item && mobs.projectiles().empty());
    // Loyalty: once in the ground it flies back to the player by itself.
    mobs.shoot(Projectile::Kind::Arrow, 0.5, 0.5, 2.5, 0.0, -1.0, 0.5, 8.0f, -1);
    mobs.lastShot().item = trident;
    mobs.lastShot().pickup = true;
    mobs.lastShot().loyalty = 3;
    for (int t = 0; t < 60 && mobs.projectiles().size() == 1 && !mobs.projectiles().front().returning; ++t) mobs.tick(in);
    LCHECK(mobs.projectiles().size() == 1 && mobs.projectiles().front().returning);
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    LCHECK(mobs.pickUpTridents(0.5, 0.0, 0.5).size() == 1);
}

// The creaking: it walks at a player who looks away, stands still while looked at, cannot be hurt while its heart stands, and crumbles when
// the heart goes.
void testCreaking() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    bool heart = true;
    MobsHost host;
    host.heartAt = [&](int, int, int) { return heart; };
    int resinCalls = 0;
    host.creakingHurt = [&](int x, int, int z) { resinCalls += x == 0 && z == 10; };
    Mobs mobs(host, 21);
    Mob* c = mobs.spawn("creaking", 0.5, 0.0, 8.5, true);
    LCHECK(c != nullptr);
    if (c == nullptr) return;
    const int id = c->id;
    c->anchored = true;
    c->anchorX = 0.0;
    c->anchorY = 0.0;
    c->anchorZ = 10.0;
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.night = true;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    in.playerLook = {0.0, 0.0, 1.0};  // (at it)
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    LCHECK(mobs.find(id) != nullptr && std::abs(mobs.find(id)->z - 8.5) < 0.05);
    in.playerLook = {0.0, 0.0, -1.0};  // (away)
    for (int t = 0; t < 40; ++t) mobs.tick(in);
    LCHECK(mobs.find(id) != nullptr && mobs.find(id)->z < 7.5);
    LCHECK(!mobs.hurt(id, 5.0f, 0.5, 0.5, 0.0f, true));
    LCHECK(resinCalls == 1);  // (a hit it shrugs off grows resin round its heart)
    heart = false;
    mobs.tick(in);
    LCHECK(mobs.find(id) == nullptr || mobs.find(id)->dead());
}

// The dragon's model has its wings under the body and its jaw under the head, so the renderer looks those parts up deep.
void testEntityPartFindDeep() {
    EntityPart root;
    root.name = "root";
    root.children.resize(2);
    EntityPart& body = root.children[0];
    EntityPart& head = root.children[1];
    body.name = "body";
    head.name = "head";
    body.children.resize(1);
    EntityPart& wing = body.children[0];
    wing.name = "left_wing";
    wing.children.resize(1);
    wing.children[0].name = "left_wing_tip";
    head.children.resize(1);
    head.children[0].name = "jaw";

    LCHECK(root.find("left_wing") == nullptr);       // not among the root's direct children
    LCHECK(root.find("head") == &head);              // the head is
    LCHECK(root.findDeep("left_wing") == &wing);
    LCHECK(root.findDeep("left_wing_tip") == &wing.children[0]);  // a grandchild
    LCHECK(root.findDeep("jaw") == &head.children[0]);
    LCHECK(root.findDeep("body") == &body);
    LCHECK(root.findDeep("no_such_part") == nullptr);
}

// The dragon's neck and tail bending after the flight curve (EnderDragonModel.setupAnim): straight and level it stays straight, a
// turning history bends it, and the chain carries each part to the next.
void testDragonBodyChain() {
    auto part = [](const std::string& name) {
        EntityPart p;
        p.name = name;
        return p;
    };
    EntityPart model;
    model.name = "root";
    for (int i = 0; i < 5; ++i) model.children.push_back(part("neck" + std::to_string(i)));
    model.children.push_back(part("head"));
    model.children.push_back(part("body"));
    for (int i = 0; i < 12; ++i) model.children.push_back(part("tail" + std::to_string(i)));
    const float pi = 3.14159265358979f;

    std::array<std::array<float, 2>, 32> hist{};  // straight, climbing half a block a tick
    for (int t = 0; t < 32; ++t) hist[t] = {static_cast<float>(t) * 0.5f, 90.0f};
    dragonBodyChain(model, hist.data(), 31, 0.0f, 0.0f, 0, 40.0);
    LCHECK(model.children[0].rotation[1] == 0.0f);   // no turn in the history
    LCHECK(model.children[5].rotation[1] == 0.0f);
    LCHECK(std::abs(model.children[7].rotation[1] - pi) < 0.001f);  // the tail's rest turn
    LCHECK(model.children[4].offset != model.children[0].offset);  // the chain carries each part to the next
    LCHECK(model.children[18].offset != model.children[7].offset);
    const float neckY = model.children[0].offset[1], headY = model.children[5].offset[1];
    LCHECK(headY > neckY);  // the neck curves up to the head (the history climbs)

    for (auto& h : hist) h[0] = 64.0f;  // level flight: the neck's first part only bobs with the wingbeat
    dragonBodyChain(model, hist.data(), 31, 0.0f, 0.0f, 0, 40.0);
    LCHECK(std::abs(model.children[0].rotation[0] - 0.15f) < 0.001f);

    for (auto& h : hist) h[1] = 90.0f - static_cast<float>(31 - (int)(&h - hist.data())) * 1.0f;  // turning: one degree a tick
    dragonBodyChain(model, hist.data(), 31, 0.0f, 0.0f, 0, 40.0);
    LCHECK(model.children[0].rotation[1] != 0.0f);
    LCHECK(std::abs(model.children[7].rotation[1] - pi) > 0.001f);
}

// The dying dragon (EnderDragon.tickDeath): the roar at the start, it rises 0.1 a tick for 200 ticks, experience as it goes, two booms
// near the end, then it is gone.
void testDragonDeath() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    MobsHost host;
    host.surfaceY = [](int, int) { return 0; };
    int roars = 0, orbs = 0, blasts = 0;
    host.sound = [&](const std::string& event, double, double, double, float, float, bool) {
        if (event == "entity.ender_dragon.death") ++roars;
    };
    host.dropExperience = [&](int points, double, double, double) { orbs += points; };
    host.particle = [&](const char*, double, double, double) { ++blasts; };
    Mobs mobs(host, 7);
    Mob* d = mobs.spawn("ender_dragon", 0.5, 60.0, 0.5, true);
    LCHECK(d != nullptr);
    if (d == nullptr) return;
    const int id = d->id;
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 12.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dimension = 2;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    d->health = 0.0f;
    double top = d->y;
    int early = -1;
    for (int t = 0; t < 205; ++t) {
        mobs.tick(in);
        if (t == 149) early = orbs;
        const Mob* m = mobs.find(id);
        if (m == nullptr) break;
        top = std::max(top, m->y);
    }
    LCHECK(roars == 1);
    LCHECK(early == 0);  // (no experience before the last fifty ticks)
    LCHECK(orbs == 12000);
    LCHECK(blasts == 21);  // (a cloud a tick from 180 to 200)
    LCHECK(mobs.find(id) == nullptr);           // gone at the 200th tick
    LCHECK(top - 60.0 > 19.0 && top - 60.0 < 21.0);  // it rose, 0.1 a tick
}

// A killing blow in the air: it flies to the portal with its last health and dies there; and with nobody it may attack (Creative) it still
// lands, from its round, and takes off again.
void testDragonLastFlight() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    if (!stone) return;
    Level level = flatWorld(*stone);
    MobsHost host;
    host.surfaceY = [](int, int) { return 0; };
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 12.5};
    in.playerEyeY = 1.62;
    in.difficulty = 2;
    in.dimension = 2;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    {
        int orbs = 0;
        host.dropExperience = [&](int points, double, double, double) { orbs += points; };
        Mobs mobs(host, 7);
        Mob* d = mobs.spawn("ender_dragon", 48.0, 80.0, 0.5, true);
        const int id = d->id;
        LCHECK(mobs.hurt(id, 1000.0f, 0.0, 0.0, 0.0f, true));
        LCHECK(!mobs.find(id)->dead() && orbs == 0);
        LCHECK(!mobs.hurt(id, 1000.0f, 0.0, 0.0, 0.0f, true));  // (nothing hurts it now)
        for (int t = 0; t < 600 && !mobs.find(id)->dead(); ++t) mobs.tick(in);
        const Mob* m = mobs.find(id);
        LCHECK(m != nullptr && m->dead());
        LCHECK(m != nullptr && std::hypot(m->x - 0.5, m->z - 0.5) < 11.0 && m->y < 15.0);
        for (int t = 0; t < 205; ++t) mobs.tick(in);
        LCHECK(mobs.find(id) == nullptr && orbs == 12000);
    }
    for (const std::uint64_t seed : {3u, 23u, 77u}) {
        Mobs mobs(host, seed);
        const int id = mobs.spawn("ender_dragon", 0.5, 96.0, 0.5, true)->id;
        int landings = 0, before = 0;
        for (int t = 0; t < 6000; ++t) {
            mobs.tick(in);
            const int now = mobs.find(id)->burst;
            landings += now == 4 && before != 4 ? 1 : 0;
            before = now;
        }
        LCHECK(landings >= 3);
    }
}

// The dragon's 24 points and the ways between them, and that it goes round by them while its crystals stand.
void testDragonPoints() {
    const auto nodes = dragonNodes([](int, int) { return 60; });
    LCHECK(std::abs(std::hypot(nodes[3][0], nodes[3][2]) - 60.0) < 1.5 && std::abs(std::hypot(nodes[15][0], nodes[15][2]) - 40.0) < 1.5 && std::abs(std::hypot(nodes[22][0], nodes[22][2]) - 20.0) < 1.5);
    LCHECK(nodes[0][1] == 73.0 && nodes[12][1] == 75.0);
    LCHECK(dragonPath(nodes, 0, 1, 0) == std::vector<int>{1} && dragonPath(nodes, 4, 4, 0).empty());
    LCHECK(dragonPath(nodes, 0, 3, 0).back() == 3);
    const std::vector<int> inner = dragonPath(nodes, 12, 6, 12);  // (no crystals: the outer ring is not to be had)
    LCHECK(!inner.empty() && std::all_of(inner.begin(), inner.end(), [](int n) { return n >= 12; }));

    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    if (!stone) return;
    Level level = flatWorld(*stone);
    MobsHost host;
    host.surfaceY = [](int, int) { return 0; };
    Mobs mobs(host, 5);
    const int id = mobs.spawn("ender_dragon", 0.5, 96.0, 0.5, true)->id;
    for (int i = 0; i < 8; ++i) (void)mobs.spawn("end_crystal", 0.5 + i, 200.0, 0.5, true);
    MobTick in;
    in.level = &level;
    in.dimension = 2;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    std::vector<bool> been(12);
    double farthest = 0.0;
    for (int t = 0; t < 6000; ++t) {
        mobs.tick(in);
        const Mob* m = mobs.find(id);
        farthest = std::max(farthest, std::hypot(m->x, m->z));
        for (std::size_t i = 0; i < 12; ++i) been[i] = been[i] || std::hypot(m->x - nodes[i][0], m->z - nodes[i][2]) < 14.0;
    }
    LCHECK(std::count(been.begin(), been.end(), true) >= 8 && farthest < 110.0);
}

// The dragon's strafe: it comes round by its points, and spits one fireball once it has had the player before it. Its head bites, and what it
// flies into breaks but for the blocks it leaves be.
void testDragonStrafe() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone"), bedrock = blockRegistry().find("bedrock");
    if (!stone || !bedrock) return;
    Level level = flatWorld(*stone);
    MobsHost host;
    host.surfaceY = [](int, int) { return 0; };
    float bitten = 0.0f;
    host.hurtPlayer = [&](float amount, double, double, float) { bitten = std::max(bitten, amount); };
    int broken = 0;
    host.setBlock = [&](int x, int y, int z, Block b) { level.setBlock(x, y, z, b), ++broken; };
    host.blockInTag = [&](const char* tag, Block b) { return std::string_view(tag) == "dragon_immune" && b == *bedrock; };
    MobTick in;
    in.level = &level;
    in.player = {30.5, 0.0, 12.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dimension = 2;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    int spat = 0;
    for (const std::uint64_t seed : {5u, 19u, 41u}) {
        Mobs mobs(host, seed);
        Mob* d = mobs.spawn("ender_dragon", -40.0, 78.0, 0.5, true);
        const int id = d->id;
        d->burst = 2;
        bool shot = false;
        for (int t = 0; t < 1200 && !shot; ++t) {
            mobs.tick(in);
            shot = std::any_of(mobs.projectiles().begin(), mobs.projectiles().end(), [](const Projectile& p) { return p.kind == Projectile::Kind::DragonFireball; });
            if (shot) LCHECK(mobs.find(id)->burst != 2);  // (round again)
        }
        spat += shot ? 1 : 0;
    }
    LCHECK(spat == 3);
    Mobs mobs(host, 7);
    Mob* d = mobs.spawn("ender_dragon", 0.5, 4.0, 0.5, true);
    d->yaw = 0.0f;
    const Aabb head = dragonPartBox(*d, 0), wing = dragonPartBox(*d, 3);
    LCHECK(std::abs(head.minZ - 6.5) < 1.0e-6 && std::abs(head.minX) < 1.0e-6 && std::abs(std::abs(wing.minX + 1.5) - 4.5) < 1.0e-6);
    d->burst = 1;
    in.player = {0.5, 4.0, 7.0};
    level.setBlock(0, 5, 2, *stone);
    level.setBlock(1, 5, 2, *bedrock);
    in.mobGriefing = true;
    bitten = 0.0f, broken = 0;
    mobs.tick(in);
    LCHECK(bitten == 10.0f && broken >= 1 && blockRegistry().isAir(level.block(0, 5, 2)) && level.block(1, 5, 2) == *bedrock);
}

// The dragon's landing: from the approach it sits on the portal, breathes clouds of dragon's breath at the player, and takes off.
void testDragonPerch() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    MobsHost host;
    host.surfaceY = [](int, int) { return 0; };
    Mobs mobs(host, 23);
    Mob* d = mobs.spawn("ender_dragon", 0.5, 4.0, 8.5, true);
    LCHECK(d != nullptr);
    if (d == nullptr) return;
    const int id = d->id;
    d->burst = 3;
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, 12.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dimension = 2;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    bool perched = false, breathed = false, left = false;
    for (int t = 0; t < 1700; ++t) {
        mobs.tick(in);
        const Mob* m = mobs.find(id);
        if (m == nullptr) break;
        perched = perched || m->burst == 4;
        breathed = breathed || !mobs.clouds().empty();
        left = left || (perched && m->burst == 5);
    }
    LCHECK(perched && breathed);
    LCHECK(left);  // (taken off again)
}

// The allay: given an item it fetches the ones of that kind lying near and drops them at the player; an empty hand takes the item back.
void testAllay() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    bool lying = true;
    int delivered = 0;
    MobsHost host;
    host.findItem = [&](const std::string& item, double, double, double, double) -> std::optional<std::array<double, 4>> {
        if (!lying || item != "stick") return std::nullopt;
        return std::array<double, 4>{6.5, 0.2, 0.5, 7.0};
    };
    host.takeItem = [&](int id) {
        lying = false;
        return id == 7 ? 3 : 0;
    };
    host.dropItem = [&](ItemStack s, double, double, double) { delivered += s.count; };
    Mobs mobs(host, 31);
    Mob* a = mobs.spawn("allay", 0.5, 1.5, 0.5, true);
    LCHECK(a != nullptr);
    if (a == nullptr) return;
    const int id = a->id;
    LCHECK(mobs.interact(id, "stick") == 1 && mobs.find(id)->mainHand == "stick");
    MobTick in;
    in.level = &level;
    in.player = {0.5, 0.0, -1.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.spawnMobs = in.spawnMonsters = false;
    for (int t = 0; t < 400 && (lying || mobs.find(id)->temper > 0); ++t) mobs.tick(in);
    LCHECK(!lying && (delivered == 3 || !itemRegistry().find("stick")));
    LCHECK(mobs.interact(id, "") == 5 && mobs.find(id)->mainHand.empty());
}

// Golems: an iron golem goes for a zombie and hits it hard (7.5 to 21.5), and the zombie turns on it (HurtByTargetGoal); a snow golem
// throws snowballs at a zombie within 10 and leaves snow under its corners; a zombie that hits a villager with two more about calls an
// iron golem; an iron ingot mends a hurt iron golem.
void testGolems() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = flatWorld(*stone);
    const auto makeTick = [&] {
        MobTick in;
        in.level = &level;
        in.player = {40.5, 0.0, 40.5};
        in.playerEyeY = 1.62;
        in.playerTargetable = false;
        in.difficulty = 2;
        in.dayTime = 18000;
        in.daylightBurns = false;
        in.spawnMobs = in.spawnMonsters = false;
        in.mobGriefing = true;
        return in;
    };
    {
        MobsHost host;
        Mobs mobs(host, 41);
        const int golem = mobs.spawn("iron_golem", 0.5, 0.0, 0.5, true)->id;
        const int zombie = mobs.spawn("zombie", 5.5, 0.0, 0.5, true)->id;
        const MobTick in = makeTick();
        bool hitBack = false;
        for (int t = 0; t < 200 && mobs.find(zombie) != nullptr && !mobs.find(zombie)->dead(); ++t) {
            mobs.tick(in);
            if (const Mob* z = mobs.find(zombie); z != nullptr && z->targetMob == golem) hitBack = true;
        }
        LCHECK(mobs.find(zombie) == nullptr || mobs.find(zombie)->dead());  // (20 health: two or three blows)
        LCHECK(hitBack);
        LCHECK(mobs.find(golem) != nullptr && !mobs.find(golem)->dead());
        Mob* g = mobs.find(golem);
        g->health = 50.0f;
        LCHECK(mobs.interact(golem, "iron_ingot") == 1 && std::abs(mobs.find(golem)->health - 75.0f) < 0.01f);
        LCHECK(mobs.interact(golem, "stick") != 1);
    }
    {
        int snow = 0;
        MobsHost host;
        host.placeSnow = [&](int, int, int) { ++snow; };
        Mobs mobs(host, 42);
        mobs.spawn("snow_golem", 0.5, 0.0, 0.5, true);
        mobs.spawn("zombie", 6.5, 0.0, 0.5, true);
        const MobTick in = makeTick();
        bool threw = false;
        for (int t = 0; t < 100 && !threw; ++t) {
            mobs.tick(in);
            for (const Projectile& p : mobs.projectiles()) threw = threw || p.kind == Projectile::Kind::Snowball;
        }
        LCHECK(threw);
        LCHECK(snow > 0);
    }
    {
        MobsHost host;
        Mobs mobs(host, 43);
        mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        mobs.spawn("villager", 2.5, 0.0, 0.5, true);
        mobs.spawn("villager", 2.5, 0.0, 3.5, true);
        mobs.spawn("villager", 2.5, 0.0, -2.5, true);
        const MobTick in = makeTick();
        int golems = 0;
        for (int t = 0; t < 300 && golems == 0; ++t) {
            mobs.tick(in);
            for (const Mob& m : mobs.mobs()) golems += std::string_view(m.species->id) == "iron_golem" ? 1 : 0;
        }
        LCHECK(golems == 1);
    }
}
