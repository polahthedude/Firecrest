// Golem details and the evoker's mob targets (world/mob.cpp): shears take a snow golem's pumpkin, a snow golem burns where it is too
// warm, an evoker casts at a villager when it has no player to cast at.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/vibrations.hpp"
#include "test_logic.hpp"

#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

using namespace falcon;

Level stoneFloor(Block stone) {  // chunks -2..2 of stone below y = 0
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

}  // namespace

// What the land animals give and eat, a creeper lit by hand, and which ground a herd starts on.
static void testAnimals(Level& level, MobTick in) {
    double points = 0;
    int blasts = 0;
    MobsHost host;
    host.dropExperience = [&](int n, double, double, double) { points += n; };
    host.explode = [&](double, double, double, float, bool, bool) { ++blasts; };
    Mobs mobs(host, 71);
    const auto add = [&](const char* id) { return mobs.spawn(id, 0.5, 0.0, 0.5, true)->id; };
    LCHECK(mobs.interact(add("goat"), "bucket") == 2 && mobs.interact(add("mooshroom"), "bucket") == 2 && mobs.interact(add("mooshroom"), "bowl") == 11);
    const int shroom = add("mooshroom");
    LCHECK(mobs.interact(shroom, "shears") == 3 && std::string_view(mobs.find(shroom)->species->id) == "cow");
    LCHECK(mobs.interact(add("armadillo"), "brush") == 12);
    for (const auto& [id, food, code] : {std::tuple{"frog", "slime_ball", 1}, {"strider", "warped_fungus", 1}, {"hoglin", "crimson_fungus", 1}, {"camel", "cactus", 1}, {"armadillo", "spider_eye", 1},
                                         {"sniffer", "torchflower_seeds", 1}, {"axolotl", "tropical_fish_bucket", 10}}) {
        const int m = add(id);
        LCHECK(mobs.interact(m, food) == code && mobs.find(m)->inLove > 0);
    }
    {  // through a portal: a skeleton on a spider comes out of the other world's list whole, the rider on its mount, and waits before it goes through again
        const int spider = add("spider"), rider = add("skeleton");
        mobs.find(spider)->passenger = rider, mobs.find(rider)->vehicle = spider, mobs.find(rider)->customName = "Bones";
        const NbtTag group = mobs.takeOut(spider);
        LCHECK(mobs.find(spider) == nullptr && mobs.find(rider) == nullptr);
        Mobs there(MobsHost{}, 72);
        const Mob* mount = there.find(there.bring(group, 8.5, 70.0, -3.5));
        const Mob* up = mount != nullptr ? there.find(mount->passenger) : nullptr;
        LCHECK(there.mobs().size() == 2 && mount != nullptr && std::string_view(mount->species->id) == "spider" && mount->x == 8.5 && mount->portalWait == 300);
        LCHECK(up != nullptr && up->customName == "Bones" && up->vehicle == mount->id);
    }
    // Which vibration a sound is: a mob's own is not the player's doing, a sneaking player's step is not heard, the warden is silent.
    LCHECK(vibrationOfSound("entity.cow.step", 1.0f).frequency == 1 && !vibrationOfSound("entity.cow.step", 1.0f).ofPlayer && vibrationOfSound("entity.player.swim", 1.0f).quietSneaking);
    LCHECK(vibrationOfSound("block.lever.click", 0.6f).frequency == 10 && vibrationOfSound("block.lever.click", 0.5f).frequency == 9 && vibrationOfSound("block.chest.open", 1.0f).frequency == 10);
    LCHECK(vibrationOfSound("entity.zombie.death", 1.0f).frequency == 15 && vibrationOfSound("entity.player.hurt", 1.0f).frequency == 7 && vibrationOfSound("block.iron_door.close", 1.0f).frequency == 9);
    LCHECK(vibrationOfSound("entity.warden.step", 1.0f).frequency == 0 && vibrationOfSound("block.sculk_sensor.clicking", 1.0f).frequency == 0 && vibrationOfSound("entity.cow.ambient", 1.0f).frequency == 0);
    const int bat = add("bat"), cow = add("cow");
    (void)mobs.hurt(bat, 100.0f, 5.0, 5.0, 0.0f, true);
    LCHECK(points == 0);
    (void)mobs.hurt(cow, 100.0f, 5.0, 5.0, 0.0f, true);
    LCHECK(points >= 1 && points <= 3);
    mobs.clear();
    LCHECK(mobs.interact(add("creeper"), "flint_and_steel") == 3);
    for (int i = 0; i < 40; ++i) mobs.tick(in);
    LCHECK(blasts == 1);

    // Herds: mooshrooms on this floor where the game's data says it is their ground (none where it is not), and rabbits with young.
    in.spawnMobs = true;
    in.renderDistance = 2;
    in.player = {0.5, 200.0, 0.5};
    const auto light = std::make_shared<ChunkLight>();
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) std::const_pointer_cast<Chunk>(level.chunks().at({cx, cz}))->light = light;
    }
    for (const bool ground : {true, false}) {
        int found = 0, young = 0;
        for (int seed = 0; seed < 60; ++seed) {
            MobsHost h;
            h.surfaceY = [](int, int) { return -1; };
            h.light = [](int, int, int, int& sky, int& block) { sky = 15, block = 0; };
            h.blockInTag = [&](const char* tag, Block) { return ground && std::string_view(tag) == "rabbits_spawnable_on"; };
            const std::vector<MobSpawnChoice> list = {{"rabbit", 1, 3, 3}};
            h.spawnTable = [&](const char* category, int, int, int) { return std::string_view(category) == "creature" ? &list : nullptr; };
            Mobs herd(h, static_cast<std::uint64_t>(seed));
            for (int i = 0; i < 11; ++i) herd.tick(in);
            for (const Mob& m : herd.mobs()) {
                if (std::string_view(m.species->id) == "rabbit") ++found, young += m.growth < 0;
            }
        }
        LCHECK(ground ? found > 0 && young > 0 && young < found : found == 0);
    }

    // A data pack's dimension: what the biome's list names, and nothing where there is no list.
    for (const bool listed : {true, false}) {
        int found = 0;
        MobTick pack = in;
        pack.dimension = 3, pack.minY = -64;
        for (int seed = 0; seed < 60; ++seed) {
            MobsHost h;
            h.surfaceY = [](int, int) { return -1; };
            h.light = [](int, int, int, int& sky, int& block) { sky = 15, block = 0; };
            const std::vector<MobSpawnChoice> list = {{"rabbit", 1, 3, 3}};
            h.blockInTag = [](const char* tag, Block) { return std::string_view(tag) == "rabbits_spawnable_on"; };
            h.spawnTable = [&](const char* category, int, int, int) { return listed && std::string_view(category) == "creature" ? &list : nullptr; };
            Mobs herd(h, static_cast<std::uint64_t>(seed));
            for (int i = 0; i < 11; ++i) herd.tick(pack);
            found += static_cast<int>(herd.mobs().size());
        }
        LCHECK(listed == (found > 0));
    }
}

void testGolemDetails() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = stoneFloor(*stone);
    MobTick in;
    in.level = &level;
    in.player = {40.5, 0.0, 40.5};
    in.playerEyeY = 41.62;
    in.playerTargetable = false;
    in.difficulty = 2;
    in.dayTime = 6000;
    in.daylightBurns = false;
    in.spawnMobs = in.spawnMonsters = false;
    in.mobGriefing = false;
    testAnimals(level, in);
    {  // shears: the pumpkin comes off once, with its sound (and the carved pumpkin drops, where the item table has one)
        std::string heard;
        int drops = 0;
        MobsHost host;
        host.sound = [&](const std::string& event, double, double, double, float, float, bool) { heard = event; };
        host.dropItem = [&](ItemStack, double, double, double) { ++drops; };
        Mobs mobs(host, 51);
        const int golem = mobs.spawn("snow_golem", 0.5, 0.0, 0.5, true)->id;
        LCHECK(mobs.interact(golem, "shears") == 3);
        LCHECK(mobs.find(golem)->sheared);
        LCHECK(heard == "entity.snow_golem.shear");
        LCHECK(drops == 1 || !itemRegistry().find("carved_pumpkin"));
        LCHECK(mobs.interact(golem, "shears") != 3);
    }
    {  // melting: in a warm biome and in the Nether it burns away within a few seconds; in a cool one it lives
        bool warm = false;
        MobsHost host;
        host.meltsSnowGolems = [&](int, int, int) { return warm; };
        for (int round = 0; round < 3; ++round) {
            warm = round == 1;
            MobTick here = in;
            here.dimension = round == 2 ? 1 : 0;
            here.heat = round == 2;  // (what the dimension type says: snow_golem_melts)
            Mobs mobs(host, 52 + round);
            const int golem = mobs.spawn("snow_golem", 0.5, 0.0, 0.5, true)->id;
            for (int t = 0; t < 120; ++t) mobs.tick(here);
            const Mob* g = mobs.find(golem);
            const bool alive = g != nullptr && !g->dead();
            LCHECK(alive == (round == 0));
        }
    }
    {  // a wild horse given what it will not eat rears: up within a few ticks, down again after a second
        Mobs mobs(MobsHost{}, 58);
        const int horse = mobs.spawn("horse", 0.5, 0.0, 0.5, true)->id;
        LCHECK(mobs.interact(horse, "stick") == 5 && mobs.find(horse)->standCounter == 1);
        for (int t = 0; t < 4; ++t) mobs.tick(in);
        LCHECK(mobs.find(horse)->standAnim > 0.9f);
        for (int t = 0; t < 30; ++t) mobs.tick(in);
        LCHECK(mobs.find(horse)->standCounter == 0 && mobs.find(horse)->standAnim == 0.0f);
    }
    {  // a ridden camel dashes on a jump (then waits 55 ticks for the next); shears take a llama's carpet off
        Mobs mobs(MobsHost{}, 59);
        Mob* camel = mobs.spawn("camel", 0.5, 0.0, 0.5, true);
        camel->saddled = true;
        const int id = camel->id;
        MobTick ride = in;
        ride.mount = id;
        ride.playerYaw = 0.0f;
        for (int t = 0; t < 5; ++t) mobs.tick(ride);  // (on the ground)
        ride.mountJump = 1.0f;
        mobs.tick(ride);
        LCHECK(mobs.find(id)->dashCooldown > 50 && mobs.find(id)->vz > 0.5);
        Mob* llama = mobs.spawn("llama", 5.5, 0.0, 0.5, true);
        llama->horseTamed = true;
        llama->body = ItemStack(static_cast<Item>(3), 1);
        const int lid = llama->id;
        LCHECK(mobs.interact(lid, "shears") == 3 && mobs.find(lid)->body.isEmpty());
    }
    {  // a warden: a vibration adds 35 (one every 2 seconds), at 80 it hunts; it cools a point a second; coming up it cannot be hurt
        Mobs mobs(MobsHost{}, 60);
        Mob* w = mobs.spawn("warden", 0.5, 0.0, 0.5, true);
        const int id = w->id;
        mobs.emerge(id);
        LCHECK(!mobs.hurt(id, 5.0f, 0.0, 0.0, 0.0f, true, false, 0));
        MobTick near = in;
        near.player = {6.5, 0.0, 0.5};
        near.playerEyeY = 1.62;
        near.playerTargetable = true;
        for (int t = 0; t < 140; ++t) mobs.tick(near);
        LCHECK(mobs.find(id)->emerging == 0);
        mobs.hearVibration(6.5, 0.1, 0.5, 35);
        mobs.hearVibration(6.5, 0.1, 0.5, 35);  // (heard too soon: no more)
        LCHECK(mobs.find(id)->anger == 35);
        for (int t = 0; t < 40; ++t) mobs.tick(near);
        mobs.hearVibration(6.5, 0.1, 0.5, 35);
        for (int t = 0; t < 40; ++t) mobs.tick(near);
        mobs.hearVibration(6.5, 0.1, 0.5, 35);
        mobs.tick(near);
        const Mob* after = mobs.find(id);
        LCHECK(after != nullptr && after->anger >= 80 && after->anger < 105 && after->target == 1);
    }
    {  // a raider with nobody to fight walks to the raid's middle, and there to a villager's bed; one that is not of the raid does not
        Mobs mobs(MobsHost{}, 73);
        const int raider = mobs.spawn("vindicator", -28.5, 0.0, 0.5, true)->id, other = mobs.spawn("vindicator", -28.5, 0.0, 9.5, true)->id;
        mobs.find(raider)->inRaid = true;
        MobTick raid = in;
        raid.playerTargetable = false;
        raid.raidCentre = {30.5, 0.0, 0.5};
        for (int t = 0; t < 600; ++t) mobs.tick(raid);
        LCHECK(mobs.find(raider)->x > -10.0 && mobs.find(other)->x < -10.0);
    }
    {  // a raider cheering a lost raid: it leaves the player be, cheers now and then, and stops after its time
        int cheers = 0, hits = 0;
        MobsHost host;
        host.sound = [&](const std::string& event, double, double, double, float, float, bool) { cheers += event == "entity.vindicator.celebrate"; };
        host.hurtPlayer = [&](float, double, double, float) { ++hits; };
        Mobs mobs(host, 57);
        Mob* v = mobs.spawn("vindicator", 1.5, 0.0, 0.5, true);
        v->celebrating = 600;
        const int id = v->id;
        MobTick near = in;
        near.player = {0.5, 0.0, 0.5};
        near.playerEyeY = 1.62;
        near.playerTargetable = true;
        for (int t = 0; t < 600; ++t) mobs.tick(near);
        LCHECK(hits == 0 && cheers > 0 && mobs.find(id)->celebrating == 0);
    }
    {  // rain: 1 every half second on a snow golem out in it (4 health: gone in 2 seconds); none when dry
        for (const bool raining : {false, true}) {
            MobsHost host;
            host.rainingAt = [&](int, int, int) { return raining; };
            Mobs mobs(host, 56);
            const int golem = mobs.spawn("snow_golem", 0.5, 0.0, 0.5, true)->id;
            for (int t = 0; t < 60; ++t) mobs.tick(in);
            const Mob* g = mobs.find(golem);
            LCHECK((g != nullptr && !g->dead()) == !raining);
        }
    }
    {  // the poppy: held out while it lasts, given up when a monster comes
        MobsHost host;
        Mobs mobs(host, 54);
        Mob* g = mobs.spawn("iron_golem", 0.5, 0.0, 0.5, true);
        const int golem = g->id;
        g->offerTo = mobs.spawn("villager", 3.5, 0.0, 0.5, true)->id;
        g->offerFlower = 400;
        for (int t = 0; t < 10; ++t) mobs.tick(in);
        LCHECK(mobs.find(golem)->offerFlower == 390);
        mobs.spawn("zombie", -3.5, 0.0, 0.5, true);
        for (int t = 0; t < 60 && mobs.find(golem)->offerFlower > 0; ++t) mobs.tick(in);
        LCHECK(mobs.find(golem)->offerFlower == 0);
    }
    {  // the evoker: no player about, a villager within 12 gets the fangs, and the vexes come for it (penned in: in the open it runs)
        for (int i = -1; i <= 7; ++i) {
            for (int y = 0; y <= 1; ++y) {
                level.setBlock(i, y, -1, *stone), level.setBlock(i, y, 2, *stone);
                if (i <= 1) level.setBlock(-1, y, i, *stone), level.setBlock(7, y, i, *stone);
            }
        }
        MobsHost host;
        Mobs mobs(host, 55);
        mobs.spawn("evoker", 0.5, 0.0, 0.5, true);
        const int villager = mobs.spawn("villager", 4.5, 0.0, 0.5, true)->id;
        bool bitten = false, vexOnIt = false;
        for (int t = 0; t < 400 && !(bitten && vexOnIt); ++t) {
            mobs.tick(in);
            const Mob* v = mobs.find(villager);
            bitten = bitten || v == nullptr || v->health < v->species->health;
            for (const Mob& m : mobs.mobs()) vexOnIt = vexOnIt || (std::string_view(m.species->id) == "vex" && m.targetMob == villager);
        }
        LCHECK(bitten);
        LCHECK(vexOnIt);
    }
}
