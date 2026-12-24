#include "test_logic.hpp"

#include "falcon/world/block_entity_anim.hpp"

#include <cmath>

using namespace falcon;

// Chest and shulker lids (ChestLidController), the bell's swing and resonance (BellBlockEntity), the pot's wobble (DecoratedPotRenderer).
void testBlockEntityAnims() {
    const auto near = [](double a, double b) { return std::abs(a - b) < 1e-5; };
    LidAnim lid;
    LCHECK(lid.still());
    lid.open = true;
    for (int i = 0; i < 3; ++i) lid.tick();
    LCHECK(near(lid.value, 0.3) && near(lid.old, 0.2) && near(lid.at(0.5f), 0.25));
    for (int i = 0; i < 20; ++i) lid.tick();
    LCHECK(lid.value == 1.0f && !lid.still());
    lid.open = false;
    for (int i = 0; i < 10; ++i) lid.tick();
    LCHECK(lid.value == 0.0f && !lid.still());  // (one more tick until the old value is closed too)
    lid.tick();
    LCHECK(lid.still());
    LCHECK(near(chestLidXRot(0.0f), 0.0) && near(chestLidXRot(1.0f), -1.5707964) && near(chestLidXRot(0.5f), -0.875 * 1.5707964));

    BellSwing bell;
    bell.ring(2);  // hit from the south: it swings about x
    int asked = 0;
    const auto none = [&] { ++asked; return false; };
    bell.tick(none);
    float x = 0, z = 0;
    bell.bodyRotation(0.0f, x, z);
    LCHECK(near(x, std::sin(1.0f / 3.1415927f) / (4.0f + 1.0f / 3.0f)) && z == 0.0f);
    for (int i = 0; i < 48; ++i) bell.tick(none);
    LCHECK(bell.shaking && bell.ticks == 49 && asked == 45);  // (raiders asked from tick 5)
    bell.tick(none);
    LCHECK(!bell.shaking && bell.ticks == 0 && bell.still());
    bell.ring(1);
    bell.bodyRotation(0.5f, x, z);
    LCHECK(x == 0.0f && near(z, -std::sin(0.5f / 3.1415927f) / (4.0f + 0.5f / 3.0f)));
    int resonate = 0, glow = 0, at = 0;
    for (int t = 1; t <= 60; ++t) {
        const BellSwing::Event e = bell.tick([] { return true; });
        if (e == BellSwing::Event::Resonate) ++resonate, at = t;
        if (e == BellSwing::Event::Glow) ++glow, at = at * 100 + t;
    }
    LCHECK(resonate == 1 && glow == 1 && at == 5 * 100 + 45);  // resonates on tick 5, the raiders glow 40 ticks later
    LCHECK(bell.still());

    PotWobble pot{false, 100};
    LCHECK(pot.duration() == 10 && !pot.done(109) && pot.done(110));
    const auto t = pot.turns(105, 0.0f);  // halfway: sin(-1.5 pi) * 0.125 * 0.5
    LCHECK(t[0] == 0.0 && near(t[1], 0.0625) && t[2] == 0.0);
    PotWobble yes{true, 0};
    const auto u = yes.turns(0, 0.0f);
    LCHECK(u[0] == 0.0 && u[2] == 0.0 && yes.duration() == 7);
    const auto v = yes.turns(7, 0.5f);  // past the end: still
    LCHECK(v[0] == 0.0 && v[1] == 0.0 && v[2] == 0.0);
}
