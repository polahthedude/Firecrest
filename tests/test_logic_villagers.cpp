// Villager life (world/mob.cpp MobBrain::villager, world/villager_trades.cpp): gossip and the prices it makes, the schedule, beds,
// breeding, a zombie villager keeping its data and its cure.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/villager_trades.hpp"
#include "test_logic.hpp"

#include <memory>
#include <string>
#include <string_view>

namespace {

using namespace falcon;

Level floorLevel(Block stone) {
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(stone);
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

int villagers(Mobs& mobs, bool babies) {
    int n = 0;
    for (const Mob& m : mobs.mobs()) n += !m.dead() && std::string_view(m.species->id) == "villager" && (m.growth < 0) == babies ? 1 : 0;
    return n;
}

}  // namespace

void testVillagerLife() {
    {  // gossip: adding, the most, forgetting, the reputation, a day's decay, passing it on
        std::array<int, 5> g{};
        gossipAdd(g, kGossipMinorNegative, 25);
        LCHECK(g[kGossipMinorNegative] == 25 && gossipReputation(g) == -25);
        for (int i = 0; i < 10; ++i) gossipAdd(g, kGossipMinorNegative, 25);
        LCHECK(g[kGossipMinorNegative] == 200);
        gossipAdd(g, kGossipTrading, 1);
        LCHECK(g[kGossipTrading] == 0);  // (below 2: forgotten)
        gossipAdd(g, kGossipMajorPositive, 20);
        gossipAdd(g, kGossipMinorPositive, 25);
        LCHECK(gossipReputation(g) == -200 + 100 + 25);
        gossipDecay(g);
        LCHECK(g[kGossipMinorNegative] == 180 && g[kGossipMajorPositive] == 20 && g[kGossipMinorPositive] == 24);
        std::array<int, 5> heard{};
        int calls = 0;
        gossipTransfer(heard, g, [&](int n) { return (calls++ * 37) % n; });
        LCHECK(calls == 10);
        LCHECK(heard[kGossipMinorNegative] == 160);  // (180 less 20 in the passing)
        LCHECK(heard[kGossipMajorPositive] == 0);    // (20 less 20: nothing left)
    }
    {  // the schedule
        LCHECK(villagerActivity(5, false) == VillagerActivity::Rest);
        LCHECK(villagerActivity(1000, false) == VillagerActivity::Idle);
        LCHECK(villagerActivity(2000, false) == VillagerActivity::Work);
        LCHECK(villagerActivity(9500, false) == VillagerActivity::Meet);
        LCHECK(villagerActivity(11500, false) == VillagerActivity::Idle);
        LCHECK(villagerActivity(18000, false) == VillagerActivity::Rest);
        LCHECK(villagerActivity(24000 + 4000, true) == VillagerActivity::Play);
        LCHECK(villagerActivity(7000, true) == VillagerActivity::Idle);
    }
    {  // prices: the cured villager's discount, demand, the hero of the village
        net::TradeOffer o;
        o.priceMultiplier = 0.05f;
        std::vector<net::TradeOffer> offers{o};
        villagerSpecialPrices(offers, 125, -1);
        LCHECK(offers[0].specialPriceDiff == -6);
        villagerSpecialPrices(offers, -100, -1);
        LCHECK(offers[0].specialPriceDiff == 5);
        net::TradeOffer r;
        r.uses = 12;
        r.maxUses = 12;
        restockOffer(r);
        LCHECK(r.demand == 12 && r.uses == 0 && !r.outOfStock);
    }
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = floorLevel(*stone);
    MobTick in;
    in.level = &level;
    in.player = {40.5, 0.0, 40.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 3;
    in.daylightBurns = false;
    in.spawnMobs = in.spawnMonsters = false;
    {  // a bed at night: it walks there and lies down, the bed taken; by day it wakes
        int occupied = 0;
        MobsHost host;
        host.setBedOccupied = [&](int, int, int, bool on) {
            occupied += on ? 1 : -1;
            return true;
        };
        Mobs mobs(host, 61);
        Mob* v = mobs.spawn("villager", 0.5, 0.0, 0.5, true);
        const int id = v->id;
        v->home = std::array<int, 3>{6, 0, 0};
        in.dayTime = 13000;
        for (int t = 0; t < 400 && !mobs.find(id)->sleeping; ++t) mobs.tick(in);
        LCHECK(mobs.find(id)->sleeping && occupied == 1);
        LCHECK(std::abs(mobs.find(id)->x - 6.5) < 0.01);
        in.dayTime = 23999;
        for (int t = 0; t < 20; ++t) mobs.tick(in);
        LCHECK(mobs.find(id)->sleeping);
        in.dayTime = 13000;  // a player's click on its bed turns it out; it lies down again five seconds later, but not while the player sleeps there
        LCHECK(!mobs.wakeVillagerIn({5, 0, 0}) && mobs.find(id)->sleeping);
        LCHECK(mobs.wakeVillagerIn({6, 0, 0}) && !mobs.find(id)->sleeping && occupied == 0);
        LCHECK(!mobs.wakeVillagerIn({6, 0, 0}));
        for (int t = 0; t < 95; ++t) mobs.tick(in);
        LCHECK(!mobs.find(id)->sleeping);
        in.playerSleeping = true, in.bedHead = {6, 0, 0};
        for (int t = 0; t < 40; ++t) mobs.tick(in);
        LCHECK(!mobs.find(id)->sleeping);
        in.playerSleeping = false;
        for (int t = 0; t < 40 && !mobs.find(id)->sleeping; ++t) mobs.tick(in);
        LCHECK(mobs.find(id)->sleeping && occupied == 1);
        in.dayTime = 1000;
        mobs.tick(in);
        LCHECK(!mobs.find(id)->sleeping && occupied == 0);
    }
    in.dayTime = 1000;
    {  // hitting one: it dislikes the player; killing one: those within 16 saw it; a golem turns on a player thought -100 of
        MobsHost host;
        Mobs mobs(host, 62);
        const int a = mobs.spawn("villager", 0.5, 0.0, 0.5, true)->id;
        const int b = mobs.spawn("villager", 4.5, 0.0, 0.5, true)->id;
        const int far = mobs.spawn("villager", 30.5, 0.0, 0.5, true)->id;
        LCHECK(mobs.hurt(a, 1.0f, 0.0, 0.0, 0.0f, true));
        LCHECK(mobs.find(a)->gossip[kGossipMinorNegative] == 25);
        mobs.find(a)->invulnerable = 0;
        LCHECK(mobs.hurt(a, 50.0f, 0.0, 0.0, 0.0f, true));
        LCHECK(mobs.find(b)->gossip[kGossipMajorNegative] == 25 && gossipReputation(mobs.find(b)->gossip) == -125);
        LCHECK(mobs.find(far)->gossip[kGossipMajorNegative] == 0);
        Mob* golem = mobs.spawn("iron_golem", 6.5, 0.0, 0.5, true);
        const int g = golem->id;
        MobTick near = in;
        near.player = {8.5, 0.0, 0.5};
        for (int t = 0; t < 100 && mobs.find(g)->angry <= 0; ++t) mobs.tick(near);
        LCHECK(mobs.find(g)->angry > 0);
    }
    {  // breeding: two with food side by side make a baby when a bed is free; it gets the bed
        MobsHost host;
        host.freeBed = [](int, int, int) { return std::optional<std::array<int, 3>>(std::array<int, 3>{3, 0, 3}); };
        Mobs mobs(host, 63);
        Mob* a = mobs.spawn("villager", 0.5, 0.0, 0.5, true);
        a->food[0] = 3;
        Mob* b = mobs.spawn("villager", 1.5, 0.0, 0.5, true);
        b->food[0] = 4;
        const int ida = a->id, idb = b->id;
        for (int t = 0; t < 1500 && villagers(mobs, true) == 0; ++t) mobs.tick(in);
        LCHECK(villagers(mobs, true) == 1);
        for (const Mob& m : mobs.mobs()) {
            if (m.growth < 0) LCHECK(m.home.has_value() && (*m.home)[0] == 3);
        }
        LCHECK(mobs.find(ida)->growth > 0 && mobs.find(idb)->growth > 0);
        LCHECK(villagerFoodPoints(*mobs.find(ida)) + villagerFoodPoints(*mobs.find(idb)) == 28 - 24);
    }
    {  // a zombie's kill becomes a zombie villager with the villager's job and gossip; a golden apple with weakness cures it
        MobsHost host;
        Mobs mobs(host, 64);
        Mob* v = mobs.spawn("villager", 0.5, 0.0, 0.5, true);
        v->profession = "farmer";
        v->variant = "desert";
        v->villagerLevel = 3;
        v->trades.resize(2);
        v->health = 1.0f;
        gossipAdd(v->gossip, kGossipTrading, 10);
        mobs.spawn("zombie", 1.5, 0.0, 0.5, true);
        MobTick away = in;
        away.playerTargetable = false;
        const Mob* z = nullptr;
        for (int t = 0; t < 200 && z == nullptr; ++t) {
            mobs.tick(away);
            for (const Mob& m : mobs.mobs()) {
                if (std::string_view(m.species->id) == "zombie_villager") z = &m;
            }
        }
        LCHECK(z != nullptr);
        if (z == nullptr) return;
        LCHECK(z->profession == "farmer" && z->variant == "desert" && z->villagerLevel == 3 && z->trades.size() == 2 && z->gossip[kGossipTrading] == 10);
        const int zid = z->id;
        LCHECK(mobs.interact(zid, "golden_apple") == 0);  // (no weakness: nothing)
        mobs.find(zid)->weakness = 100;
        LCHECK(mobs.interact(zid, "golden_apple") == 1);
        LCHECK(mobs.find(zid)->conversion >= 3600 && mobs.find(zid)->conversion <= 6000);
        mobs.remove([](const Mob& m) { return std::string_view(m.species->id) == "zombie"; });
        mobs.find(zid)->conversion = 3;
        for (int t = 0; t < 3; ++t) mobs.tick(away);
        const Mob* c = mobs.find(zid);
        LCHECK(c != nullptr && std::string_view(c->species->id) == "villager" && c->profession == "farmer" && c->trades.size() == 2);
        LCHECK(c != nullptr && c->gossip[kGossipMajorPositive] == 20 && c->gossip[kGossipMinorPositive] == 25);
    }
}
