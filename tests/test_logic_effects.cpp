// Status effects on mobs and explosions on mobs (world/mob.cpp: Mobs::addEffect, potionOnMob, tickEffects, explosion; the clouds and arrows).
#include "falcon/game/combat_log.hpp"
#include "falcon/game/hud_extras.hpp"
#include "falcon/world/attributes.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>

using namespace falcon;

void testMobEffects() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level;
    auto chunk = std::make_shared<Chunk>();
    for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);  // the ground: y -1 and below
    level.putChunk({0, 0}, chunk);
    MobsHost host;
    Mobs mobs(host, 3);
    MobTick in;
    in.level = &level;
    in.player = {100.5, 0.0, 100.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;

    LCHECK(scaledDuration(900, 0.125f) == 112 && scaledDuration(3, 0.125f) == 1 && scaledDuration(-1, 0.25f) == -1);
    LCHECK(potionEffects("strong_poison").size() == 1 && potionEffects("strong_poison")[0].amplifier == 1 && potionEffects("water").empty());

    Mob* zombie = mobs.spawn("zombie", 3.5, 0.0, 3.5, true);
    Mob* pig = mobs.spawn("pig", 8.5, 0.0, 8.5, true);
    Mob* spider = mobs.spawn("spider", 12.5, 0.0, 3.5, true);
    LCHECK(zombie && pig && spider);
    if (!zombie || !pig || !spider) return;
    const int zid = zombie->id, pid = pig->id;
    // canBeAffected: the undead take no poison or regeneration, spiders no poison.
    LCHECK(!mobs.addEffect(zid, {"poison", 0, 100, true}) && !mobs.addEffect(zid, {"regeneration", 0, 100, true}));
    LCHECK(!mobs.addEffect(spider->id, {"poison", 0, 100, true}) && mobs.addEffect(spider->id, {"slowness", 0, 100, true}));
    // The undead: healing hurts (6), harming heals (4).
    zombie->health = 10.0f;
    mobs.potionOnMob(zid, "harming", 1.0, 1.0, true, false);
    LCHECK(std::abs(zombie->health - 14.0f) < 0.01f);
    mobs.potionOnMob(zid, "healing", 1.0, 1.0, true, false);
    LCHECK(std::abs(zombie->health - 8.0f) < 0.01f);
    // Poison: 1 every 25 ticks, never below 1; it runs out.
    mobs.potionOnMob(pid, "poison", 1.0, 1.0, true, false);
    LCHECK(pig->effects.level("poison") == 0 && pig->effects.find("poison")->duration == 900);
    for (int t = 0; t < 30; ++t) mobs.tick(in);
    pig = mobs.find(pid);
    LCHECK(pig != nullptr && std::abs(pig->health - 8.0f) < 0.01f);
    pig->health = 1.0f;
    for (int t = 0; t < 60; ++t) mobs.tick(in);
    pig = mobs.find(pid);
    LCHECK(pig != nullptr && !pig->dead() && pig->health == 1.0f);
    (void)pig->effects.remove("poison");
    (void)mobs.addEffect(pid, {"regeneration", 0, 5, true});
    for (int t = 0; t < 6; ++t) mobs.tick(in);
    pig = mobs.find(pid);
    LCHECK(pig->effects.all().empty() && pig->health == 1.0f);  // (regeneration I heals when its time left is a multiple of 50: never in 5 ticks)
    // A splash far off: lasting effects of 20 ticks or less are dropped.
    mobs.potionOnMob(pid, "poison", 0.02, 0.02, true, false);
    LCHECK(pig->effects.all().empty());

    // A lingering cloud on the pig: poison for a quarter of its time.
    mobs.addCloud("poison", pig->x, pig->y, pig->z);
    for (int t = 0; t < 10; ++t) mobs.tick(in);
    pig = mobs.find(pid);
    const StatusEffect* p = pig->effects.find("poison");
    LCHECK(p != nullptr && p->duration == 225);

    // Saved with the mob.
    {
        Mobs copy(host, 3);
        copy.fromNbt(mobs.toNbt());
        bool found = false;
        for (const Mob& m : copy.mobs()) found = found || (std::string_view(m.species->id) == "pig" && m.effects.level("poison") == 0);
        LCHECK(found);
    }

    // An explosion of power 4: a golem 2 blocks off, fully seen: e = 0.75, (e^2 + e) / 2 x 7 x 8 + 1 = 37.75, pushed by 0.75 towards its eyes.
    Mob* golem = mobs.spawn("iron_golem", 20.5, 0.0, 10.5, true);
    Mob* tnt = mobs.spawn("tnt_minecart", 18.5, 0.0, 12.5, true);
    LCHECK(golem && tnt);
    if (!golem || !tnt) return;
    const int gid = golem->id, tid = tnt->id;
    golem->vx = golem->vy = golem->vz = 0.0;
    mobs.explosion(18.5, 0.0, 10.5, 4.0f, [](const Aabb&) { return 1.0f; });
    golem = mobs.find(gid);
    tnt = mobs.find(tid);
    LCHECK(std::abs(golem->health - (100.0f - 37.75f)) < 0.01f && golem->vx > 0.45);
    LCHECK(!tnt->dead() && tnt->cartFuse >= 0 && tnt->cartFuse < 40);  // (a blast that breaks a TNT cart lights it)
    // Behind cover (nothing seen) it is hurt by 1 only.
    golem->invulnerable = 0;
    const float before = golem->health;
    mobs.explosion(18.5, 0.0, 10.5, 4.0f, [](const Aabb&) { return 0.0f; });
    LCHECK(std::abs(mobs.find(gid)->health - (before - 1.0f)) < 0.01f);

    // A tipped arrow of poison: an eighth of its time (minus the tick it flew).
    Mob* cow = mobs.spawn("cow", 30.5, 0.0, 3.5, true);
    LCHECK(cow != nullptr);
    if (cow == nullptr) return;
    const int cid = cow->id;
    mobs.shoot(Projectile::Kind::Arrow, 27.5, 0.8, 3.5, 1.5, 0.0, 0.0, 2.0f, -1);
    mobs.lastShot().potion = "poison";
    for (int t = 0; t < 4; ++t) mobs.tick(in);
    p = mobs.find(cid)->effects.find("poison");
    LCHECK(p != nullptr && p->duration > 100 && p->duration <= 112);

    // Night vision's scale (GameRenderer.getNightVisionScale): 1 when infinite or over 200 ticks left; in the last 200 ticks it flickers 0.4 to 1.
    LCHECK(std::abs(nightVisionScale(-1, 0.0f) - 1.0f) < 1e-3f && std::abs(nightVisionScale(201, 0.5f) - 1.0f) < 1e-3f);
    LCHECK(std::abs(nightVisionScale(198, 0.5f) - 0.4f) < 1e-3f && std::abs(nightVisionScale(193, 0.5f) - 1.0f) < 1e-3f);
}

// The movement enchantments' numbers (world/enchantments.hpp): Soul Speed's efficiency, Swift Sneak's sneaking speed, Frost Walker's reach.
void testSoulSpeedEfficiency() {
    LCHECK(soulSpeedEfficiency(0) == 0.0);
    LCHECK(std::abs(soulSpeedEfficiency(2) - 0.7) < 1e-9);
    LCHECK(soulSpeedEfficiency(3) == 1.0);  // 1.05 at level 3, capped
}

void testSwiftSneakSpeed() {
    LCHECK(std::abs(sneakingSpeedFor(0) - 0.3) < 1e-9);
    LCHECK(std::abs(sneakingSpeedFor(3) - 0.75) < 1e-9);
}

void testFrostWalkerCells() {
    // Standing in the middle of a block: the columns whose centre is closer than 2 + level (3 at level 1, 4 at level 2).
    LCHECK(frostWalkerCells(0.5, 0.5, 1).size() == 25);
    LCHECK(frostWalkerCells(0.5, 0.5, 2).size() == 45);
    // Nothing is frozen beyond the reach, and the block under the player is in it.
    const auto cells = frostWalkerCells(0.5, 0.5, 1);
    LCHECK(std::find(cells.begin(), cells.end(), std::array<int, 2>{0, 0}) != cells.end());
    LCHECK(std::find(cells.begin(), cells.end(), std::array<int, 2>{3, 0}) == cells.end());
    // A new player's hints: nothing at first, the hint after five seconds, and each step once it is done.
    {
        Tutorial t;
        t.start("movement");
        Tutorial::Seen seen;
        seen.survival = true;
        for (int i = 0; i < 99; ++i) (void)t.tick(seen);
        LCHECK(t.hint() == Tutorial::Hint::None);
        (void)t.tick(seen);
        LCHECK(t.hint() == Tutorial::Hint::Move);
        seen.moved = true;
        for (int i = 0; i < 70; ++i) (void)t.tick(seen);
        LCHECK(t.hint() == Tutorial::Hint::Look);
        seen.turned = true;
        for (int i = 0; i < 41; ++i) (void)t.tick(seen);
        LCHECK(t.step() == Tutorial::Step::FindTree && t.hint() == Tutorial::Hint::None);
        seen.atTree = true;
        LCHECK(t.tick(seen) && t.step() == Tutorial::Step::PunchTree);
        seen.digging = 0.5f;
        LCHECK(!t.tick(seen));
        seen.digging = 1.0f;
        LCHECK(t.tick(seen) && std::string(t.name()) == "open_inventory");
        seen.survival = false;
        LCHECK(t.tick(seen) && t.step() == Tutorial::Step::None);
    }
    // A spectator's menu: a slot is picked, then used; eight players take two pages.
    {
        SpectatorMenu m;
        m.open({}, {}, 0.0);
        LCHECK(!m.usable(0) && !m.usable(1) && m.usable(8) && !m.choose(0, 0.0));
        std::vector<SpectatorMenu::Entry> eight(8);
        for (int i = 0; i < 8; ++i) eight[static_cast<std::size_t>(i)].id[0] = static_cast<std::uint8_t>(i + 1);
        m.open(eight, {}, 0.0);
        (void)m.choose(0, 0.0), (void)m.choose(0, 0.0);
        LCHECK(m.page == SpectatorMenu::Page::Players && m.selected == -1 && m.usable(6) && m.usable(7));
        (void)m.choose(7, 0.0), (void)m.choose(7, 0.0);
        LCHECK(m.slot(0) == SpectatorMenu::Slot::Back && m.entry(1)->id[0] == 8 && !m.usable(2) && !m.usable(7));
        LCHECK(!m.choose(1, 0.0) && m.choose(1, 0.0)->at(0) == 8);
        LCHECK(m.alpha(3000.0) == 1.0f && m.alpha(4000.0) == 0.5f && m.alpha(5000.0) <= 0.0f);
        (void)m.choose(8, 0.0), (void)m.choose(8, 0.0);
        LCHECK(!m.shown);
    }
    LCHECK(waypointPicture(10, 128, 332, 4) == 0 && waypointPicture(130, 128, 332, 4) == 1 && waypointPicture(300, 128, 332, 4) == 2 && waypointPicture(400, 128, 332, 4) == 3);
    // The words of a death by falling.
    {
        CombatLog log;
        log.add({true, false, 20.0, 17.0f, "ladder", "", ""}, 10);
        LCHECK(log.fell().key == "death.fell.accident.ladder" && log.fell().values.empty());
        log.clear();
        log.add({true, false, 4.0, 1.0f, "", "", ""}, 10);
        LCHECK(log.fell().key.empty());  // (a short one: "hit the ground too hard")
        log.clear();
        log.add({false, false, 0.0, 2.0f, "", "Zombie", ""}, 10);
        log.add({true, false, 20.0, 17.0f, "", "", ""}, 40);
        LCHECK(log.fell().key == "death.fell.assist" && log.fell().values == std::vector<std::string>{"Zombie"});  // (knocked off, and it may be gone)
        log.clear();
        log.add({false, false, 0.0, 2.0f, "", "Zombie", "[Biter]"}, 10);
        log.add({true, false, 20.0, 10.0f, "", "", ""}, 40);
        log.add({false, false, 0.0, 9.0f, "", "Husk", ""}, 60);
        LCHECK(log.fell().key == "death.fell.assist.item");
        log.add({false, false, 0.0, 1.0f, "", "", ""}, 1000);  // (long after: forgotten)
        LCHECK(log.fell().key.empty());
    }
    // Two attributes that went unread: the scale is the body's size, and a modifier on an item counts.
    {
        Player p;
        p.attributes.scale = 0.5;
        const Aabb box = p.boundingBox();
        LCHECK(std::abs(box.maxY - box.minY - 0.9) < 1.0e-6 && std::abs(box.maxX - box.minX - 0.3) < 1.0e-6);
        LCHECK(std::string(attributeName(Attribute::FrictionModifier)) == "friction_modifier" && std::string(attributeName(Attribute::Scale)) == "scale");
    }
}
