// The mob leftovers of 2026-12-01 (world/mob.cpp): the piglins' gold truce, bartering and zombifying, a zoglin going for mobs, lightning
// on mobs, sheep colours and dyes, evoker fangs, a shulker's lid and armour, the wither's side heads.
#include "falcon/assets/snbt.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/game/spear.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/raycast.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/render/particles.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <algorithm>
#include <functional>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace falcon;

Level openFloor(Block stone) {  // chunks -2..2 of stone below y = 0, air above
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

int countOf(const Mobs& mobs, std::string_view id) {
    int n = 0;
    for (const Mob& m : mobs.mobs()) n += !m.dead() && std::string_view(m.species->id) == id ? 1 : 0;
    return n;
}

// The overworld over a stone floor (openFloor), for the natural spawns below; monsters and animals on.
Level floorLevel() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    return openFloor(*blockRegistry().find("stone"));
}
void setFloorTick(MobTick& in, Level& level) {
    in.level = &level;
    in.player = {4.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dimension = 0;
    in.daylightBurns = false;
    in.renderDistance = 3;
    in.darkSteps = 11.0f;  // (the night: the dark spawns)
    in.spawnMobs = in.spawnMonsters = true;
}

// The parched of a desert's monster list spawns only where the sky sees it (Horizon's spawn_rules: CamelHusk, Husk and Parched need can_see_sky).
void testDesertParchedNeedsSky() {
    static const std::vector<MobSpawnChoice> desert = {{"parched", 1, 1, 1}};
    for (int sky : {0, 15}) {
        Level level = floorLevel();
        MobTick in;
        setFloorTick(in, level);
        MobsHost host;
        host.spawnTable = [](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* { return std::string_view(category) == "monster" ? &desert : nullptr; };
        host.light = [sky](int, int, int, int& s, int& b) { s = sky, b = 0; };
        Mobs mobs(host, 30 + sky);
        for (int t = 0; t < 400; ++t) mobs.tick(in);
        LCHECK((countOf(mobs, "parched") > 0) == (sky == 15));
    }
}

// Monster.isDarkEnoughToSpawn by dimension: a skeleton of the Nether up to light 7, an enderman of the End in no block's light, one on the open ground by night;
// in the Nether a zombified piglin goes by its floor and not by the light.
// (The End as dimension 3, by its two limits: its own spawns begin at y 40, over the floor here.)
void testMonstersLight() {
    struct Case { const char* id; int dimension, blockLimit, least, most, sky, block; float dark; bool thunder, spawns; };
    for (const Case& c : {Case{"skeleton", 1, 15, 7, 7, 0, 7, 0.0f, false, true}, Case{"skeleton", 1, 15, 7, 7, 0, 8, 0.0f, false, false}, Case{"blaze", 1, 15, 7, 7, 0, 15, 0.0f, false, true},
                          Case{"zombified_piglin", 1, 15, 7, 7, 0, 15, 0.0f, false, true}, Case{"enderman", 3, 0, 15, 15, 15, 0, 0.0f, false, true}, Case{"enderman", 3, 0, 15, 15, 15, 1, 0.0f, false, false},
                          Case{"zombie", 0, 0, 0, 7, 15, 0, 11.0f, false, true}, Case{"zombie", 0, 0, 0, 7, 0, 1, 11.0f, false, false}, Case{"zombie", 0, 0, 0, 7, 15, 0, 0.0f, false, false},
                          Case{"zombie", 0, 0, 0, 7, 15, 0, 5.0f, true, true}}) {
        const std::vector<MobSpawnChoice> table = {{c.id, 1, 1, 1}};
        Level level = floorLevel();
        MobTick in;
        setFloorTick(in, level);
        in.dimension = c.dimension, in.darkSteps = c.dark, in.thundering = c.thunder;
        in.monsterBlockLight = c.blockLimit, in.monsterLightMin = c.least, in.monsterLightMax = c.most;
        MobsHost host;
        host.spawnTable = [&](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* { return std::string_view(category) == "monster" ? &table : nullptr; };
        host.light = [&](int, int, int, int& s, int& b) { s = c.sky, b = c.block; };
        Mobs mobs(host, 77);
        bool seen = false;
        for (int t = 0; t < 1500 && !seen; ++t) mobs.tick(in), seen = countOf(mobs, c.id) > 0;
        if (seen != c.spawns) std::printf("  %s sky %d block %d dark %.0f thunder %d\n", c.id, c.sky, c.block, static_cast<double>(c.dark), c.thunder ? 1 : 0);
        LCHECK(seen == c.spawns);
    }
    Weather w;
    LCHECK(w.darken(0.0f) == 0.0f && w.darken(11.0f) == 11.0f);
    w.rainLevel = w.oRainLevel = 1.0f;
    LCHECK(static_cast<int>(w.darken(0.0f)) == 3 && w.darken(11.0f) == 11.0f);
    w.thunderLevel = w.oThunderLevel = 1.0f;
    LCHECK(static_cast<int>(w.darken(0.0f)) == 5);
}

// A husk that spawns in the dark may bring a camel husk, a parched riding it (Horizon's Husk.finalizeSpawn: one in ten where a camel husk fits).
void testHuskParchedJockey() {
    static const std::vector<MobSpawnChoice> husks = {{"husk", 1, 1, 1}};
    Level level = floorLevel();
    MobTick in;
    setFloorTick(in, level);
    MobsHost host;
    host.spawnTable = [](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* { return std::string_view(category) == "monster" ? &husks : nullptr; };
    host.light = [](int, int, int, int& s, int& b) { s = 15, b = 0; };
    Mobs mobs(host, 31);
    bool jockey = false;
    for (int t = 0; t < 4000 && !jockey; ++t) {
        if (t % 40 == 0) mobs.clear();  // (or the first few fill the cap)
        mobs.tick(in);
        for (const Mob& c : mobs.mobs()) {
            if (c.dead() || std::string_view(c.species->id) != "camel_husk" || c.passenger == 0) continue;
            const Mob *h = mobs.find(c.passenger), *p = mobs.find(c.passenger2);  // (the husk in front, the parched behind it)
            jockey = h != nullptr && std::string_view(h->species->id) == "husk" && p != nullptr && std::string_view(p->species->id) == "parched" && p->vehicle == c.id;
        }
    }
    LCHECK(jockey);
}

// A bat's group is the biome's ambient list (none where the list is empty), and bats hang over stone under the surface in the dark.
void testBatBiomeGroup() {
    static const std::vector<MobSpawnChoice> ambient = {{"bat", 10, 3, 3}};
    static const std::vector<MobSpawnChoice> none;
    for (bool withBats : {false, true}) {
        Level level = floorLevel();
        MobTick in;
        setFloorTick(in, level);
        in.spawnMonsters = false;
        MobsHost host;
        host.spawnTable = [withBats](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* {
            return std::string_view(category) == "ambient" ? (withBats ? &ambient : &none) : nullptr;
        };
        host.light = [](int, int, int, int& s, int& b) { s = 0, b = 0; };
        host.surfaceY = [](int, int) { return 1; };  // (bats go under it: y 0 is the one air block over the stone)
        for (std::uint64_t seed = 40; seed < 45; ++seed) {
            Mobs mobs(host, seed);
            bool seen = false;  // (they fade away again, so not only the ones left at the end)
            for (int t = 0; t < 6000 && !seen; ++t) mobs.tick(in), seen = countOf(mobs, "bat") > 0;
            LCHECK(seen == withBats);
        }
    }
}

// Each husk of a pack tries for a camel husk (Horizon's Husk: the group is reset for each natural husk): about one in ten, not one in forty per pack.
void testHuskEachTriesCamel() {
    static const std::vector<MobSpawnChoice> husks = {{"husk", 1, 4, 4}};
    int huskCount = 0, camelCount = 0;
    for (int seed = 60; seed < 80; ++seed) {
        Level level = floorLevel();
        MobTick in;
        setFloorTick(in, level);
        MobsHost host;
        host.spawnTable = [](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* { return std::string_view(category) == "monster" ? &husks : nullptr; };
        host.light = [](int, int, int, int& s, int& b) { s = 15, b = 0; };
        Mobs mobs(host, seed);
        for (int t = 0; t < 1000; ++t) mobs.tick(in);
        huskCount += countOf(mobs, "husk");
        camelCount += countOf(mobs, "camel_husk");
    }
    LCHECK(huskCount >= 40);
    LCHECK(camelCount * 100 >= huskCount * 5);  // (a per-pack try would give about one in forty)
}

// A bat needs only the stone under it and its own cell clear: a roof two blocks up does not stop it (Horizon's bat rule has no room check).
void testBatNeedsNoRoom() {
    static const std::vector<MobSpawnChoice> ambient = {{"bat", 10, 3, 3}};
    Level level = floorLevel();
    for (int x = -8; x <= 8; ++x) {
        for (int z = -8; z <= 8; ++z) level.setBlock(x, 2, z, *blockRegistry().find("stone"));
    }
    MobTick in;
    setFloorTick(in, level);
    in.spawnMonsters = false;
    MobsHost host;
    host.spawnTable = [](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* { return std::string_view(category) == "ambient" ? &ambient : nullptr; };
    host.light = [](int, int, int, int& s, int& b) { s = 0, b = 0; };
    host.surfaceY = [](int, int) { return 1; };  // (y 0 is the one spot: air over the stone, under the roof)
    Mobs mobs(host, 41);
    for (int t = 0; t < 6000; ++t) mobs.tick(in);
    LCHECK(countOf(mobs, "bat") > 0);
}

// A zombie in open daylight burns: the hits land (a fire hit at once, not after it leaves the sun), and not under a roof or with a helmet.
void testZombieBurnsInSun() {
    struct Case { int sky; bool helmet; };
    for (Case c : {Case{15, false}, Case{0, false}, Case{15, true}}) {
        Level level = floorLevel();
        MobTick in;
        setFloorTick(in, level);
        in.dayTime = 6000;
        in.daylightBurns = true;
        in.darkSteps = 0.0f;
        in.spawnMobs = in.spawnMonsters = false;
        MobsHost host;
        host.light = [c](int, int, int, int& s, int& b) { s = c.sky, b = 0; };
        Mobs mobs(host, 50 + c.sky + (c.helmet ? 1 : 0));
        Mob* z = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
        LCHECK(z != nullptr);
        if (z == nullptr) return;
        const int id = z->id;
        if (c.helmet) z->armor[0] = "iron_helmet";
        for (int t = 0; t < 200; ++t) mobs.tick(in);
        const Mob* after = mobs.find(id);
        const bool hurt = after == nullptr || after->health < 20.0f;
        LCHECK(hurt == (c.sky == 15 && !c.helmet));
    }
}

// An armor stand's arms are hidden by default (ShowArms off); the flag is what the renderer reads to keep them.
void standArms() {
    MobsHost host;
    Mobs mobs(host, 20);
    Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
    LCHECK(s != nullptr);
    if (s == nullptr) return;
    LCHECK(!s->showArms);
    s->showArms = true;
    LCHECK(mobs.find(s->id)->showArms);
}

// An armor stand's two hands: a broken stand drops what they hold.
void standHands() {
    MobsHost host;
    std::vector<std::string> dropped;
    host.dropItem = [&](ItemStack stack, double, double, double) { dropped.push_back(stack.type().name); };
    Mobs mobs(host, 21);
    Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
    LCHECK(s != nullptr);
    if (s == nullptr) return;
    const int id = s->id;
    LCHECK(s->mainHand.empty() && s->offHand.empty());
    s->mainHand = "gold_ingot";
    s->offHand = "iron_sword";
    LCHECK(mobs.hitStand(id, false) && !mobs.find(id)->dead());
    LCHECK(mobs.hitStand(id, false) && mobs.find(id)->dead() && mobs.find(id)->mainHand.empty() && mobs.find(id)->offHand.empty());
    const bool gear = itemRegistry().find("armor_stand") && itemRegistry().find("gold_ingot") && itemRegistry().find("iron_sword");
    LCHECK(!gear || (dropped.size() == 3 && dropped[0] == "armor_stand" && dropped[1] == "gold_ingot" && dropped[2] == "iron_sword"));
}

// An armor stand in fire: it is lit for five seconds (100 ticks), then breaks; one out of the fire stands on.
void standFire() {
    const auto stone = blockRegistry().find("stone");
    const auto fire = blockRegistry().find("fire");
    if (!stone || !fire) {  // ponytail: the minimal registry has no fire block, so this check is skipped there; a real registry runs it
        std::printf("  (no fire block in the registry: the stand-fire check is skipped)\n");
        return;
    }
    Level level = openFloor(*stone);
    level.setBlock(0, 0, 0, *fire);
    MobTick in;
    in.level = &level;
    in.player = {4.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.difficulty = 2;
    in.dayTime = 6000;
    in.dimension = 1;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    MobsHost host;
    Mobs mobs(host, 22);
    Mob* burning = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
    Mob* safe = mobs.spawn("armor_stand", 3.5, 0.0, 0.5, true);
    LCHECK(burning != nullptr && safe != nullptr);
    if (burning == nullptr || safe == nullptr) return;
    const int b = burning->id, s = safe->id;
    for (int t = 0; t < 99; ++t) mobs.tick(in);
    LCHECK(!mobs.find(b)->dead());
    mobs.tick(in);
    LCHECK(mobs.find(b)->dead() && !mobs.find(s)->dead());
}

// An armor stand's hands with its arms shown (ArmorStand.swapItem): a held item goes into the main hand and a full main hand swaps back; a
// shield goes to the off hand; a stack of two is refused for a full hand; a creative copy keeps the stack; without arms nothing moves.
void standSwap() {
    if (!itemRegistry().find("iron_sword")) return;  // (no assets)
    MobsHost host;
    Mobs mobs(host, 23);
    Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
    LCHECK(s != nullptr);
    if (s == nullptr) return;
    const int id = s->id;
    const auto stack = [](const char* name, int count = 1) { return ItemStack(*itemRegistry().find(name), count); };
    const auto is = [](const ItemStack& s, const char* name, int count) { return !s.isEmpty() && s.type().name == name && s.count == count; };
    ItemStack hand = stack("iron_sword");
    hand.damage = 7;
    LCHECK(!mobs.standHandSwap(id, hand, false) && is(hand, "iron_sword", 1));  // (no arms: nothing moves)
    s->showArms = true;
    s->mainHand = "gold_ingot";
    LCHECK(mobs.standHandSwap(id, hand, false) && is(hand, "gold_ingot", 1) && mobs.find(id)->mainHand == "iron_sword");
    hand = stack("apple", 2);
    LCHECK(!mobs.standHandSwap(id, hand, false) && is(hand, "apple", 2) && mobs.find(id)->mainHand == "iron_sword");  // (refused: a stack of two into a full hand)
    hand = stack("shield");
    LCHECK(mobs.standHandSwap(id, hand, false) && mobs.find(id)->offHand == "shield" && hand.isEmpty());
    LCHECK(mobs.standHandSwap(id, hand, false) && is(hand, "iron_sword", 1) && hand.damage == 7);  // (it comes back as worn as it went)
    hand = stack("bread", 4);
    LCHECK(mobs.standHandSwap(id, hand, true) && mobs.find(id)->mainHand == "bread" && is(hand, "bread", 4));  // (a creative copy: the stack stays)
    hand = ItemStack();
    LCHECK(mobs.standHandSwap(id, hand, false) && is(hand, "bread", 1) && mobs.find(id)->mainHand.empty());  // (empty-handed takes the main hand's item)
    hand = ItemStack();
    LCHECK(mobs.standHandSwap(id, hand, false) && is(hand, "shield", 1) && mobs.find(id)->offHand.empty());  // (then the off hand's)
}

// A stand that burns out drops its gear and hands, not the armor stand item; a blast or a hit drops the stand too.
void standFireDrop() {
    MobsHost host;
    std::vector<std::string> dropped;
    host.dropItem = [&](ItemStack stack, double, double, double) { dropped.push_back(stack.type().name); };
    Mobs mobs(host, 26);
    Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
    LCHECK(s != nullptr);
    if (s == nullptr) return;
    const int id = s->id;
    s->armor[1] = "iron_chestplate";
    s->mainHand = "gold_ingot";
    s->standHitAge = s->age;  // (the fire path marks the stand as just hit, so this breaks it at once)
    LCHECK(mobs.hitStand(id, false, false) && mobs.find(id)->dead());
    const bool gear = itemRegistry().find("iron_chestplate") && itemRegistry().find("gold_ingot");
    LCHECK(!gear || (dropped.size() == 2 && dropped[0] == "iron_chestplate" && dropped[1] == "gold_ingot"));
}

// The save round trip: a stand's off hand and its ShowArms come back from toNbt and fromNbt.
void standSave() {
    MobsHost host;
    Mobs mobs(host, 24);
    Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
    LCHECK(s != nullptr);
    if (s == nullptr) return;
    s->showArms = true;
    s->offHand = "iron_sword";
    Mobs back(host, 25);
    back.fromNbt(mobs.toNbt());
    const Mob* loaded = nullptr;
    for (const Mob& m : back.mobs()) {
        if (std::string_view(m.species->id) == "armor_stand") loaded = &m;
    }
    LCHECK(loaded != nullptr);
    if (loaded == nullptr) return;
    LCHECK(loaded->showArms && loaded->offHand == "iron_sword");
}

// a spear in use stabs from its charge on: none before it, none at 4.0 blocks a second relative, the wooden one's damage time is 15 s past its charge,
// and it knocks back at 5.1 blocks a second for 10 s
void checkSpearStabOnHeldUse() {
    LCHECK(spearStabEffect(14, "wooden_spear", 9.0, 9.0).damage == 0.0f);
    LCHECK(spearStabEffect(15, "wooden_spear", 0.0, 4.0).damage == 0.0f);
    LCHECK(std::abs(spearStabEffect(15, "wooden_spear", 0.0, 5.0).damage - 4.0f) < 1e-4f);
    LCHECK(spearStabEffect(15 + 300, "wooden_spear", 0.0, 5.0).damage > 0.0f && spearStabEffect(15 + 301, "wooden_spear", 0.0, 5.0).damage == 0.0f);
    LCHECK(std::abs(spearStabEffect(8, "netherite_spear", 0.0, 6.0).damage - 8.0f) < 1e-4f);
    LCHECK(spearStabEffect(8 + 175, "netherite_spear", 0.0, 6.0).damage > 0.0f && spearStabEffect(8 + 176, "netherite_spear", 0.0, 6.0).damage == 0.0f);
    LCHECK(spearStabEffect(15, "wooden_spear", 5.2, 0.0).knockback && !spearStabEffect(15, "wooden_spear", 5.0, 0.0).knockback);
    LCHECK(spearStabEffect(15 + 200, "wooden_spear", 5.2, 0.0).knockback && !spearStabEffect(15 + 201, "wooden_spear", 5.2, 0.0).knockback);
}

// a mob behind a stone wall is not in the stab's reach: the reach ends where the view meets the wall, and a mob past it is left out
void checkSpearStabBehindWall() {
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level wall = openFloor(*stone);
    wall.setBlock(2, 1, 0, *stone);
    MobsHost host;
    Mobs mobs(host, 37);
    const std::array<double, 3> eye = {0.5, 1.62, 0.5}, look = {1.0, 0.0, 0.0};
    const int behind = mobs.spawn("zombie", 4.0, 0.0, 0.5, true) ? mobs.mobs().back().id : -1;
    LCHECK(behind >= 0 && mobs.pickAll(eye, look, 2.0, 4.5).size() == 1);
    const auto hit = raycastBlocks(wall, eye, look, 4.5);
    LCHECK(hit.has_value());
    if (!hit) return;
    LCHECK(mobs.pickAll(eye, look, 2.0, std::min(4.5, hit->distance)).empty());
}

// the stab's targets: every mob whose box the view meets from 2 to the reach, nearest first; one at 1 block and one past the reach are left out
void checkSpearStabMultiTarget() {
    MobsHost host;
    Mobs mobs(host, 31);
    const std::array<double, 3> eye = {0.5, 1.62, 0.5}, look = {1.0, 0.0, 0.0};
    // (ids, not pointers: a later spawn may move the mobs)
    const auto id = [&mobs](double x) { Mob* m = mobs.spawn("zombie", x, 0.0, 0.5, true); return m ? m->id : -1; };
    const int near1 = id(3.0), far1 = id(4.0), close = id(1.0), beyond = id(6.0);
    LCHECK(near1 >= 0 && far1 >= 0 && close >= 0 && beyond >= 0);
    const std::vector<int> hits = mobs.pickAll(eye, look, 2.0, 4.5);
    LCHECK(hits.size() == 2 && hits[0] == near1 && hits[1] == far1);
}

// a spear's Lunge dashes 0.458 blocks a tick a level along the look, the exhaustion is 4 plus 4 a level above the first, and the sound follows the level
void checkSpearLungeDash() {
    const LungeDash one = spearLunge("iron_spear", 1), three = spearLunge("iron_spear", 3);
    LCHECK(std::abs(one.impulse - 0.458) < 1e-9 && one.exhaustion == 4.0f && one.sound == 0);
    LCHECK(std::abs(three.impulse - 1.374) < 1e-9 && three.exhaustion == 12.0f && three.sound == 2);
    LCHECK(spearLunge("stone_sword", 3).impulse == 0.0);  // a jab from a non-spear item does not dash
    LCHECK(spearLunge("iron_spear", 0).impulse == 0.0);
}

// The sulfur cube's items (Horizon's SulfurCube): one test each, run from testMobGaps.
MobTick sulfurTick(const Level& level) {
    MobTick in;
    in.level = &level;
    in.player = {4.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    return in;
}

// A cube takes in the swallowable item it touches, holds it still, and drops the block when it dies.
void sulfurCubeSwallowsItem() {
    Level level = openFloor(*blockRegistry().find("stone"));
    const MobTick in = sulfurTick(level);
    const auto dirt = itemRegistry().find("dirt");
    LCHECK(dirt.has_value());
    if (!dirt) return;
    int dropped = 0;
    bool taken = false;
    MobsHost host;
    host.itemInTag = [](const std::string& tag, const std::string& item) { return tag == "sulfur_cube_swallowable" && item == "dirt"; };
    host.findItem = [&](const std::string& item, double, double, double, double) -> std::optional<std::array<double, 4>> {
        if (taken || item != "#sulfur_cube_swallowable") return std::nullopt;
        return std::array<double, 4>{0.5, 0.0, 0.5, 7};
    };
    host.grabItem = [&](int) {
        taken = true;
        return ItemStack(*dirt, 2);
    };
    host.dropItem = [&](ItemStack, double, double, double) { ++dropped; };
    Mobs mobs(host, 31);
    Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    LCHECK(cube != nullptr);
    if (cube == nullptr) return;
    const int id = cube->id;
    mobs.tick(in);
    LCHECK(mobs.find(id)->body.type().name == "dirt" && mobs.find(id)->body.count == 1);
    LCHECK(dropped == 1);  // (the other of the two lies on the ground)
    const double x = mobs.find(id)->x, z = mobs.find(id)->z;
    for (int t = 0; t < 200; ++t) mobs.tick(in);
    LCHECK(std::abs(mobs.find(id)->x - x) < 1e-6 && std::abs(mobs.find(id)->z - z) < 1e-6);  // (held: it does not hop)
    LCHECK(mobs.hurt(id, 100.0f, 0.5, 0.5, 0.4f, true) && mobs.find(id)->health == 8.0f);  // (a blow does it no harm)
    (void)mobs.hurt(id, 100.0f, 0.5, 0.5, 0.0f, false, true);
    LCHECK(dropped == 2);  // the block it held drops with it
}

// A sheared cube takes nothing in for the 100 ticks its pickup timer runs, then swallows the item lying there again.
void sulfurCubeShearPause() {
    Level level = openFloor(*blockRegistry().find("stone"));
    const MobTick in = sulfurTick(level);
    const auto dirt = itemRegistry().find("dirt");
    LCHECK(dirt.has_value());
    if (!dirt) return;
    bool lying = false;
    int grabs = 0;
    MobsHost host;
    host.itemInTag = [](const std::string& tag, const std::string& item) { return tag == "sulfur_cube_swallowable" && item == "dirt"; };
    host.findItem = [&](const std::string& item, double x, double y, double z, double) -> std::optional<std::array<double, 4>> {
        if (!lying || item != "#sulfur_cube_swallowable") return std::nullopt;
        return std::array<double, 4>{x, y, z, 7};  // (the item lies right under the cube, wherever it hops)
    };
    host.grabItem = [&](int) {
        ++grabs;
        lying = false;
        return ItemStack(*dirt, 1);
    };
    host.dropItem = [&](ItemStack, double, double, double) { lying = true; };  // (the shears put the block on the ground)
    Mobs mobs(host, 35);
    Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    LCHECK(cube != nullptr);
    if (cube == nullptr) return;
    const int id = cube->id;
    cube->body = ItemStack(*dirt, 1);
    LCHECK(mobs.interact(id, "shears") == 3 && mobs.find(id)->heldTicks == 100);
    for (int t = 0; t < 99; ++t) mobs.tick(in);
    LCHECK(grabs == 0 && mobs.find(id)->body.isEmpty());
    mobs.tick(in);
    LCHECK(grabs == 1 && !mobs.find(id)->body.isEmpty());
}

// A lit explosive cube blows up after its 120-tick fuse, with power 3, and no block is dropped with it.
void sulfurCubeFuseExplodes() {
    Level level = openFloor(*blockRegistry().find("stone"));
    const MobTick in = sulfurTick(level);
    const auto block = itemRegistry().find("dirt");  // (the test item registry has no tnt: dirt stands in for it)
    LCHECK(block.has_value());
    if (!block) return;
    int blasts = 0, dropped = 0;
    float power = 0.0f;
    MobsHost host;
    host.itemInTag = [](const std::string& tag, const std::string& item) { return tag == "sulfur_cube_archetype/explosive" && item == "dirt"; };
    host.explode = [&](double, double, double, float p, bool, bool) {
        ++blasts;
        power = p;
    };
    host.dropItem = [&](ItemStack, double, double, double) { ++dropped; };
    Mobs mobs(host, 32);
    Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    LCHECK(cube != nullptr);
    if (cube == nullptr) return;
    const int id = cube->id;
    cube->body = ItemStack(*block, 1);
    LCHECK(mobs.interact(id, "flint_and_steel") == 3 && mobs.find(id)->cartFuse == 120);
    for (int t = 0; t < 119; ++t) mobs.tick(in);
    LCHECK(blasts == 0);
    mobs.tick(in);
    LCHECK(blasts == 1 && power == 3.0f);
    const Mob* gone = mobs.find(id);
    LCHECK(gone == nullptr || gone->dead());
    LCHECK(dropped == 0);
}

// An empty bucket takes an adult cube that holds nothing (code 9: the game gives the bucket back as a sulfur cube bucket); a baby or a
// cube holding a block is not taken.
void sulfurCubeBucket() {
    Level level = openFloor(*blockRegistry().find("stone"));
    MobsHost host;
    Mobs mobs(host, 33);
    Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    LCHECK(cube != nullptr);
    if (cube == nullptr) return;
    const int id = cube->id;
    cube->growth = -24000;
    LCHECK(mobs.interact(id, "bucket") == 0);  // a baby
    mobs.find(id)->growth = 0;
    const auto dirt = itemRegistry().find("dirt");
    if (dirt) mobs.find(id)->body = ItemStack(*dirt, 1);
    LCHECK(mobs.interact(id, "bucket") == 9);
    if (dirt && itemRegistry().find("sulfur_cube_bucket")) LCHECK(componentValue(mobs.find(id)->carried.components, "sulfur_cube_content").find("minecraft:dirt") != std::string::npos);  // (the bucket keeps its block)
    const Mob* gone = mobs.find(id);
    LCHECK(gone == nullptr || gone->dead());
}

// The voices of 26.4.1: each mob's own names (a cave spider is a spider's), babies' sets, a drawn variant that is saved, and steps on the block.
void mobVoices() {
    Level level = openFloor(*blockRegistry().find("stone"));
    MobTick in = sulfurTick(level);
    std::vector<std::string> heard;
    std::vector<float> volumes;
    MobsHost host;
    host.sound = [&](const std::string& event, double, double, double, float volume, float, bool) { heard.push_back(event), volumes.push_back(volume); };
    Mobs mobs(host, 51);
    const auto cry = [&](const char* species, const std::function<void(Mob&)>& setUp = {}) {
        Mob* m = mobs.spawn(species, 0.5, 0.0, 0.5, true);
        if (m == nullptr) return std::string("no mob");
        m->voice.clear();
        if (setUp) setUp(*m);
        heard.clear(), volumes.clear();
        (void)mobs.hurt(m->id, 0.5f, 3.0, 3.0, 0.0f, false, true);
        return heard.empty() ? std::string("silent") : heard[0];
    };
    LCHECK(cry("cave_spider") == "entity.spider.hurt");
    LCHECK(cry("mooshroom") == "entity.cow.hurt" && volumes[0] == 0.4f);
    LCHECK(cry("pig", [](Mob& m) { m.voice = "mini"; }) == "entity.pig_mini.hurt");
    LCHECK(cry("pig", [](Mob& m) { m.voice = "mini", m.growth = -24000; }) == "entity.baby_pig.hurt");
    LCHECK(cry("cow", [](Mob& m) { m.growth = -24000; }) == "entity.cow.hurt");  // (a calf has no set of its own)
    LCHECK(cry("guardian") == "entity.guardian.hurt_land");
    LCHECK(cry("ghast") == "entity.ghast.hurt" && volumes[0] == 5.0f);

    std::vector<std::string> drawn;
    for (int i = 0; i < 80; ++i) {
        if (const Mob* m = mobs.spawn("wolf", 0.5, 0.0, 0.5, true)) drawn.push_back(m->voice);
        mobs.clear();
    }
    std::sort(drawn.begin(), drawn.end());
    LCHECK(std::unique(drawn.begin(), drawn.end()) - drawn.begin() == 7);

    Mobs walkers(host, 52);
    const auto steps = [&](const char* species) {
        Mob* m = walkers.spawn(species, 0.5, 0.0, 0.5, true);
        if (m == nullptr) return std::string("no mob");
        const int id = m->id;
        heard.clear();
        for (int t = 0; t < 40; ++t) {
            if (Mob* w = walkers.find(id)) w->vx = 0.3;
            walkers.tick(in);
        }
        walkers.clear();
        for (const std::string& e : heard) {
            if (e.ends_with(".step")) return e;
        }
        return std::string("silent");
    };
    const std::string stone = "block." + blockRegistry().type(*blockRegistry().find("stone")).sound + ".step";
    LCHECK(steps("zombie") == "entity.zombie.step" && steps("mule") == "entity.horse.step");
    LCHECK(steps("creeper") == (stone == "block..step" ? "silent" : stone));

    Mob* kept = walkers.spawn("cat", 0.5, 0.0, 0.5, true);
    if (kept == nullptr) return;
    kept->voice = "royal";
    Mobs loaded(host, 53);
    loaded.fromNbt(walkers.toNbt());
    LCHECK(loaded.mobs().size() == 1 && loaded.mobs()[0].voice == "royal");
}

// A sulfur cube with a block in it: a blow sends it rolling unharmed and by its kind, walking into it does too, it bounces back off the
// floor, power lights an explosive one, and a lit one keeps its block.
void sulfurCubeRolls() {
    Level level = openFloor(*blockRegistry().find("stone"));
    MobTick in = sulfurTick(level);
    in.playerPushable = true;
    in.player = {30.0, 0.0, 30.0};
    const auto dirt = itemRegistry().find("dirt");
    LCHECK(dirt.has_value());
    if (!dirt) return;
    std::string kind = "bouncy";
    bool power = false, rule = true;
    std::vector<std::string> heard;
    MobsHost host;
    host.itemInTag = [&](const std::string& tag, const std::string&) { return tag == "sulfur_cube_archetype/" + kind; };
    host.sound = [&](const std::string& event, double, double, double, float, float, bool) { heard.push_back(event); };
    host.powered = [&](int, int, int) { return power; };
    host.tntExplodes = [&] { return rule; };
    const auto rolled = [&](const char* as) {  // how far a blow of 4 sends one
        kind = as;
        Mobs mobs(host, 61);
        Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
        if (cube == nullptr) return -1.0;
        const int id = cube->id;
        cube->body = ItemStack(*dirt, 1);
        MobTick aimed = in;  // (hit in its middle from two blocks off)
        aimed.playerPushable = false;
        aimed.player = {-1.5, 0.0, 0.5};
        aimed.playerEyeY = 1.62;
        const double down = cube->height * 0.5 - 1.62, length = std::hypot(2.0, down);
        aimed.playerLook = {2.0 / length, down / length, 0.0};
        mobs.tick(aimed);
        LCHECK(mobs.hurt(id, 4.0f, -1.5, 0.5, 0.4f, true) && mobs.find(id)->health == 8.0f);
        for (int t = 0; t < 60; ++t) mobs.tick(in);
        return mobs.find(id)->x - 0.5;
    };
    const double far = rolled("bouncy"), near = rolled("high_resistance");
    LCHECK(near > 0.02 && far > near * 3.0);
    LCHECK(std::find(heard.begin(), heard.end(), "entity.sulfur_cube.bouncy.hit") != heard.end());

    kind = "bouncy";
    Mobs mobs(host, 62);
    Mob* cube = mobs.spawn("sulfur_cube", 0.5, 4.0, 0.5, true);
    if (cube == nullptr) return;
    const int id = cube->id;
    cube->body = ItemStack(*dirt, 1);
    double top = 0.0;
    bool landed = false;
    for (int t = 0; t < 60; ++t) {
        mobs.tick(in);
        const Mob& m = *mobs.find(id);
        landed = landed || m.onGround;
        if (landed) top = std::max(top, m.y);
    }
    LCHECK(landed && top > 1.5 && top < 4.0);  // (back up, not as high as it fell)

    for (int t = 0; t < 200; ++t) mobs.tick(in);
    const double was = mobs.find(id)->x;
    in.player = {was - 1.6, 0.0, 0.5};
    mobs.tick(in);
    for (int t = 0; t < 8; ++t) in.player[0] += 0.15, mobs.tick(in);  // (the player walks into it)
    LCHECK(mobs.find(id)->x > was + 0.3);

    kind = "explosive";
    in.player = {30.0, 0.0, 30.0};
    Mobs lit(host, 63);
    Mob* bomb = lit.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    if (bomb == nullptr) return;
    const int bombId = bomb->id;
    bomb->body = ItemStack(*dirt, 1);
    rule = false, power = true;
    lit.tick(in);
    LCHECK(lit.find(bombId)->cartFuse < 0);  // (tnt_explodes is off)
    rule = true;
    lit.tick(in);
    LCHECK(lit.find(bombId)->cartFuse > 100 && lit.interact(bombId, "shears") == 0 && !lit.find(bombId)->body.isEmpty());
}

// The small rules of 26.4.1: who poison and weakness pass by, a snowball's push, a perched dragon, a wind charge that angers no zombie, and a
// fireball that is done 30 blocks over the world.
void smallRules264() {
    Level level = openFloor(*blockRegistry().find("stone"));
    MobTick in = sulfurTick(level);
    in.player = {4.5, 0.0, 0.5};
    in.playerTargetable = true;
    int blasts = 0;
    float push = 0.0f, harm = -1.0f;
    MobsHost host;
    host.explode = [&](double, double, double, float, bool, bool) { ++blasts; };
    host.hurtPlayer = [&](float amount, double, double, float knock) { harm = amount, push = knock; };
    Mobs mobs(host, 71);
    const auto takes = [&](const char* species, const char* effect) {
        const Mob* m = mobs.spawn(species, 0.5, 0.0, 0.5, true);
        const bool took = m != nullptr && mobs.addEffect(m->id, StatusEffect{effect, 0, 200, true});
        mobs.clear();
        return took;
    };
    LCHECK(!takes("nautilus", "poison") && !takes("parched", "weakness") && takes("skeleton", "weakness") && takes("cow", "poison"));

    mobs.shoot(Projectile::Kind::Snowball, 2.0, 1.0, 0.5, 1.0, 0.0, 0.0, 0.0f, 999);
    for (int t = 0; t < 5; ++t) mobs.tick(in);
    LCHECK(harm == 0.0f && push == 0.4f);

    mobs.shoot(Projectile::Kind::LargeFireball, 0.5, 345.0, 0.5, 0.0, 1.0, 0.0, 6.0f, 999);
    for (int t = 0; t < 12; ++t) mobs.tick(in);
    LCHECK(blasts == 1 && mobs.projectiles().empty());

    in.player = {60.0, 0.0, 60.0};
    const auto angered = [&](Projectile::Kind kind) {
        mobs.clear();
        Mob* m = mobs.spawn("zombie", 3.5, 0.0, 0.5, true);
        if (m == nullptr) return false;
        const int id = m->id;
        m->noAi = true;
        mobs.shoot(kind, 1.0, 1.0, 0.5, 1.0, 0.0, 0.0, 2.0f, -1);
        for (int t = 0; t < 6 && mobs.find(id)->hurtTime == 0; ++t) mobs.tick(in);
        return mobs.find(id)->target != 0;
    };
    LCHECK(angered(Projectile::Kind::Arrow) && !angered(Projectile::Kind::WindCharge));

    mobs.clear();
    Mob* dragon = mobs.spawn("ender_dragon", 6.0, 0.0, 0.5, true);
    LCHECK(dragon != nullptr);
    if (dragon == nullptr) return;
    const int id = dragon->id;
    dragon->burst = 4, dragon->noAi = true;
    const float before = dragon->health;
    mobs.shoot(Projectile::Kind::Arrow, -4.0, 2.0, 0.5, 2.0, 0.0, 0.0, 2.0f, -1);
    for (int t = 0; t < 8; ++t) mobs.tick(in);
    LCHECK(mobs.find(id)->health == before);
}

// A cube that dies splits into two babies of half its size (none when primed); a baby grows to size 2 when its growth reaches 0.
void sulfurCubeBabies() {
    Level level = openFloor(*blockRegistry().find("stone"));
    const MobTick in = sulfurTick(level);
    MobsHost host;
    Mobs mobs(host, 34);
    Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    LCHECK(cube != nullptr);
    if (cube == nullptr) return;
    const int id = cube->id;
    cube->cartFuse = 60;  // primed: no babies
    (void)mobs.hurt(id, 100.0f, 0.5, 0.5, 0.0f, false);
    mobs.tick(in);
    LCHECK(countOf(mobs, "sulfur_cube") == 0);
    Mob* again = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
    LCHECK(again != nullptr);
    if (again == nullptr) return;
    const int againId = again->id;
    (void)mobs.hurt(againId, 100.0f, 0.5, 0.5, 0.0f, false);
    mobs.tick(in);
    LCHECK(countOf(mobs, "sulfur_cube") == 2);
    Mob* baby = nullptr;
    for (Mob& m : mobs.mobs()) {
        if (m.dead() || std::string_view(m.species->id) != "sulfur_cube") continue;
        LCHECK(m.size == 1 && m.growth == -24000);
        baby = &m;
    }
    if (baby == nullptr) return;
    baby->growth = -1;
    mobs.tick(in);
    LCHECK(baby->size == 2 && baby->growth == 0);
}

}  // namespace

// A small fireball starts at 0.1 a block and speeds up: 0.19, then 0.2755, and settles near 1.9 (AbstractHurtingProjectile.applyInertia).
void fireballSpeedsUp() {
    double vx = 0.1, vy = 0.0, vz = 0.0;
    hurtingInertia(vx, vy, vz, false);
    LCHECK(std::abs(vx - 0.19) < 1.0e-9 && vy == 0.0 && vz == 0.0);
    hurtingInertia(vx, vy, vz, false);
    LCHECK(std::abs(vx - 0.2755) < 1.0e-9);
    for (int t = 0; t < 200; ++t) hurtingInertia(vx, vy, vz, false);
    LCHECK(std::abs(vx - 1.9) < 0.01);
    double wx = 0.1, wy = 0.0, wz = 0.0;  // in water the speed is kept less: 0.8 of it
    hurtingInertia(wx, wy, wz, true);
    LCHECK(std::abs(wx - 0.16) < 1.0e-9);
    double sx = 0.0, sy = 0.0, sz = 0.0;  // (a still one stays still)
    hurtingInertia(sx, sy, sz, false);
    LCHECK(sx == 0.0 && sy == 0.0 && sz == 0.0);
    // A dangerous wither skull keeps 0.73 of its speed in the air: 0.146 after a tick, then it settles near 0.27 (0.1 * 0.73 / 0.27).
    double kx = 0.1, ky = 0.0, kz = 0.0;
    hurtingInertia(kx, ky, kz, false, 0.73);
    LCHECK(std::abs(kx - 0.146) < 1.0e-9);
    for (int t = 0; t < 200; ++t) hurtingInertia(kx, ky, kz, false, 0.73);
    LCHECK(std::abs(kx - 0.2704) < 0.001);
}

// A copper golem takes the 20 in a copper chest 16 at a time and puts them in the plain chest: the chests are fakes here, the golem's brain is what runs.
void testCopperGolemTransport() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto item = itemRegistry().find("stone");
    LCHECK(stone.has_value() && item.has_value());
    if (!stone || !item) return;
    Level level = openFloor(*stone);
    MobTick in;
    in.level = &level;
    in.player = {40.0, 0.0, 40.0};
    in.playerEyeY = 1.62;
    in.difficulty = 2;
    in.dayTime = 6000;
    in.dimension = 1;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    const std::array<int, 3> copperAt{3, 0, 0}, plainAt{-3, 0, 0};
    ItemStack copperStock(*item, 20), plainStock;
    MobsHost host;
    host.findChest = [&](double, double, double, bool copper, const std::vector<std::array<int, 3>>&) -> std::optional<std::array<int, 3>> {
        if (copper) return copperStock.isEmpty() ? std::nullopt : std::optional<std::array<int, 3>>(copperAt);
        return plainAt;
    };
    host.takeFromChest = [&](int, int, int) {
        ItemStack taken = copperStock.copyWithCount(std::min(copperStock.count, 16));
        copperStock.count -= taken.count;
        return taken;
    };
    host.putInChest = [&](int, int, int, ItemStack& stack) {
        if (plainStock.isEmpty()) plainStock = stack;
        else plainStock.count += stack.count;
        stack = ItemStack();
    };
    Mobs mobs(host, 21);
    Mob* golem = mobs.spawn("copper_golem", 0.5, 0.0, 0.5, true);
    LCHECK(golem != nullptr);
    if (golem == nullptr) return;
    const int id = golem->id;
    for (int t = 0; t < 1200; ++t) mobs.tick(in);
    LCHECK(copperStock.isEmpty() && plainStock.count == 20);  // (both trips made: 16, then the last 4)
    LCHECK(mobs.find(id)->carried.isEmpty());
}

// A copper golem with a full chest nearest puts its carry in the next chest instead, and does not go back to the full one.
void testCopperGolemFullChest() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto item = itemRegistry().find("stone");
    LCHECK(stone.has_value() && item.has_value());
    if (!stone || !item) return;
    Level level = openFloor(*stone);
    MobTick in;
    in.level = &level;
    in.player = {40.0, 0.0, 40.0};
    in.playerEyeY = 1.62;
    in.difficulty = 2;
    in.dayTime = 6000;
    in.dimension = 1;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    const std::array<int, 3> copperAt{3, 0, 0}, fullAt{-3, 0, 0}, emptyAt{-6, 0, 0};
    ItemStack copperStock(*item, 20);
    int emptyCount = 0;
    MobsHost host;
    host.findChest = [&](double, double, double, bool copper, const std::vector<std::array<int, 3>>& skip) -> std::optional<std::array<int, 3>> {
        if (copper) return copperStock.isEmpty() ? std::nullopt : std::optional<std::array<int, 3>>(copperAt);
        for (const auto& c : {fullAt, emptyAt}) {
            if (std::find(skip.begin(), skip.end(), c) == skip.end()) return c;
        }
        return std::nullopt;
    };
    host.takeFromChest = [&](int, int, int) {
        ItemStack taken = copperStock.copyWithCount(std::min(copperStock.count, 16));
        copperStock.count -= taken.count;
        return taken;
    };
    host.putInChest = [&](int x, int, int, ItemStack& stack) {
        if (x == fullAt[0]) return;  // (full: it takes none of it)
        emptyCount += stack.count;
        stack = ItemStack();
    };
    Mobs mobs(host, 22);
    Mob* golem = mobs.spawn("copper_golem", 0.5, 0.0, 0.5, true);
    LCHECK(golem != nullptr);
    if (golem == nullptr) return;
    const int id = golem->id;
    for (int t = 0; t < 2000; ++t) mobs.tick(in);
    LCHECK(copperStock.isEmpty() && emptyCount == 20);
    LCHECK(mobs.find(id)->carried.isEmpty() && mobs.find(id)->fullChests.empty());
}

// A copper golem looks for chests in the box 32 across and 8 up and down: one 20 blocks away is found; one 9 blocks up is not.
void testCopperGolemChestSearch() {
    LCHECK(inChestSearchBox({20, 0, 0}, 0.5, 0.5, 0.5));
    LCHECK(!inChestSearchBox({0, 9, 0}, 0.5, 0.5, 0.5));
}

// The golden dandelion's age lock, a bottle at the dragon's breath, and a patrol setting out for its place (2026-12-23).
void smallRules012() {
    Level level = openFloor(*blockRegistry().find("stone"));
    MobTick in = sulfurTick(level);
    in.player = {60.0, 0.0, 60.0};
    MobsHost host;
    int squelches = 0;
    host.sound = [&](const std::string& event, double, double, double, float, float, bool) { squelches += event == "entity.slime.squish" || event == "entity.slime.squish_small" ? 1 : 0; };
    host.surfaceY = [](int, int) { return -1; };
    Mobs mobs(host, 12);

    Mob* cow = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
    LCHECK(cow != nullptr);
    if (cow == nullptr) return;
    const int id = cow->id;
    LCHECK(mobs.interact(id, "golden_dandelion") == 0);  // a grown one
    mobs.find(id)->growth = -3;
    LCHECK(mobs.interact(id, "golden_dandelion") == 1 && mobs.find(id)->ageLocked && mobs.find(id)->growth == -24000);
    LCHECK(mobs.interact(id, "golden_dandelion") == 0);  // (not again for two seconds)
    for (int t = 0; t < 60; ++t) mobs.tick(in);
    LCHECK(mobs.find(id) != nullptr && mobs.find(id)->growth == -24000);
    Mobs again(host, 13);
    again.fromNbt(mobs.toNbt());
    LCHECK(again.mobs().size() == 1 && again.mobs().front().ageLocked);
    LCHECK(mobs.interact(id, "golden_dandelion") == 1 && !mobs.find(id)->ageLocked);
    mobs.tick(in);
    LCHECK(mobs.find(id)->growth == -23999);
    mobs.clear();

    mobs.addCloud("dragon_breath", 0.5, 0.0, 0.5);
    const float wide = mobs.clouds().front().radius;
    LCHECK(!mobs.takeBreath({20.0, 0.0, 20.0, 20.6, 1.8, 20.6}));
    LCHECK(mobs.takeBreath({0.2, 0.0, 0.2, 0.8, 1.8, 0.8}) && mobs.clouds().front().radius == wide - 0.5f);

    Mob* slime = mobs.spawn("slime", 0.5, 3.0, 0.5, true);
    LCHECK(slime != nullptr);
    for (int t = 0; t < 30; ++t) mobs.tick(in);
    LCHECK(squelches >= 1);
    mobs.clear();

    int near = 0;
    std::vector<int> patrol;
    for (int i = 0; i < 3; ++i) {
        Mob* p = mobs.spawn("pillager", -20.5 + i, 0.0, 0.5, true);
        if (p == nullptr) continue;
        p->captain = i == 0;
        p->patrolTo = std::array<int, 2>{200, 0};
        patrol.push_back(p->id);
    }
    for (int t = 0; t < 600; ++t) mobs.tick(in);
    for (const int one : patrol) near += mobs.find(one) != nullptr && mobs.find(one)->x > -10.0 ? 1 : 0;
    LCHECK(near >= 2);  // (they made at least ten blocks toward it)
    mobs.clear();
    Mob* alone = mobs.spawn("pillager", 0.5, 0.0, 0.5, true);
    if (alone != nullptr) alone->patrolTo = std::array<int, 2>{200, 0};
    const int left = alone != nullptr ? alone->id : 0;
    for (int t = 0; t < 200; ++t) mobs.tick(in);
    LCHECK(mobs.find(left) != nullptr && !mobs.find(left)->patrolTo);
}

// What a mob wears and holds: both hands, wear, attribute modifiers, a captain's banner, and a hat in the sun.
void mobGear() {
    if (!itemRegistry().find("iron_helmet") || !itemRegistry().find("white_banner")) return;  // (no assets)
    Level level = floorLevel();
    MobTick in;
    setFloorTick(in, level);
    in.spawnMobs = in.spawnMonsters = in.playerTargetable = false;
    MobsHost host;
    std::vector<ItemStack> dropped;
    host.dropItem = [&](ItemStack s, double, double, double) { dropped.push_back(std::move(s)); };
    Mobs mobs(host, 90);
    const auto stack = [](const char* name, int damage = 0, const char* components = "") {
        ItemStack s(*itemRegistry().find(name), 1);
        s.damage = damage, s.components = components;
        return s;
    };
    Mob* z = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
    const int id = z->id;
    z->armor = {}, z->mainHand.clear(), z->growth = 0;
    setGear(*z, 0, stack("iron_helmet", 33));
    setGear(*z, 5, stack("shield", 5));
    z->keepsGear[0] = z->keepsGear[5] = true;
    Mobs again(host, 91);
    again.fromNbt(mobs.toNbt());
    LCHECK(again.mobs().size() == 1 && gearStack(again.mobs().front(), 0).damage == 33 && gearStack(again.mobs().front(), 5).damage == 5 && again.mobs().front().offHand == "shield" && again.mobs().front().keepsGear[5]);
    (void)mobs.hurt(id, 1000.0f, 5.0, 5.0, 0.0f, false);  // (what it picked up falls whoever killed it, as worn as it was)
    LCHECK(std::count_if(dropped.begin(), dropped.end(), [](const ItemStack& s) { return (s.type().name == "iron_helmet" && s.damage == 33) || (s.type().name == "shield" && s.damage == 5); }) == 2);

    mobs.clear();
    if (!itemRegistry().find("iron_leggings")) return;  // (no assets)
    z = mobs.spawn("zombie", 0.5, 0.0, 0.5, true);
    z->armor = {}, z->growth = 0;
    setGear(*z, 2, stack("iron_leggings", 0, "[attribute_modifiers=[{type:max_health,id:a,amount:10,operation:add_value,slot:legs},{type:movement_speed,id:b,amount:0.5,operation:add_multiplied_total,slot:legs}]]"));
    mobs.tick(in);
    LCHECK(std::abs(mobs.mobs().front().topHealth() - 30.0f) < 0.01f && std::abs(mobs.mobs().front().gearSpeed - 1.5f) < 0.01f);
    mobs.mobs().front().armor[2].clear();
    setGear(mobs.mobs().front(), 2, {});
    mobs.tick(in);
    LCHECK(mobs.mobs().front().topHealth() == 20.0f && mobs.mobs().front().gearSpeed == 1.0f);

    // A raid without a captain: one of it takes up the banner lying there and leads.
    mobs.clear();
    LCHECK(isOminousBanner(ominousBanner()) && !isOminousBanner(stack("white_banner")));
    MobsHost raid;
    bool lies = true;
    raid.findItem = [&](const std::string& item, double, double, double, double) -> std::optional<std::array<double, 4>> {
        return lies && item == "ominous_banner" ? std::optional<std::array<double, 4>>({3.5, 0.0, 0.5, 7.0}) : std::nullopt;
    };
    raid.grabItem = [&](int) { return lies = false, ominousBanner(); };
    Mobs raiders(raid, 92);
    Mob* p = raiders.spawn("vindicator", 0.5, 0.0, 0.5, true);
    p->inRaid = true;
    in.raidCentre = std::array<double, 3>{0.5, 0.0, 0.5};
    for (int t = 0; t < 200 && lies; ++t) raiders.tick(in);
    LCHECK(!lies && raiders.mobs().front().captain && isOminousBanner(gearStack(raiders.mobs().front(), 0)));
}

// Local difficulty: an old base is harder; and a nautilus opens its own window, a camel sits down.
void smallRules090() {
    Level level = floorLevel();
    MobTick in;
    setFloorTick(in, level);
    in.spawnMobs = in.spawnMonsters = in.playerTargetable = false;
    MobsHost host;
    long long stayed = 0;
    host.inhabited = [&](double x, double) { return x < 0.0 ? stayed : 0LL; };
    Mobs mobs(host, 93);
    in.difficulty = 3;
    mobs.tick(in);
    const float fresh = mobs.effectiveDifficulty(-5.0, 0.0);
    stayed = 3600000;
    LCHECK(std::abs(mobs.effectiveDifficulty(-5.0, 0.0) - (fresh + 3.0f)) < 0.001f && std::abs(mobs.effectiveDifficulty(5.0, 0.0) - fresh) < 0.001f);

    const int n = mobs.spawn("nautilus", 0.5, 0.0, 0.5, true)->id;
    mobs.find(n)->tamed = true;
    LCHECK(mobs.interact(n, "", true) == 8 && mobs.interact(n, "", false) == 6);
    mobs.clear();

    const int c = mobs.spawn("camel", 0.5, 0.0, 0.5, true)->id;
    mobs.find(c)->growth = 0;
    mobs.camelPose(*mobs.find(c), true);
    for (int t = 0; t < 60; ++t) mobs.tick(in);
    LCHECK(mobs.find(c)->camelSits && std::abs(mobs.find(c)->height - 0.945f) < 0.01f);
    mobs.camelPose(*mobs.find(c), false);
    for (int t = 0; t < 60; ++t) mobs.tick(in);
    LCHECK(!mobs.find(c)->camelSits && std::abs(mobs.find(c)->height - 2.375f) < 0.01f);
    mobs.clear();

    // A copper golem left alone for longer than its stage lasts has weathered when it is seen again.
    const int g = mobs.spawn("copper_golem", 0.5, 0.0, 0.5, true)->id;
    in.gameTime = 1000;
    mobs.tick(in);
    LCHECK(mobs.find(g)->weather == 0);
    in.gameTime = 1000 + 560000;
    mobs.tick(in);
    LCHECK(mobs.find(g)->weather == 1);
}

// NaturalSpawner: animals on any ground with light on it, not only a column's top; and the caps are reached in seconds, not minutes.
void naturalSpawnRates() {
    static const std::vector<MobSpawnChoice> cows = {{"cow", 1, 4, 4}}, zombies = {{"zombie", 1, 4, 4}}, bears = {{"polar_bear", 1, 1, 2}};
    Level level = floorLevel();
    for (int x = -32; x < 48; ++x)
        for (int z = -32; z < 48; ++z) level.setBlock(x, 6, z, *blockRegistry().find("stone"));  // (a roof: the ground at 0 is not the top)
    MobTick in;
    setFloorTick(in, level);
    in.renderDistance = 2;
    in.player = {0.5, 27.0, 0.5};
    in.playerTargetable = false;  // (in creative)
    for (int kind = 0; kind < 4; ++kind) {
        MobsHost host;
        host.spawnTable = [kind](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* {
            const std::string_view c = category;
            return kind == 0 ? (c == "creature" ? &cows : nullptr) : kind == 1 ? (c == "monster" ? &zombies : nullptr) : c == "creature" ? &bears : nullptr;
        };
        host.surfaceY = [](int, int) { return 6; };
        host.light = [kind](int, int y, int, int& sky, int& block) { sky = 0, block = kind == 1 || y > 5 ? 0 : 12; };  // (dark on the roof)
        host.blockInTag = [kind](const char* tag, Block) { return std::string_view(tag) == (kind == 0 ? "animals_spawnable_on" : "polar_bears_spawnable_on_alternate"); };
        host.biomeIn = [kind](int, int, int, const char* tag) { return kind == 3 && std::string_view(tag) == "polar_bears_spawn_on_alternate_blocks"; };
        Mobs mobs(host, 95 + static_cast<std::uint64_t>(kind));
        in.spawnMonsters = kind == 1;
        bool under = false;
        for (int t = 0; t < (kind == 1 ? 400 : 24000); ++t) {
            mobs.tick(in);
            for (const Mob& m : mobs.mobs()) under |= m.y < 5.0;
        }
        if (kind == 0) LCHECK(under);
        if (kind == 1) LCHECK(countOf(mobs, "zombie") >= 70 * 25 / 289 - 1);
        if (kind == 1) {
            Mobs none(host, 5);
            MobTick away = in;
            away.spectating = true;
            for (int t = 0; t < 200; ++t) none.tick(away);
            LCHECK(countOf(none, "zombie") == 0);
        }
        if (kind >= 2) LCHECK((countOf(mobs, "polar_bear") > 0) == (kind == 3));  // (ice in a biome that is not theirs is no ground for them)
    }
}

void testMobGaps() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = openFloor(*stone);
    MobTick in;
    in.level = &level;
    in.player = {4.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.dayTime = 6000;
    in.dimension = 1;  // (the Nether: no zombifying)
    in.zombify = false;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    mobGear();
    smallRules090();
    naturalSpawnRates();
    testDesertParchedNeedsSky();
    testMonstersLight();
    testHuskParchedJockey();
    testBatBiomeGroup();
    testHuskEachTriesCamel();
    testBatNeedsNoRoom();
    testZombieBurnsInSun();

    {  // the gold truce: a piglin leaves a player in a golden helmet be, and goes for one without
        MobsHost host;
        Mobs mobs(host, 7);
        Mob* p = mobs.spawn("piglin", 0.5, 0.0, 0.5, true);
        LCHECK(p != nullptr);
        if (p == nullptr) return;
        const int id = p->id;
        MobTick gold = in;
        gold.playerWearsGold = true;
        for (int t = 0; t < 40; ++t) mobs.tick(gold);
        LCHECK(mobs.find(id)->target == 0);
        for (int t = 0; t < 40; ++t) mobs.tick(in);
        LCHECK(mobs.find(id)->target != 0);
        // a blow by the player makes it angry even through the truce, and the piglins near with it
        Mob* other = mobs.spawn("piglin", 2.5, 0.0, 0.5, true);
        LCHECK(other != nullptr);
        const int otherId = other != nullptr ? other->id : 0;
        (void)mobs.hurt(id, 1.0f, in.player[0], in.player[2], 0.4f, true);
        LCHECK(mobs.find(id)->angry == 600 && mobs.find(otherId) != nullptr && mobs.find(otherId)->angry == 600);
    }
    {  // bartering: a gold ingot is admired 119 ticks, then the loot table is rolled
        std::string rolled;
        MobsHost host;
        host.dropLoot = [&](const std::string& table, double, double, double) { rolled = table; };
        Mobs mobs(host, 8);
        Mob* p = mobs.spawn("piglin", 0.5, 0.0, 0.5, true);
        if (p == nullptr) return;
        const int id = p->id;
        p->mainHand = "golden_sword";
        MobTick calm = in;
        calm.playerWearsGold = true;
        LCHECK(mobs.interact(id, "gold_ingot") == 1);
        LCHECK(mobs.find(id)->admire == 119 && mobs.find(id)->offHand == "gold_ingot");
        LCHECK(mobs.interact(id, "gold_ingot") != 1);  // (one at a time)
        for (int t = 0; t < 119; ++t) mobs.tick(calm);
        LCHECK(rolled == "gameplay/piglin_bartering");
        LCHECK(mobs.find(id)->mainHand == "golden_sword" && mobs.find(id)->offHand.empty());
    }
    {  // out of the Nether: a piglin and a hoglin turn after 300 ticks
        MobsHost host;
        Mobs mobs(host, 9);
        mobs.spawn("piglin", 0.5, 0.0, 0.5, true);
        mobs.spawn("hoglin", 0.5, 0.0, 6.5, true);
        MobTick overworld = in;
        overworld.dimension = 0;
        overworld.zombify = true;
        overworld.playerTargetable = false;
        for (int t = 0; t < 300; ++t) mobs.tick(overworld);
        LCHECK(countOf(mobs, "piglin") == 1 && countOf(mobs, "zombified_piglin") == 0);
        mobs.tick(overworld);
        LCHECK(countOf(mobs, "piglin") == 0 && countOf(mobs, "zombified_piglin") == 1 && countOf(mobs, "zoglin") == 1);
    }
    {  // a hoglin beside warped fungus leaves the player be and walks off; without it, it charges
        for (const bool fungus : {false, true}) {
            installBlockRegistry(BlockRegistry::makeMinimal());
            Level level = openFloor(*blockRegistry().find("stone"));
            if (fungus) level.setBlock(2, 0, 0, *blockRegistry().find("warped_fungus"));
            MobsHost host;
            float hurt = 0.0f;
            host.hurtPlayer = [&](float d, double, double, float) { hurt += d; };
            Mobs mobs(host, 14);
            const int id = mobs.spawn("hoglin", 0.5, 0.0, 0.5, true)->id;
            MobTick nether = in;
            nether.level = &level;
            nether.dimension = 1;
            nether.player = {-1.5, 0.0, 0.5};
            nether.playerTargetable = true;
            nether.difficulty = 2;
            for (int t = 0; t < 100; ++t) {
                mobs.tick(nether);
                if (t == 20) hurt = 0.0f;  // (the sensor looks every 20 ticks)
            }
            const Mob* h = mobs.find(id);
            LCHECK(h != nullptr && (hurt > 0.0f) != fungus);
            if (fungus) LCHECK(h->pacified > 0 && h->x < -1.0);
        }
    }
    {  // endermen: one with empty hands takes a holdable block near it, keeps it, and puts it down again on a full block; never with mob_griefing off
        for (const bool griefing : {false, true}) {
            installBlockRegistry(BlockRegistry::makeMinimal());
            const Block stone = *blockRegistry().find("stone"), dirt = *blockRegistry().find("dirt");
            Level level = openFloor(stone);
            const auto lay = [&] {
                for (int x = -14; x <= 14; ++x)
                    for (int z = -14; z <= 14; ++z) level.setBlock(x, 0, z, (x + z) % 3 == 0 ? dirt : Block::Air);
            };
            lay();
            MobsHost host;
            int taken = 0, put = 0;
            host.blockInTag = [&](const char* tag, Block b) { return std::string_view(tag) == "enderman_holdable" && b == dirt; };
            host.setBlock = [&](int x, int y, int z, Block b) { b == Block::Air ? ++taken : ++put, level.setBlock(x, y, z, b); };
            Mobs mobs(host, 21);
            const int id = mobs.spawn("enderman", 0.5, 0.0, 0.5, true)->id;
            MobTick calm = in;
            calm.level = &level;
            calm.playerTargetable = false;
            calm.mobGriefing = griefing;
            for (int t = 0; t < 4000 && taken == 0; ++t) mobs.tick(calm);
            const Mob* e = mobs.find(id);
            LCHECK(e != nullptr && (taken == 1) == griefing && e->carried.isEmpty() != griefing);
            for (int t = 0; griefing && t < 100000 && put == 0; ++t) mobs.tick(calm);
            LCHECK(!griefing || (put == 1 && mobs.find(id)->carried.isEmpty()));
        }
    }
    {  // a piglin walks away from a soul torch, not from a fungus
        for (const char* torch : {"warped_fungus", "soul_torch"}) {
            installBlockRegistry(BlockRegistry::makeMinimal());
            Level level = openFloor(*blockRegistry().find("stone"));
            level.setBlock(2, 0, 0, *blockRegistry().find(torch));
            Mobs mobs(MobsHost{}, 22);
            const int id = mobs.spawn("piglin", 0.5, 0.0, 0.5, true)->id;
            MobTick nether = in;
            nether.level = &level;
            nether.dimension = 1;
            nether.playerTargetable = false;
            bool sensed = false;
            for (int t = 0; t < 100; ++t) {
                mobs.tick(nether);
                sensed = sensed || mobs.find(id)->repellent.has_value();  // (it forgets it again once it is out of range)
            }
            const Mob* p = mobs.find(id);
            const bool soul = std::string_view(torch) == "soul_torch";
            LCHECK(p != nullptr && sensed == soul && (!soul || p->x < -2.0));
        }
    }
    {  // a brown mooshroom keeps the stew of the flower it is given for the next bowl, takes no second one, and is plain again after
        installBlockRegistry(BlockRegistry::makeMinimal());
        MobsHost host;
        const auto stew = itemRegistry().find("stone");  // (any item does for the stew here)
        host.stewOf = [&](const std::string& flower) { return flower == "poppy" && stew ? ItemStack(*stew, 1) : ItemStack(); };
        Mobs mobs(host, 23);
        Mob* m = mobs.spawn("mooshroom", 0.5, 0.0, 0.5, true);
        const int id = m->id;
        m->variant = "red";
        LCHECK(mobs.interact(id, "poppy", false) == 0);
        mobs.find(id)->variant = "brown";
        LCHECK(mobs.interact(id, "bowl", false) == 11);
        if (stew) {
            LCHECK(mobs.interact(id, "poppy", false) == 1 && !mobs.find(id)->carried.isEmpty());
            LCHECK(mobs.interact(id, "poppy", false) == 0 && mobs.interact(id, "bowl", false) == 13);
        }
    }
    {  // copper golems: a stage at a time, held by wax, scraped by an axe or lightning, and a statue once oxidized
        installBlockRegistry(BlockRegistry::makeMinimal());
        Level level = openFloor(*blockRegistry().find("stone"));
        MobsHost host;
        Block placed = Block::Air;
        host.setBlock = [&](int, int, int, Block b) { placed = b; };
        Mobs mobs(host, 15);
        const int id = mobs.spawn("copper_golem", 0.5, 0.0, 0.5, true)->id;
        MobTick calm = in;
        calm.level = &level;
        mobs.tick(calm);
        LCHECK(mobs.find(id)->weather == 0 && mobs.find(id)->weatherTicks >= 504000 && mobs.find(id)->weatherTicks <= 552000);
        mobs.find(id)->weatherTicks = 1;
        mobs.tick(calm);
        LCHECK(mobs.find(id)->weather == 1);
        LCHECK(mobs.interact(id, "honeycomb") == 1 && mobs.interact(id, "honeycomb") == 0);
        LCHECK(mobs.interact(id, "iron_axe") == 3 && mobs.find(id)->weather == 1);  // (the wax first)
        LCHECK(mobs.interact(id, "iron_axe") == 3 && mobs.find(id)->weather == 0);
        mobs.find(id)->weather = 2;
        mobs.thunderHit(0.5, 0.0, 0.5, 2);
        LCHECK(mobs.find(id)->weather == 1);
        mobs.find(id)->weather = 3;
        mobs.find(id)->weatherTicks = 0;
        mobs.find(id)->health = 10.0f;
        for (int t = 0; t < 4000 && mobs.find(id) != nullptr; ++t) mobs.tick(calm);
        LCHECK(mobs.find(id) == nullptr && blockRegistry().type(placed).name == "oxidized_copper_golem_statue");
    }
    {  // a drowned with a trident now and then comes on a zombie nautilus, and each knows of the other
        MobsHost riders;
        static const std::vector<MobSpawnChoice> drowned = {{"drowned", 1, 1, 1}};
        riders.spawnTable = [](const char* category, int, int, int) -> const std::vector<MobSpawnChoice>* { return std::string_view(category) == "monster" ? &drowned : nullptr; };
        riders.light = [](int, int, int, int& sky, int& block) { sky = block = 0; };
        bool river = false;
        riders.biomeIn = [&](int, int, int, const char* tag) { return river && std::string_view(tag) == "more_frequent_drowned_spawns"; };
        installBlockRegistry(BlockRegistry::makeMinimal());
        Level sea = openFloor(*blockRegistry().find("stone"));
        for (int x = -32; x < 48; ++x)
            for (int y = 0; y <= 8; ++y)
                for (int z = -32; z < 48; ++z) sea.setBlock(x, y, z, *blockRegistry().find("water"));
        MobTick deep;
        setFloorTick(deep, sea);
        deep.renderDistance = 2;
        deep.player = {0.5, 120.0, 0.5};
        Mobs mobs(riders, 77);
        for (const bool inRiver : {false, true}) {  // (only one that comes by itself, and not in a river)
            river = inRiver;
            int mounted = 0, all = 0;
            for (int i = 0; i < 3000 && all < 500; ++i) {
                mobs.clear();
                mobs.tick(deep);
                for (const Mob& d : mobs.mobs()) {
                    if (std::string_view(d.species->id) != "drowned") continue;
                    ++all;
                    LCHECK(d.y >= 0.0 && d.y < 9.0);  // (in the water)
                    if (d.vehicle == 0) continue;
                    const Mob* under = mobs.find(d.vehicle);
                    LCHECK(under != nullptr && under->passenger == d.id && std::string_view(under->species->id) == "zombie_nautilus");
                    ++mounted;
                }
            }
            LCHECK(all >= 200 && (inRiver ? mounted == 0 : mounted > 0 && mounted < 60));
        }
        mobs.clear();
        for (int i = 0; i < 200; ++i) LCHECK(mobs.spawn("drowned", 0.5, 2.0, 0.5, true)->vehicle == 0);
    }
    {  // a nautilus charges whoever hurt it, is tamed with pufferfish, then saddled, ridden and dashed
        installBlockRegistry(BlockRegistry::makeMinimal());
        Level level = openFloor(*blockRegistry().find("stone"));
        for (int x = -8; x <= 8; ++x)
            for (int y = 0; y <= 6; ++y)
                for (int z = -8; z <= 8; ++z) level.setBlock(x, y, z, *blockRegistry().find("water"));
        MobsHost host;
        float taken = 0.0f;
        host.hurtPlayer = [&](float d, double, double, float) { taken += d; };
        Mobs mobs(host, 16);
        const int id = mobs.spawn("nautilus", 0.5, 2.0, 0.5, true)->id;
        MobTick swim = in;
        swim.level = &level;
        swim.player = {4.5, 2.0, 0.5};
        swim.playerTargetable = true;
        swim.difficulty = 2;
        for (int t = 0; t < 40; ++t) mobs.tick(swim);
        LCHECK(taken == 0.0f);
        (void)mobs.hurt(id, 1.0f, swim.player[0], swim.player[2], 0.0f, true);
        for (int t = 0; t < 300 && taken == 0.0f; ++t) mobs.tick(swim);
        LCHECK(taken == 3.0f);
        LCHECK(mobs.interact(id, "saddle") == 0);
        for (int i = 0; i < 100 && !mobs.find(id)->tamed; ++i) LCHECK(mobs.interact(id, "pufferfish_bucket") == 10);
        LCHECK(mobs.find(id)->tamed && mobs.interact(id, "saddle") == 1 && mobs.interact(id, "") == 6);
        Mob* n = mobs.find(id);
        n->x = 0.5, n->y = 2.0, n->z = 0.5, n->vx = n->vy = n->vz = 0.0;
        MobTick ride = swim;
        ride.mount = id;
        ride.playerYaw = 0.0f, ride.playerPitch = 0.0f;
        ride.mountForward = 1.0f;
        for (int t = 0; t < 10; ++t) mobs.tick(ride);
        LCHECK(mobs.find(id)->z > 1.0);
        ride.mountJump = 1.0f;
        mobs.tick(ride);
        LCHECK(mobs.find(id)->dashCooldown > 0 && mobs.find(id)->vz > 0.8);
        LCHECK(mobs.interact(id, "shears") == 3 && !mobs.find(id)->saddled);
    }
    {  // a spawner's own settings: the delays and counts, the next mob by weight, the light it asks for
        NbtTag data = parseSnbt("{MinSpawnDelay:10s,MaxSpawnDelay:20s,SpawnCount:7s,SpawnPotentials:[{weight:1,data:{entity:{id:\"minecraft:pig\"}}},"
                                "{weight:3,data:{entity:{id:\"minecraft:cow\"},custom_spawn_rules:{block_light_limit:[0,7],sky_light_limit:{min_inclusive:2,max_inclusive:15}}}}]}").value();
        const SpawnerRules r = spawnerRules(data);
        LCHECK(r.minDelay == 10 && r.maxDelay == 20 && r.count == 7 && r.maxNearby == 6 && r.playerRange == 16 && r.range == 4);
        nextSpawnerMob(data, 0.1f);
        LCHECK(spawnerMob(data) == "pig" && !spawnerLightAllows(data, 0, 0));
        nextSpawnerMob(data, 0.3f);
        LCHECK(spawnerMob(data) == "cow" && spawnerLightAllows(data, 5, 7) == true && spawnerLightAllows(data, 5, 8) == false && spawnerLightAllows(data, 1, 0) == false);
    }
    {  // potent sulfur: its state from the water above and what is below, and where its gas comes out
        LCHECK(geyserState("wet", false, "magma_block", false) == "dry" && geyserState("dry", true, "stone", false) == "wet");
        LCHECK(geyserState("wet", true, "magma_block", false) == "dormant" && geyserState("erupting", true, "magma_block", false) == "erupting");
        LCHECK(geyserState("wet", true, "lava", false) == "continuous" && geyserState("wet", true, "lava", true) == "wet");
        const auto water = [](int dy) { return dy <= 2; };
        LCHECK(geyserSource(water, [](int) { return true; }) == 3);
        LCHECK(geyserSource(water, [](int dy) { return dy < 3; }) == 0);        // (a lid on it)
        LCHECK(geyserSource([](int) { return true; }, [](int) { return true; }) == 0);  // (too deep)
    }
    {  // a trident thrown hard says so when it hits a block (it breaks pointed dripstone); an arrow does not
        installBlockRegistry(BlockRegistry::makeMinimal());
        Level level = openFloor(*blockRegistry().find("stone"));
        MobsHost host;
        std::vector<bool> fast;
        host.shotHitBlock = [&](Projectile::Kind, int, int, int, const std::array<double, 3>&, const std::array<double, 3>&, bool t, bool) { fast.push_back(t); };
        Mobs mobs(host, 16);
        MobTick tick = in;
        tick.level = &level;
        mobs.shoot(Projectile::Kind::Arrow, 0.5, 2.5, 0.5, 0.0, -1.5, 0.0, 2.0f, 0);
        mobs.shoot(Projectile::Kind::Arrow, 2.5, 2.5, 0.5, 0.0, -1.5, 0.0, 8.0f, 0);
        mobs.lastShot().item = ItemStack(static_cast<Item>(7), 1);  // (any item: only a trident is shot with one)
        for (int t = 0; t < 10; ++t) mobs.tick(tick);
        LCHECK(fast.size() == 2 && !fast[0] && fast[1]);
    }
    {  // lightning: a creeper is charged, a pig turns into a zombified piglin
        MobsHost host;
        Mobs mobs(host, 10);
        const int creeper = mobs.spawn("creeper", 0.5, 0.0, 0.5, true)->id;
        const int pig = mobs.spawn("pig", 1.5, 0.0, 0.5, true)->id;
        mobs.thunderHit(1.0, 0.0, 0.5, 2);
        LCHECK(mobs.find(creeper)->charged);
        LCHECK(std::string_view(mobs.find(pig)->species->id) == "zombified_piglin" && mobs.find(pig)->mainHand == "golden_sword");
    }
    {  // sheep: a dye colours the wool, once
        MobsHost host;
        Mobs mobs(host, 11);
        Mob* s = mobs.spawn("sheep", 0.5, 0.0, 0.5, true);
        if (s == nullptr) return;
        const int id = s->id;
        s->color = 0;
        LCHECK(mobs.interact(id, "blue_dye") == 1 && mobs.find(id)->color == 11);
        LCHECK(mobs.interact(id, "blue_dye") != 1);
    }
    {  // an evoker casting at a villager puts fangs between them, which snap and bite it
        MobsHost host;
        Mobs mobs(host, 12);
        mobs.spawn("evoker", 0.5, 0.0, 0.5, true);
        const int villager = mobs.spawn("villager", 6.5, 0.0, 0.5, true)->id;
        mobs.find(villager)->noAi = true;  // (it stays put: a villager runs from an evoker)
        MobTick quiet = in;
        quiet.playerTargetable = false;
        bool fangs = false;
        float before = mobs.find(villager)->health;
        for (int t = 0; t < 300 && !fangs; ++t) {
            mobs.tick(quiet);
            fangs = countOf(mobs, "evoker_fangs") > 0;
        }
        LCHECK(fangs);
        for (int t = 0; t < 40; ++t) mobs.tick(quiet);
        const Mob* v = mobs.find(villager);
        LCHECK(v == nullptr || v->dead() || v->health < before);
    }
    {  // a shulker opens wide to fight and is armoured while shut
        MobsHost host;
        Mobs mobs(host, 13);
        const int shut = mobs.spawn("shulker", 20.5, 0.0, 20.5, true)->id;
        const int open = mobs.spawn("shulker", 0.5, 0.0, 0.5, true)->id;
        for (int t = 0; t < 5; ++t) mobs.tick(in);
        LCHECK(mobs.find(open)->peekTarget == 100);
        mobs.find(shut)->peekTarget = 0;
        const float a0 = mobs.find(shut)->health, b0 = mobs.find(open)->health;
        (void)mobs.hurt(shut, 6.0f, 0.0, 0.0, 0.0f, false);
        (void)mobs.hurt(open, 6.0f, 0.0, 0.0, 0.0f, false);
        LCHECK(a0 - mobs.find(shut)->health < b0 - mobs.find(open)->health);
    }
    {  // a thrown wind charge bursts just above the floor it hits, and hurts a mob by 1; a bottle o' enchanting gives 3 to 11 experience
        MobsHost host;
        int bursts = 0, xp = 0;
        double burstY = -100.0;
        host.windBurst = [&](double, double y, double, bool thrown) {
            bursts += thrown ? 1 : 0;
            burstY = y;
        };
        host.dropExperience = [&](int points, double, double, double) { xp += points; };
        Mobs mobs(host, 14);
        MobTick quiet = in;
        quiet.playerTargetable = false;
        mobs.shoot(Projectile::Kind::WindCharge, 10.5, 3.0, 10.5, 0.0, -1.5, 0.0, 0.0f, -1);
        mobs.shoot(Projectile::Kind::XpBottle, 20.5, 3.0, 10.5, 0.0, -0.7, 0.0, 0.0f, -1);
        for (int t = 0; t < 20; ++t) mobs.tick(quiet);
        LCHECK(bursts == 1 && burstY > 0.0 && burstY < 0.5);
        LCHECK(xp >= 3 && xp <= 11);
        Mob* cow = mobs.spawn("cow", 0.5, 0.0, 0.5, true);
        const int id = cow != nullptr ? cow->id : 0;
        const float before = cow != nullptr ? cow->health : 0.0f;
        mobs.shoot(Projectile::Kind::WindCharge, -2.5, 0.7, 0.5, 1.5, 0.0, 0.0, 0.0f, -1);
        for (int t = 0; t < 10; ++t) mobs.tick(quiet);
        LCHECK(bursts == 2 && mobs.find(id) != nullptr && mobs.find(id)->health == before - 1.0f);
    }
    {  // a cushion: fits on a floor and not in the air, is sat on, stays while its floor does, and one hit breaks it
        LCHECK(cushionFits(level, 0, 0.0, 0, true) && !cushionFits(level, 0, 3.0, 0, true));
        MobsHost host;
        int broken = 0;
        host.cushionBroken = [&](const Mob&, bool byPlayer) { broken += byPlayer ? 1 : 100; };
        Mobs mobs(host, 15);
        Mob* c = mobs.spawn("red_cushion", 0.5, 0.0, 0.5, true);
        LCHECK(c != nullptr);
        if (c == nullptr) return;
        const int id = c->id;
        MobTick quiet = in;
        quiet.playerTargetable = false;
        for (int t = 0; t < 250; ++t) mobs.tick(quiet);
        LCHECK(mobs.find(id) != nullptr && broken == 0);
        LCHECK(mobs.interact(id, "") == 6);
        LCHECK(mobs.hurt(id, 1.0f, 3.0, 0.5, 0.4f, true) && broken == 1);
        mobs.tick(quiet);
        LCHECK(countOf(mobs, "red_cushion") == 0);
        LCHECK(mobs.spawn("red_cushion", 0.5, 5.0, 0.5, true) != nullptr);  // (nothing under it: it drops at its next look)
        for (int t = 0; t < 120; ++t) mobs.tick(quiet);
        LCHECK(broken == 101 && countOf(mobs, "red_cushion") == 0);
    }
    // ConduitBlockEntity.updateShape: all 42 ring positions are frames; a plane of 16 is the minimum; one ring cell short is 15; a gap in the water stops it.
    const auto all = [](int, int, int) { return true; };
    LCHECK(conduitFrameCount(all, all) == 42);
    LCHECK(conduitFrameCount(all, [](int dx, int, int) { return dx == 0; }) == 16);
    LCHECK(conduitFrameCount(all, [](int dx, int dy, int dz) { return dx == 0 && !(dy == 2 && dz == 2); }) == 15);
    LCHECK(conduitFrameCount([](int dx, int dy, int dz) { return !(dx == 1 && dy == 1 && dz == 1); }, all) == 0);
    {  // a mace smash (MaceItem: 4 a block to 3 blocks, 2 to 8, then 1, plus Density 0.5 a level a block) and Breach (0.15 a level off the armour share)
        LCHECK(std::abs(maceSmashDamage(2.0, 0) - 8.0f) < 1e-5f && std::abs(maceSmashDamage(5.0, 0) - 16.0f) < 1e-5f);
        LCHECK(std::abs(maceSmashDamage(10.0, 0) - 24.0f) < 1e-5f && std::abs(maceSmashDamage(2.0, 2) - 10.0f) < 1e-5f);
        LCHECK(std::abs(armorEffectiveness(10.0f, 0) - 0.4f) < 1e-5f && std::abs(armorEffectiveness(10.0f, 2) - 0.1f) < 1e-5f);
        LCHECK(armorEffectiveness(5.0f, 4) == 0.0f);  // (clamped: Breach cannot take armour below nothing)
    }
    {  // an armor stand: a first blow wobbles it, a second within five ticks breaks it and drops the stand and its chestplate; a creative blow drops nothing
        MobsHost host;
        std::vector<std::string> dropped;
        host.dropItem = [&](ItemStack stack, double, double, double) { dropped.push_back(stack.type().name); };
        Mobs mobs(host, 17);
        Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
        LCHECK(s != nullptr);
        if (s == nullptr) return;
        const int id = s->id;
        s->armor[1] = "iron_chestplate";
        LCHECK(mobs.hitStand(id, false) && !mobs.find(id)->dead() && dropped.empty());
        mobs.find(id)->age += 10;  // (ten ticks on: the next blow only wobbles it again)
        LCHECK(mobs.hitStand(id, false) && !mobs.find(id)->dead() && dropped.empty());
        LCHECK(mobs.hitStand(id, false) && mobs.find(id)->dead() && mobs.find(id)->armor[1].empty());
        LCHECK(!mobs.hitStand(id, false));  // (a broken stand takes no more blows)
        const bool gear = itemRegistry().find("armor_stand") && itemRegistry().find("iron_chestplate");
        LCHECK(!gear || (dropped.size() == 2 && dropped[0] == "armor_stand" && dropped[1] == "iron_chestplate"));
        Mob* c = mobs.spawn("armor_stand", 3.5, 0.0, 0.5, true);
        LCHECK(c != nullptr);
        if (c == nullptr) return;
        dropped.clear();
        LCHECK(mobs.hitStand(c->id, true) && mobs.find(c->id)->dead() && dropped.empty());
    }
    {  // chorus fruit's random spot (findRandomTeleportSpot): air at feet and head over a full block, within 8 cells, the spot varies
        std::mt19937 rng(7);
        int found = 0, moved = 0;
        for (int i = 0; i < 200; ++i) {
            const auto spot = findRandomTeleportSpot(level, 8.5, 0.0, 8.5, 8, rng);
            if (!spot) continue;
            ++found;
            LCHECK((*spot)[1] == 0.0);  // (the floor's top is the only height with air at feet and head and stone under)
            LCHECK(std::abs((*spot)[0] - 8.5) <= 8.0 && std::abs((*spot)[2] - 8.5) <= 8.0);
            moved += (*spot)[0] != 8.5 || (*spot)[2] != 8.5 ? 1 : 0;
        }
        LCHECK(found > 60 && moved > 0);  // (16 tries each: about 62 in 100 of them find a spot)
        Level solid;  // stone all the way up: no air at the feet anywhere
        for (int cz = -2; cz <= 2; ++cz) {
            for (int cx = -2; cx <= 2; ++cx) {
                auto chunk = std::make_shared<Chunk>();
                for (auto& section : chunk->sections) section = uniformSection(*stone);
                solid.putChunk({cx, cz}, chunk);
            }
        }
        LCHECK(!findRandomTeleportSpot(solid, 8.5, 0.0, 8.5, 8, rng).has_value());
    }
    {  // an armor stand: a blast in reach breaks it at once, dropping it and its gear; one out of reach stands; a stand spawned in the air falls onto the floor; a live mob in its box blocks a placement
        std::vector<std::string> dropped;
        MobsHost host;
        host.dropItem = [&](ItemStack stack, double, double, double) { dropped.push_back(stack.type().name); };
        Mobs mobs(host, 19);
        Mob* s = mobs.spawn("armor_stand", 0.5, 0.0, 0.5, true);
        Mob* far = mobs.spawn("armor_stand", 9.5, 0.0, 9.5, true);
        LCHECK(s != nullptr && far != nullptr);
        if (s == nullptr || far == nullptr) return;
        const int id = s->id, farId = far->id;
        s->armor[1] = "iron_chestplate";
        mobs.explosion(0.5, 0.5, 0.5, 2.0f, [](const Aabb&) { return 1.0f; });
        LCHECK(mobs.find(id)->dead() && !mobs.find(farId)->dead());
        const bool gear = itemRegistry().find("armor_stand") && itemRegistry().find("iron_chestplate");
        LCHECK(!gear || (dropped.size() == 2 && dropped[0] == "armor_stand" && dropped[1] == "iron_chestplate"));
        Mob* air = mobs.spawn("armor_stand", 3.5, 5.0, 0.5, true);
        LCHECK(air != nullptr);
        if (air == nullptr) return;
        const int airId = air->id;
        for (int t = 0; t < 80; ++t) mobs.tick(in);
        LCHECK(!mobs.find(airId)->dead() && std::abs(mobs.find(airId)->y) < 1.0e-6);
        Mob* zombie = mobs.spawn("zombie", 3.5, 0.0, 3.5, true);
        LCHECK(zombie != nullptr);
        if (zombie == nullptr) return;
        const Aabb room = {3.25, 0.0, 3.25, 3.75, 1.975, 3.75};
        LCHECK(mobs.occupied(room) && !mobs.occupied({6.25, 0.0, 6.25, 6.75, 1.975, 6.75}));
        // Frost Walker's cell test: a block the mob only touches (the one under its feet) is not in the way; the block it stands in is.
        LCHECK(!mobs.occupied({3.0, -1.0, 3.0, 4.0, 0.0, 4.0}) && mobs.occupied({3.0, 0.0, 3.0, 4.0, 1.0, 4.0}));
        zombie->health = 0.0f;  // (a dead mob is no obstacle)
        LCHECK(!mobs.occupied(room));
    }
    {  // a bat: it hangs under a block until a player comes near, then flies off; in the light no bat spawns, in the dark some do
        Level roof = openFloor(*stone);
        for (int x = -8; x <= 8; ++x) {  // (a stone ceiling over the bat's ground, one block up)
            for (int z = -8; z <= 8; ++z) roof.setBlock(x, 2, z, *stone);
        }
        MobTick under = in;
        under.level = &roof;
        under.player = {20.5, 0.0, 0.5};
        under.dimension = 0;
        MobsHost host;
        Mobs mobs(host, 18);
        Mob* b = mobs.spawn("bat", 0.5, 1.0, 0.5, true);
        LCHECK(b != nullptr);
        if (b == nullptr) return;
        const int id = b->id;
        for (int t = 0; t < 3000 && !mobs.find(id)->resting; ++t) mobs.tick(under);
        LCHECK(mobs.find(id)->resting);
        LCHECK(std::abs(mobs.find(id)->y - (2.0 - static_cast<double>(mobs.find(id)->height))) < 1.0e-6);  // hung: the top at the ceiling
        MobTick close = under;
        close.player = {mobs.find(id)->x + 2.0, 1.0, mobs.find(id)->z};  // two blocks off
        mobs.tick(close);
        LCHECK(!mobs.find(id)->resting);
    }
    {  // bats in the dark spawn under the surface, over stone; a bright cave gets none
        MobTick cave = in;
        cave.spawnMobs = true;
        cave.dimension = 0;
        cave.player = {-30.5, 0.0, 0.5};
        cave.playerTargetable = false;
        MobsHost lit;
        lit.light = [](int, int, int, int& sky, int& block) { sky = 15; block = 15; };
        Mobs litMobs(lit, 19);
        for (int t = 0; t < 400; ++t) litMobs.tick(cave);
        LCHECK(countOf(litMobs, "bat") == 0);
        MobsHost dark;
        dark.light = [](int, int, int, int& sky, int& block) { sky = 0, block = 0; };
        dark.surfaceY = [](int, int) { return 1; };  // (the one air block over the stone floor is the only spot a bat takes)
        Mobs darkMobs(dark, 20);
        for (int t = 0; t < 6000; ++t) darkMobs.tick(cave);
        LCHECK(countOf(darkMobs, "bat") > 0);
    }
    checkSpearStabOnHeldUse();
    checkSpearStabMultiTarget();
    checkSpearStabBehindWall();
    checkSpearLungeDash();
    {  // a spear's charge: an iron one is charged at 12 ticks of use held, not at 11; a netherite one at 8
        LCHECK(!spearCharged(11, "iron_spear") && spearCharged(12, "iron_spear"));
        LCHECK(spearCharged(8, "netherite_spear") && !spearCharged(7, "netherite_spear"));
    }
    {  // the camel husk rides as a camel does (untamed, with the camel's speed and jump) and is hostile; the parched is a skeleton that shoots
        MobsHost host;
        Mobs mobs(host, 23);
        Mob* h = mobs.spawn("camel_husk", 0.5, 0.0, 0.5, true);
        LCHECK(h != nullptr);
        if (h == nullptr) return;
        LCHECK(h->species->kind == MobKind::Hostile && h->horseTamed && h->rideSpeed == 0.09f && h->rideJump == 0.42f);
        Mob* p = mobs.spawn("parched", 3.5, 0.0, 0.5, true);
        LCHECK(p != nullptr);
        if (p == nullptr) return;
        LCHECK(p->species->kind == MobKind::Hostile && (p->species->traits & kMobArcher) != 0);
    }
    {  // a copper golem strolls about with nothing to fight: it is still alive and has walked off its spot after 300 ticks
        MobsHost host;
        Mobs mobs(host, 21);
        Mob* g = mobs.spawn("copper_golem", 0.5, 0.0, 0.5, true);
        LCHECK(g != nullptr);
        if (g == nullptr) return;
        const int id = g->id;
        for (int t = 0; t < 300; ++t) mobs.tick(in);
        LCHECK(mobs.find(id) != nullptr && !mobs.find(id)->dead());
        LCHECK(mobs.find(id) != nullptr && std::abs(mobs.find(id)->x - 0.5) + std::abs(mobs.find(id)->z - 0.5) > 0.5);
    }
    {  // a sulfur cube: a grown one (4 health a size) is tempted by a slime ball and hops at the player, and never hurts; a slime of the same size does
        int hurts = 0;
        MobsHost host;
        host.hurtPlayer = [&](float, double, double, float) { ++hurts; };
        Mobs mobs(host, 18);
        Mob* cube = mobs.spawn("sulfur_cube", 0.5, 0.0, 0.5, true);
        LCHECK(cube != nullptr);
        if (cube == nullptr) return;
        const int cubeId = cube->id;
        LCHECK(cube->size == 2 && cube->health == 8.0f);
        MobTick holding = in;
        holding.playerHolding = "slime_ball";
        for (int t = 0; t < 200; ++t) mobs.tick(holding);
        LCHECK(mobs.find(cubeId)->target != 0 && hurts == 0);
        Mobs slimes(host, 19);
        hurts = 0;
        Mob* slime = slimes.spawn("slime", 0.5, 0.0, 0.5, true);
        LCHECK(slime != nullptr);
        if (slime == nullptr) return;
        slimes.resize(slime->id, 2);
        for (int t = 0; t < 200; ++t) slimes.tick(in);
        LCHECK(hurts > 0);  // (the control: the same tick hurts a slime)
    }
    fireballSpeedsUp();
    testCopperGolemTransport();
    testCopperGolemFullChest();
    testCopperGolemChestSearch();
    standArms();
    standHands();
    standFire();
    standSwap();
    standFireDrop();
    standSave();
    sulfurCubeSwallowsItem();
    sulfurCubeShearPause();
    sulfurCubeFuseExplodes();
    sulfurCubeBucket();
    sulfurCubeBabies();
    sulfurCubeRolls();
    mobVoices();
    smallRules264();
    smallRules012();
}

// The lead's curve (LeashFeatureRenderer, a lead that is slack): level leads are straight, and a lead up or down 2 blocks dips below its chord.
void testLeashDrop() {
    const auto approx = [](double a, double b) { return std::abs(a - b) < 1e-9; };
    LCHECK(approx(Particles::Rope::drop(0.0, 0.25), 0.0) && approx(Particles::Rope::drop(0.0, 0.5), 0.0));
    LCHECK(approx(Particles::Rope::drop(2.0, 0.0), 0.0) && approx(Particles::Rope::drop(2.0, 1.0), 2.0));
    LCHECK(approx(Particles::Rope::drop(2.0, 0.5), 0.5));  // chord 1.0: 0.5 below it
    LCHECK(approx(Particles::Rope::drop(-2.0, 0.0), 0.0) && approx(Particles::Rope::drop(-2.0, 1.0), -2.0));
    LCHECK(approx(Particles::Rope::drop(-2.0, 0.5), -1.5));  // chord -1.0: 0.5 below it
}
