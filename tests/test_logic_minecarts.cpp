// The minecarts that carry something (world/mob.cpp: Mobs::tickCart, Mobs::die): a chest and a hopper cart's slots, what they drop and save,
// and when a TNT cart is lit and how big its blast is. (The rails themselves and the activator rail are in the world tests: the minimal
// block registry here has no rails, so these carts run off the track.)
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <memory>
#include <vector>

namespace {

using namespace falcon;

struct Bang {
    double x, y, z;
    float power;
};

}  // namespace

void testMinecarts() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    const auto lava = blockRegistry().find("lava");
    LCHECK(stone.has_value() && lava.has_value());
    if (!stone || !lava) return;
    Level level;
    auto chunk = std::make_shared<Chunk>();
    for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);  // the ground: y -1 and below
    level.putChunk({0, 0}, chunk);

    std::vector<Bang> bangs;
    std::vector<ItemStack> drops;
    MobsHost host;
    host.explode = [&](double x, double y, double z, float power, bool, bool) { bangs.push_back({x, y, z, power}); };
    host.dropItem = [&](ItemStack s, double, double, double) { drops.push_back(std::move(s)); };
    Mobs mobs(host, 7);
    MobTick in;
    in.level = &level;
    in.player = {100.5, 0.0, 100.5};
    in.playerEyeY = 1.62;
    in.spawnMobs = in.spawnMonsters = false;

    // The slots, and what a right click does.
    Mob* chest = mobs.spawn("chest_minecart", 2.5, 0.0, 2.5, true);
    Mob* hopper = mobs.spawn("hopper_minecart", 4.5, 0.0, 2.5, true);
    Mob* tnt = mobs.spawn("tnt_minecart", 6.5, 0.0, 2.5, true);
    Mob* plain = mobs.spawn("minecart", 8.5, 0.0, 2.5, true);
    LCHECK(chest && hopper && tnt && plain);
    if (!chest || !hopper || !tnt || !plain) return;
    LCHECK(chest->cartItems && chest->cartItems->size() == 27);
    LCHECK(hopper->cartItems && hopper->cartItems->size() == 5);
    LCHECK(!tnt->cartItems && tnt->cartFuse == -1);
    const int chestId = chest->id, tntId = tnt->id;
    LCHECK(mobs.interact(chestId, "") == 7 && mobs.interact(hopper->id, "") == 7 && mobs.interact(tntId, "") == 0 && mobs.interact(plain->id, "") == 6);

    // Saved with what it carries; broken, what it carried falls out.
    const auto item = itemRegistry().find("stone");
    LCHECK(item.has_value());
    if (!item) return;
    chest->cartItems->setItem(5, ItemStack(*item, 12));
    tnt->cartFuse = 33;
    {
        Mobs copy(host, 7);
        copy.fromNbt(mobs.toNbt());
        int carried = 0, fuse = -2;
        for (const Mob& m : copy.mobs()) {
            if (m.cartItems && m.cartItems->size() == 27) carried = m.cartItems->item(5).count;
            if (std::string_view(m.species->id) == "tnt_minecart") fuse = m.cartFuse;
        }
        LCHECK(carried == 12 && fuse == 33);
    }
    tnt->cartFuse = -1;
    LCHECK(mobs.hurt(chestId, 10.0f, 0.0, 0.0, 0.0f, true));
    int stones = 0;
    for (const ItemStack& s : drops) stones += s.type().name == "stone" ? s.count : 0;
    LCHECK(mobs.find(chestId)->dead() && stones == 12);

    // A TNT cart broken while still breaks; while it runs, or by fire, it is lit with a short fuse instead.
    drops.clear();
    LCHECK(mobs.hurt(tntId, 10.0f, 0.0, 0.0, 0.0f, true) && mobs.find(tntId)->dead() && bangs.empty());
    Mob* running = mobs.spawn("tnt_minecart", 10.5, 0.0, 6.5, true);
    running->vx = 0.2;
    const int runningId = running->id;
    LCHECK(mobs.hurt(runningId, 10.0f, 0.0, 0.0, 0.0f, true));
    running = mobs.find(runningId);
    LCHECK(!running->dead() && running->cartFuse >= 0 && running->cartFuse <= 38);
    Mob* burnt = mobs.spawn("tnt_minecart", 10.5, 0.0, 10.5, true);
    const int burntId = burnt->id;
    mobs.igniting = true;
    LCHECK(mobs.hurt(burntId, 10.0f, 0.0, 0.0, 0.0f, true));
    mobs.igniting = false;
    LCHECK(!mobs.find(burntId)->dead() && mobs.find(burntId)->cartFuse >= 0);
    // The fuse runs out: a blast of 4 and up to 1.5 more a block a tick (the cart is gone first).
    for (int t = 0; t < 45 && bangs.size() < 2; ++t) mobs.tick(in);
    LCHECK(bangs.size() == 2);
    for (const Bang& b : bangs) LCHECK(b.power >= 4.0f && b.power <= 4.0f + 1.5f * 0.2f + 0.001f);
    LCHECK(mobs.find(burntId) == nullptr || mobs.find(burntId)->dead());

    // Lava where it stands lights it.
    bangs.clear();
    level.setBlock(2, 0, 12, *lava);
    Mob* dipped = mobs.spawn("tnt_minecart", 2.5, 0.0, 12.5, true);
    const int dippedId = dipped->id;
    mobs.tick(in);
    LCHECK(mobs.find(dippedId) != nullptr && mobs.find(dippedId)->cartFuse >= 0 && mobs.find(dippedId)->cartFuse <= 38);
    level.setBlock(2, 0, 12, Block::Air);
    (void)mobs.remove([&](const Mob& m) { return m.id == dippedId; });

    // A fall of three blocks or more blows it up on landing (MinecartTNT.causeFallDamage); a short drop does not.
    bangs.clear();
    Mob* low = mobs.spawn("tnt_minecart", 12.5, 2.0, 2.5, true);
    Mob* high = mobs.spawn("tnt_minecart", 14.5, 6.0, 2.5, true);
    const int lowId = low->id, highId = high->id;
    for (int t = 0; t < 60; ++t) mobs.tick(in);
    LCHECK(bangs.size() == 1 && bangs[0].x > 14.0 && bangs[0].power >= 4.0f && bangs[0].power < 5.0f);
    LCHECK(mobs.find(lowId) != nullptr && !mobs.find(lowId)->dead() && mobs.find(lowId)->cartFuse == -1);
    LCHECK(mobs.find(highId) == nullptr || mobs.find(highId)->dead());
}
