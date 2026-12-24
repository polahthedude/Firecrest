// Spawners and campfires as they are saved, what suffocates, the effects that act on a hurt or a death, crowding, and the curse of binding.
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/hazards.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/menu.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/world_save.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <memory>

using namespace falcon;

void testHazards() {
    LCHECK(suffocates("stone") && suffocates("sand") && !suffocates("tinted_glass") && !suffocates("oak_leaves") && !suffocates("sticky_piston") && !suffocates("waxed_copper_grate"));

    // Farmland: a hop (a block and a quarter) mostly tramples it, a step down never, a chicken not at all.
    LCHECK(tramplesFarmland(1.25, 0.7f, 0.6f, 1.8f) && !tramplesFarmland(1.25, 0.8f, 0.6f, 1.8f) && !tramplesFarmland(0.5, 0.0f, 0.6f, 1.8f) && !tramplesFarmland(9.0, 0.0f, 0.4f, 0.7f));
    LCHECK(scrapedCopper("exposed_copper") == "copper_block" && scrapedCopper("weathered_cut_copper") == "exposed_cut_copper" && scrapedCopper("oxidized_lightning_rod") == "weathered_lightning_rod");
    LCHECK(scrapedCopper("copper_block").empty() && scrapedCopper("waxed_exposed_copper").empty() && scrapedCopper("exposed_stone").empty());
    LCHECK(eyeblossomsOpen(18000) && eyeblossomsOpen(24000 * 3 + 12600) && !eyeblossomsOpen(6000) && !eyeblossomsOpen(23401));
    LCHECK(fireproofItem("netherite_sword") && fireproofItem("ancient_debris") && !fireproofItem("netherite_upgrade_smithing_template") && !fireproofItem("diamond_sword"));
    LCHECK(livingCoral("tube_coral_block") && livingCoral("fire_coral_wall_fan") && !livingCoral("dead_tube_coral") && !livingCoral("stone"));
    {  // the edits near a place (lightning looks for its rods there)
        WorldEdits edits;
        edits.set(-5, 70, 130, static_cast<Block>(7));
        edits.set(-5, 70, 131, static_cast<Block>(8));
        int found = 0, at[3] = {};
        edits.forEachNear(0, 3, 127, [&](int x, int y, int z, Block b) { ++found, at[0] = x, at[1] = y, at[2] = z; LCHECK(b == static_cast<Block>(7)); });
        LCHECK(found == 1 && at[0] == -5 && at[1] == 70 && at[2] == 130);
    }

    {  // a spawner keeps its mob, a campfire how far its food has cooked
        BlockStorages storages;
        setSpawnerMob(storages.ensure({1, 2, 3}, StorageKind::Spawner).data, "cave_spider");
        BlockStorage& fire = storages.ensure({4, 5, 6}, StorageKind::Campfire);
        LCHECK(fire.items.size() == 4);
        fire.timer[2] = 123;
        fire.timerTotal[2] = 600;
        BlockStorages loaded;
        loaded.fromNbt(storages.toNbt());
        const BlockStorage* spawner = loaded.find({1, 2, 3});
        const BlockStorage* camp = loaded.find({4, 5, 6});
        LCHECK(spawner != nullptr && spawner->kind == StorageKind::Spawner && spawnerMob(spawner->data) == "cave_spider");
        LCHECK(camp != nullptr && camp->kind == StorageKind::Campfire && camp->timer[2] == 123 && camp->timerTotal[2] == 600 && camp->timer[0] == 0);
    }

    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level;
    auto chunk = std::make_shared<Chunk>();
    for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);  // the ground: y -1 and below
    level.putChunk({0, 0}, chunk);
    int bursts = 0, webs = 0;
    MobsHost host;
    host.windBurst = [&](double, double, double, bool) { ++bursts; };
    host.weaveCobwebs = [&](double, double, double) { ++webs; };
    Mobs mobs(host, 3);
    MobTick in;
    in.level = &level;
    in.player = {40.5, 0.0, 40.5};  // (within 128 blocks, or what comes out despawns at once)
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;
    const auto count = [&](const char* id) { return std::count_if(mobs.mobs().begin(), mobs.mobs().end(), [&](const Mob& m) { return std::string_view(m.species->id) == id && !m.dead(); }); };

    // Dying with the four 1.21 effects: a burst, cobwebs (not where blocks may not change) and two slimes of size 2.
    StatusEffects effects;
    effects.add({"wind_charged", 0, 100, true});
    effects.add({"weaving", 0, 100, true});
    effects.add({"oozing", 0, 100, true});
    mobs.deathEffects(effects, 4.5, 0.0, 4.5, 1.8, false);
    LCHECK(bursts == 1 && webs == 0);
    mobs.deathEffects(effects, 4.5, 0.0, 4.5, 1.8, true);
    LCHECK(bursts == 2 && webs == 1);
    mobs.tick(in);
    LCHECK(count("slime") == 4);
    // Infested: about one hurt in ten lets one or two silverfish out.
    StatusEffects infested;
    infested.add({"infested", 0, 100, true});
    for (int i = 0; i < 200; ++i) mobs.infestedHurt(infested, 4.5, 0.0, 4.5);
    mobs.tick(in);
    LCHECK(count("silverfish") >= 10 && count("silverfish") <= 80);

    // max_entity_cramming: with a limit of 3 five cows in one place crush each other down; with none they live.
    for (const int limit : {0, 3}) {
        mobs.clear();
        in.maxCramming = limit;
        for (int i = 0; i < 5; ++i) (void)mobs.spawn("cow", 8.5 + i * 0.01, 0.0, 8.5, true);
        for (int t = 0; t < 40; ++t) {
            for (Mob& m : mobs.mobs()) {
                if (!m.dead()) m.x = 8.5 + 0.01 * (m.id % 5), m.z = 8.5, m.vx = m.vz = 0.0;
            }
            mobs.tick(in);
        }
        const bool hurt = std::any_of(mobs.mobs().begin(), mobs.mobs().end(), [](const Mob& m) { return m.health < 10.0f; });
        LCHECK(hurt == (limit == 3) || (limit == 3 && mobs.mobs().size() < 5));
    }

    // A block over a mob's eyes smothers it (a point every ten ticks); one in the open is left alone.
    mobs.clear();
    in.maxCramming = 24;
    const int cow = mobs.spawn("cow", 4.5, -20.0, 4.5, true)->id, free = mobs.spawn("cow", 12.5, 0.0, 12.5, true)->id;
    for (int t = 0; t < 45; ++t) mobs.tick(in);
    LCHECK(mobs.find(cow) != nullptr && mobs.find(cow)->health <= 7.0f && mobs.find(cow)->health >= 4.0f);
    LCHECK(mobs.find(free) != nullptr && mobs.find(free)->health == 10.0f);

    // Under water: a zombie turns into a drowned after 45 seconds, a husk into a zombie; a cow runs out of air after 15 and a skeleton never.
    if (const auto water = blockRegistry().find("water")) {
        auto sea = std::make_shared<Chunk>();
        for (int s = 0; s < 4; ++s) sea->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);
        for (int s = 4; s < 8; ++s) sea->sections[static_cast<std::size_t>(s)] = uniformSection(*water);
        Level deep;
        for (int x = -1; x <= 1; ++x) {
            for (int z = -1; z <= 1; ++z) deep.putChunk({x, z}, sea);
        }
        mobs.clear();
        in.level = &deep;
        const int zombie = mobs.spawn("zombie", 2.5, 0.0, 2.5, true)->id, husk = mobs.spawn("husk", 6.5, 0.0, 6.5, true)->id;
        const int skeleton = mobs.spawn("skeleton", 10.5, 0.0, 10.5, true)->id, drowning = mobs.spawn("cow", 13.5, 0.0, 13.5, true)->id;
        const auto pinned = [&](int ticks) {
            for (int t = 0; t < ticks; ++t) {
                for (Mob& m : mobs.mobs()) m.y = 2.0, m.vy = 0.0;  // (held under)
                mobs.tick(in);
            }
        };
        pinned(300);
        LCHECK(mobs.find(drowning) != nullptr && mobs.find(drowning)->health == 10.0f);
        pinned(300);
        LCHECK(mobs.find(drowning) == nullptr || mobs.find(drowning)->dead());
        LCHECK(std::string_view(mobs.find(zombie)->species->id) == "zombie");
        pinned(320);
        LCHECK(std::string_view(mobs.find(zombie)->species->id) == "drowned" && std::string_view(mobs.find(husk)->species->id) == "zombie");
        LCHECK(mobs.find(skeleton) != nullptr && mobs.find(skeleton)->health == 20.0f);
        in.level = &level;
    }

    // In powder snow for 22 seconds a zombie becomes a frostbite, a drowned a zombie, a skeleton a stray, and none of them is hurt; one in
    // leather boots stays what it is. The Freezing effect hurts a cow after 7 seconds (1.5 every 40 ticks) and does not take on the undead.
    if (const auto snow = blockRegistry().find("powder_snow")) {
        auto drift = std::make_shared<Chunk>();
        for (int s = 0; s < 4; ++s) drift->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);
        for (int s = 4; s < 8; ++s) drift->sections[static_cast<std::size_t>(s)] = uniformSection(*snow);
        Level deep;
        for (int x = -1; x <= 1; ++x) {
            for (int z = -1; z <= 1; ++z) deep.putChunk({x, z}, drift);
        }
        mobs.clear();
        in.level = &deep;
        const int zombie = mobs.spawn("zombie", 2.5, 0.0, 2.5, true)->id, drowned = mobs.spawn("drowned", 6.5, 0.0, 6.5, true)->id;
        const int skeleton = mobs.spawn("skeleton", 10.5, 0.0, 10.5, true)->id, booted = mobs.spawn("zombie", 13.5, 0.0, 13.5, true)->id;
        for (Mob& m : mobs.mobs()) m.armor = {};
        mobs.find(booted)->armor[3] = "leather_boots";
        for (int t = 0; t < 450; ++t) {
            for (Mob& m : mobs.mobs()) m.y = 2.0, m.vy = 0.0;
            mobs.tick(in);
            if (t == 400) LCHECK(std::string_view(mobs.find(zombie)->species->id) == "zombie");
        }
        LCHECK(std::string_view(mobs.find(zombie)->species->id) == "frostbite" && mobs.find(zombie)->health == 24.0f);
        LCHECK(std::string_view(mobs.find(drowned)->species->id) == "zombie" && std::string_view(mobs.find(skeleton)->species->id) == "stray");
        LCHECK(std::string_view(mobs.find(booted)->species->id) == "zombie" && mobs.find(booted)->health == 20.0f);
        in.level = &level;
        mobs.clear();
        const int cow = mobs.spawn("cow", 4.5, 0.0, 4.5, true)->id, undead = mobs.spawn("zombie", 12.5, 0.0, 12.5, true)->id;
        LCHECK(mobs.addEffect(cow, StatusEffect{"freezing", 0, 900, true}) && !mobs.addEffect(undead, StatusEffect{"freezing", 0, 900, true}));
        for (int t = 0; t < 130; ++t) mobs.tick(in);
        LCHECK(mobs.find(cow)->health == 10.0f);
        for (int t = 0; t < 60; ++t) mobs.tick(in);
        LCHECK(mobs.find(cow)->health == 8.5f || mobs.find(cow)->health == 7.0f);
    }

    // A hive a dispenser empties lets its bees out angry at nobody; one a player empties without smoke makes those near angry too.
    {
        Mobs hive(MobsHost{}, 7);
        const int in1 = hive.spawn("bee", 2.5, 1.0, 2.5, true)->id, out1 = hive.spawn("bee", 4.5, 1.0, 2.5, true)->id;
        hive.find(in1)->hive = std::array<int, 3>{2, 1, 2};
        hive.find(in1)->inHive = 5;
        hive.angerBees(2, 1, 2, true, false);
        LCHECK(hive.find(in1)->hiveStay == -1 && hive.find(in1)->angry == 0 && hive.find(out1)->angry == 0);
        hive.angerBees(2, 1, 2, true);
        LCHECK(hive.find(in1)->angry > 0 && hive.find(out1)->angry > 0);
    }

    // A frostbite with an ice ball throws it from 10 blocks off (3 at 1.6 fast; on normal every 20 to 40 ticks); without one it walks up and its
    // blow brings Freezing.
    {
        float hit = 0.0f;
        int blows = 0;
        std::string effect;
        MobsHost thrower;
        thrower.hurtPlayer = [&](float amount, double, double, float) { hit += amount, ++blows; };
        thrower.effectOnPlayer = [&](const std::string& e, int, int ticks) { effect = e + " " + std::to_string(ticks); };
        Mobs cold(thrower, 7);
        MobTick near = in;
        near.difficulty = 2;
        near.playerTargetable = true;
        near.player = {12.5, 0.0, 4.5};
        near.playerEyeY = 1.62;
        const int id = cold.spawn("frostbite", 2.5, 0.0, 4.5, true)->id;
        cold.find(id)->mainHand = "ice_ball";
        cold.find(id)->growth = 0;
        cold.find(id)->target = 1;
        int thrown = 0, last = 0;
        for (int t = 0; t < 100 && blows == 0; ++t) {
            cold.tick(near);
            for (const Projectile& p : cold.projectiles()) {
                if (p.kind == Projectile::Kind::IceBall && p.id != last) last = p.id, ++thrown;
            }
        }
        LCHECK(thrown >= 1 && blows == 1 && hit >= 2.0f && hit <= 3.0f && effect.empty());
        cold.find(id)->mainHand.clear();
        blows = 0;
        for (int t = 0; t < 400 && blows == 0; ++t) cold.tick(near);
        LCHECK(blows == 1 && effect == "freezing 60");
    }
}
