// The horse family (world/mob.cpp): the riding jump bar, foals' stats from their parents, feeding (temper, love), a horse and a donkey
// making a mule, chests and the llama's strength, the jump of the bar's strength, the save, and a llama spitting at a wolf.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <memory>
#include <string_view>

namespace {

using namespace falcon;

Level grassFloor(Block stone) {  // chunks -2..2 of stone below y = 0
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

MobTick quietTick(const Level& level) {
    MobTick in;
    in.level = &level;
    in.player = {60.5, 0.0, 60.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;
    in.daylightBurns = false;
    return in;
}

}  // namespace

void testHorses() {
    // LocalPlayer.aiStep: five ticks held give 0.4 + 0.4 x 50 / 90; ten or more a full jump; the bar empties 10 ticks after.
    RidingJump bar;
    LCHECK(bar.tick(true) == 0.0f);
    for (int i = 0; i < 5; ++i) LCHECK(bar.tick(true) == 0.0f);
    LCHECK(std::abs(bar.tick(false) - (0.4f + 0.4f * 50.0f / 90.0f)) < 1e-4f);
    for (int i = 0; i < 10; ++i) (void)bar.tick(false);
    LCHECK(bar.scale == 0.0f);
    (void)bar.tick(true);
    for (int i = 0; i < 9; ++i) (void)bar.tick(true);
    LCHECK(bar.tick(false) == 1.0f);

    // createOffspringAttribute: the middle with average rolls; past the top it folds back.
    LCHECK(std::abs(horseOffspring(20.0, 24.0, 15.0, 30.0, {0.5, 0.5, 0.5}) - 22.0) < 1e-9);
    LCHECK(std::abs(horseOffspring(30.0, 30.0, 15.0, 30.0, {1.0, 1.0, 1.0}) - 27.75) < 1e-9);

    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level = grassFloor(*stone);
    Mobs mobs(MobsHost{}, 31);

    // Feeding: sugar gives a wild horse temper; anything else in hand makes it mad; a golden apple puts a tamed adult in love.
    Mob* wild = mobs.spawn("horse", 0.5, 0.0, 0.5, true);
    LCHECK(wild != nullptr && wild->maxHealth >= 15.0f && wild->maxHealth <= 30.0f && wild->health == wild->maxHealth);
    if (wild == nullptr) return;
    const int iw = wild->id;
    LCHECK(mobs.interact(iw, "sugar") == 1 && mobs.find(iw)->temper == 3);
    LCHECK(mobs.interact(iw, "stick") == 5);
    LCHECK(mobs.interact(iw, "") == 6);
    LCHECK(mobs.interact(iw, "golden_apple") == 1 && mobs.find(iw)->inLove == 0 && mobs.find(iw)->temper == 13);  // (untamed: no love)
    mobs.find(iw)->horseTamed = true;
    LCHECK(mobs.interact(iw, "golden_apple") == 1 && mobs.find(iw)->inLove == 600);
    LCHECK(mobs.interact(iw, "", true) == 8);  // (sneaking: the inventory)

    // A horse and a donkey, tamed and in love side by side, make a mule with stats between 15..30 health.
    Mob* donkey = mobs.spawn("donkey", 1.5, 0.0, 0.5, true);
    LCHECK(donkey != nullptr);
    if (donkey == nullptr) return;
    donkey->horseTamed = true;
    donkey->inLove = 600;
    MobTick in = quietTick(level);
    Mob* mule = nullptr;
    for (int t = 0; t < 300 && mule == nullptr; ++t) {
        mobs.tick(in);
        for (Mob& m : mobs.mobs()) {
            if (std::string_view(m.species->id) == "mule") mule = &m;
        }
    }
    LCHECK(mule != nullptr && mule->growth < 0 && mule->maxHealth >= 15.0f && mule->maxHealth <= 30.0f && mule->rideJump > 0.3f);

    // A llama: strength 1..5; a chest on a tamed one gives 3 rows of its strength; it bucks against a temper of 30 at most.
    Mob* llama = mobs.spawn("llama", 10.5, 0.0, 10.5, true);
    LCHECK(llama != nullptr && llama->strength >= 1 && llama->strength <= 5 && llama->coat >= 0 && llama->coat <= 3);
    if (llama == nullptr) return;
    const int il = llama->id;
    LCHECK(mobs.interact(il, "chest") == 5);  // (untamed: mad)
    mobs.find(il)->horseTamed = true;
    LCHECK(mobs.interact(il, "chest") == 1 && mobs.find(il)->chested && horseColumns(*mobs.find(il)) == mobs.find(il)->strength);
    LCHECK(mobs.interact(il, "saddle") == 6);  // (no saddle on a llama: the player gets on)

    // The jump: a tamed, saddled horse on the ground leaps its jump strength times the released bar.
    Mob* rider = mobs.spawn("horse", -10.5, 0.0, -10.5, true);
    LCHECK(rider != nullptr);
    if (rider == nullptr) return;
    const int ir = rider->id;
    rider->horseTamed = rider->saddled = true;
    rider->rideJump = 0.8f;
    in.mount = ir;
    for (int t = 0; t < 5; ++t) mobs.tick(in);
    LCHECK(mobs.find(ir)->onGround);
    in.mountJump = 0.5f;
    mobs.tick(in);
    in.mountJump = 0.0f;
    LCHECK(mobs.find(ir)->y > 0.2 && mobs.find(ir)->jumpPending == 0.0f);
    in.mount = 0;

    // The save keeps the chest, the coat, the strength and the top health.
    const float top = mobs.find(il)->maxHealth;
    const int strength = mobs.find(il)->strength;
    Mobs loaded(MobsHost{}, 32);
    loaded.fromNbt(mobs.toNbt());
    const Mob* back = nullptr;
    for (const Mob& m : loaded.mobs()) {
        if (std::string_view(m.species->id) == "llama") back = &m;
    }
    LCHECK(back != nullptr && back->chested && back->cartItems && back->strength == strength && back->maxHealth == top && back->horseTamed);

    // A llama spits at a wild wolf near it.
    Mobs spitting(MobsHost{}, 33);
    Mob* l2 = spitting.spawn("llama", 0.5, 0.0, 0.5, true);
    Mob* wolf = spitting.spawn("wolf", 0.5, 0.0, 6.5, true);
    LCHECK(l2 != nullptr && wolf != nullptr);
    if (l2 == nullptr || wolf == nullptr) return;
    const int iwolf = wolf->id;
    const float before = wolf->health;
    bool spat = false;
    for (int t = 0; t < 120; ++t) {
        spitting.tick(in);
        for (const Projectile& p : spitting.projectiles()) spat = spat || p.kind == Projectile::Kind::LlamaSpit;
    }
    const Mob* w = spitting.find(iwolf);
    LCHECK(spat && (w == nullptr || w->health < before));
}
