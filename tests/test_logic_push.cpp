// Who pushes whom and by how much, and how big each mob is (world/mob.cpp: Mob::fitSize, Mobs::pushFrom, vehicleMeets, inWayOf). The numbers
// are the game's own: the same entities put into a 26.4.1 world with their goals taken out, and looked at tick by tick (2026-12-28).
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/experience_orb.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace falcon;

struct Put {
    const char* kind;
    double x, y, z;
    double vx = 0.0;
};
struct Seen {
    int tick;
    std::size_t who;
    double x, z;
};

constexpr double kAt = 24.0;  // (the middle of the floor)

void scene(const Level& level, const char* name, const std::vector<Put>& put, const std::vector<Seen>& seen, const std::function<void(Mobs&, const std::vector<int>&)>& setUp = {}) {
    Mobs mobs(MobsHost{}, 11);
    MobTick in;
    in.level = &level;
    in.player = {200.5, 0.0, 200.5};
    in.playerEyeY = 1.62;
    in.renderDistance = 32;
    in.difficulty = 2;
    std::vector<int> ids;
    for (const Put& p : put) {
        Mob* m = mobs.spawn(p.kind, kAt + p.x, p.y, kAt + p.z, true);
        LCHECK(m != nullptr);
        if (m == nullptr) return;
        m->vx = p.vx;
        m->yaw = m->yawo = 0.0f;
        if (std::string(p.kind) != "shulker") m->celebrating = 1000000;  // (it stands and does nothing of its own)
        m->growth = 0;
        m->fitSize();
        ids.push_back(m->id);
    }
    if (setUp) setUp(mobs, ids);
    static const bool print = std::getenv("FALCON_PUSH_TRACE") != nullptr;
    for (int t = 0; t <= 30; ++t) {
        if (t > 0) mobs.tick(in);
        if (print) {
            std::printf("T%d|%s", t, name);
            for (const int id : ids) {
                const Mob* m = mobs.find(id);
                if (m == nullptr) std::printf("|gone");
                else std::printf("|%.5f %.5f %.5f v %.5f,%.5f,%.5f%s", m->x - kAt, m->y, m->z - kAt, m->boat ? m->boat->vx : m->vx, m->boat ? m->boat->vy : m->vy, m->boat ? m->boat->vz : m->vz, m->vehicle != 0 ? " riding" : "");
            }
            std::printf("\n");
        }
        for (const Seen& s : seen) {
            if (s.tick != t) continue;
            const Mob* m = mobs.find(ids[s.who]);
            const bool right = m != nullptr && std::abs(m->x - kAt - s.x) < 2.0e-3 && std::abs(m->z - kAt - s.z) < 2.0e-3;
            if (!right) std::printf("%s, tick %d, entity %d: %.5f %.5f, not %.5f %.5f\n", name, t, static_cast<int>(s.who), m ? m->x - kAt : 0.0, m ? m->z - kAt : 0.0, s.x, s.z);
            LCHECK(right);
        }
    }
}

// Boxes and eyes of a few kinds: grown, young, by size and by pose.
void sizes() {
    Mobs mobs(MobsHost{}, 3);
    const auto is = [&](const char* kind, double w, double h, double eye, const std::function<void(Mob&)>& how = {}) {
        Mob* m = mobs.spawn(kind, 0.5, 0.0, 0.5, true);
        LCHECK(m != nullptr);
        if (m == nullptr) return;
        m->growth = 0;
        if (how) how(*m);
        m->fitSize();
        const bool right = std::abs(static_cast<double>(m->width) - w) < 1.0e-3 && std::abs(static_cast<double>(m->height) - h) < 1.0e-3 && std::abs(static_cast<double>(m->eyeHeight) - eye) < 1.0e-3;
        if (!right) std::printf("%s: %.4f x %.4f, eyes %.4f, not %.4f x %.4f, %.4f\n", kind, static_cast<double>(m->width), static_cast<double>(m->height), static_cast<double>(m->eyeHeight), w, h, eye);
        LCHECK(right);
    };
    const auto young = [](Mob& m) { m.growth = -24000; };
    is("zombie", 0.6, 1.95, 1.74);
    is("zombie", 0.49, 0.98, 0.775, young);
    is("cow", 0.9, 1.4, 1.3);
    is("cow", 0.45, 0.7, 0.69, young);
    is("chicken", 0.3, 0.4, 0.28125, young);
    is("camel", 0.95, 1.4, 1.38, young);
    is("camel", 1.7, 0.945, 0.845, [](Mob& m) { m.camelSits = true; });
    is("slime", 2.08, 2.08, 1.3, [](Mob& m) { m.size = 4; });
    is("sulfur_cube", 0.98, 0.98, 0.35, [](Mob& m) { m.size = 2; });
    is("villager", 0.2, 0.2, 0.2, [](Mob& m) { m.sleeping = true; });
    is("copper_golem", 0.49, 0.98, 0.8125);
}

// Mob.isWithinMeleeAttackRange: a zombie's blow goes 0.828 to the sides of its box, and no higher than its head.
void reach(const Level& level) {
    const auto blows = [&](double up) {
        int hits = 0;
        MobsHost host;
        host.hurtPlayer = [&hits](float, double, double, float) { ++hits; };
        Mobs mobs(host, 5);
        MobTick in;
        in.level = &level;
        in.player = {kAt + 0.5, up, kAt};
        in.playerEyeY = up + 1.62;
        in.renderDistance = 32;
        in.difficulty = 2;
        in.dayTime = 18000;
        in.playerTargetable = true;
        if (Mob* m = mobs.spawn("zombie", kAt, 0.0, kAt, true)) m->growth = 0, m->mainHand.clear(), m->fitSize();
        for (int t = 0; t < 100; ++t) mobs.tick(in);
        return hits;
    };
    const int low = blows(1.9), high = blows(2.0);
    if (low == 0 || high != 0) std::printf("a zombie's reach: %d blows at 1.9 up, %d at 2.0\n", low, high);
    LCHECK(low > 0 && high == 0);
}

}  // namespace

void testPushing() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    const auto stone = blockRegistry().find("stone");
    LCHECK(stone.has_value());
    if (!stone) return;
    Level level;
    for (int cx = 0; cx < 4; ++cx) {
        for (int cz = 0; cz < 4; ++cz) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);  // the ground: y -1 and below
            level.putChunk({cx, cz}, chunk);
        }
    }
    sizes();
    reach(level);
    scene(level, "two zombies", {{"zombie", 0, 0, 0}, {"zombie", 0.3, 0, 0.1}},
          {{30, 0, -0.38999, -0.12835}, {30, 1, 0.73596, 0.24159}});
    scene(level, "three zombies", {{"zombie", 0, 0, 0}, {"zombie", 0.3, 0, 0.1}, {"zombie", -0.2, 0, 0.25}},
          {{3, 0, -0.03868, -0.22685}, {3, 1, 0.69898, 0.16981}, {3, 2, -0.54024, 0.50853}, {8, 0, -0.14503, -0.45637}, {8, 1, 0.94434, 0.22309}, {8, 2, -0.71183, 0.65075}, {30, 0, -0.14503, -0.46168}, {30, 1, 0.95312, 0.22309}, {30, 2, -0.71581, 0.65404}});
    scene(level, "boats level", {{"oak_boat", 0, 0, 0}, {"oak_boat", 0.9, 0, 0.1}},
          {{3, 0, -0.15157, -0.01684}, {3, 1, 1.10969, 0.12330}, {8, 0, -0.55079, -0.06120}, {8, 1, 1.45920, 0.16213}, {30, 0, -0.59218, -0.06580}, {30, 1, 1.49232, 0.16581}});
    scene(level, "boats beside", {{"oak_boat", 0, 0, 0}, {"oak_boat", 1.5, 0, 0.1}},
          {{3, 0, -0.09600, -0.00640}, {3, 1, 1.60680, 0.10712}, {8, 0, -0.14580, -0.00972}, {8, 1, 1.64664, 0.10978}, {30, 0, -0.14946, -0.00996}, {30, 1, 1.64927, 0.10995}});
    scene(level, "pig chest_minecart", {{"pig", 0, 0, 0}, {"chest_minecart", 0.3, 0, 0.1}},
          {{3, 0, -0.03451, -0.01150}, {3, 1, 0.44230, 0.14743}, {8, 0, -0.16114, -0.05371}, {8, 1, 0.67947, 0.22649}, {30, 0, -0.23949, -0.07582}, {30, 1, 0.77397, 0.25799}});
    scene(level, "zombie shulker", {{"zombie", 0, 0, 0}, {"shulker", 0.5, 0, 0.5}},
          {{3, 0, -0.10411, -0.10411}, {3, 1, 0.50000, 0.50000}, {8, 0, -0.42758, -0.42758}, {8, 1, 0.50000, 0.50000}, {30, 0, -0.45429, -0.45429}, {30, 1, 0.50000, 0.50000}});
    scene(level, "zombie vex", {{"zombie", 0, 0, 0}, {"vex", 0.3, 0, 0.1}},
          {{3, 0, -0.08209, -0.02736}, {3, 1, 0.46593, 0.15531}, {8, 0, -0.21608, -0.07013}, {8, 1, 0.78467, 0.26156}, {30, 0, -0.21918, -0.07013}, {30, 1, 1.24726, 0.40561}});
    scene(level, "jockey zombie", {{"cow", 0, 0, 0}, {"zombie", 0, 1.5, 0}, {"zombie", 0.3, 0, 0.1}},
          {{3, 0, 0.00000, 0.00000}, {3, 1, 0.00000, 0.00000}, {3, 2, 0.82224, 0.27408}, {8, 0, 0.00000, 0.00000}, {8, 1, 0.00000, 0.00000}, {8, 2, 1.16381, 0.38794}, {30, 0, 0.00000, 0.00000}, {30, 1, 0.00000, 0.00000}, {30, 2, 1.17604, 0.38794}}, [](Mobs& m, const std::vector<int>& id) { (void)seatRider(*m.find(id[0]), *m.find(id[1])); });
    scene(level, "cart at golem", {{"minecart", 0, 0, 0, 0.4}, {"iron_golem", 3, 0, 0}},
          {{3, 0, 0.70000, 0.00000}, {3, 1, 3.00000, 0.00000}, {8, 0, 0.79688, 0.00000}, {8, 1, 3.00000, 0.00000}, {30, 0, 0.79961, 0.00000}, {30, 1, 3.00000, 0.00000}});
    scene(level, "chest cart at pig", {{"chest_minecart", 0, 0, 0, 0.4}, {"pig", 3, 0, 0}},
          {{3, 0, 0.70000, 0.00000}, {3, 1, 3.00000, 0.00000}, {8, 0, 0.79688, 0.00000}, {8, 1, 3.00000, 0.00000}, {30, 0, 0.79961, 0.00000}, {30, 1, 3.00000, 0.00000}});
    scene(level, "boat at golem", {{"oak_boat", 0, 0, 0, 0.8}, {"iron_golem", 2, 0, 0}},
          {{3, 0, 0.63250, 0.00000}, {3, 1, 2.28241, 0.00000}, {8, 0, 0.52183, 0.00000}, {8, 1, 2.43906, 0.00000}, {30, 0, 0.51323, 0.00000}, {30, 1, 2.44269, 0.00000}});
    scene(level, "pig at boat", {{"iron_golem", 0, 0, 0, 0.8}, {"oak_boat", 2, 0, 0}},
          {{3, 0, 0.46700, 0.00000}, {3, 1, 2.07800, 0.00000}, {8, 0, 0.35772, 0.00000}, {8, 1, 2.14440, 0.00000}, {30, 0, 0.35772, 0.00000}, {30, 1, 2.14927, 0.00000}});
    scene(level, "golem at shulker", {{"iron_golem", 0, 0, 0, 0.8}, {"shulker", 1.5, 0, 0.5}},
          {{3, 0, 0.30000, 0.00000}, {3, 1, 1.50000, 0.50000}, {8, 0, 0.30000, 0.00000}, {8, 1, 1.50000, 0.50000}, {30, 0, 0.30000, 0.00000}, {30, 1, 1.50000, 0.50000}});
    scene(level, "babies", {{"cow", 0, 0, 0}, {"cow", 0.2, 0, 0.1}},
          {{3, 0, -0.14272, -0.07136}, {3, 1, 0.41777, 0.20889}, {8, 0, -0.40101, -0.20051}, {8, 1, 0.63993, 0.31997}, {30, 0, -0.41026, -0.20051}, {30, 1, 0.64508, 0.31997}}, [](Mobs& m, const std::vector<int>& id) { m.find(id[1])->growth = -24000, m.find(id[1])->fitSize(); });
    scene(level, "open shulker zombie", {{"shulker", 0.5, 0, 0.5}, {"zombie", 0.6, 1, 0.6}},
          {{3, 0, 0.50000, 0.50000}, {3, 1, 0.60000, 0.60000}, {8, 0, 0.50000, 0.50000}, {8, 1, 0.60000, 0.60000}, {30, 0, 0.50000, 0.50000}, {30, 1, 0.60000, 0.60000}}, [](Mobs& m, const std::vector<int>& id) { m.find(id[0])->peekTarget = 100, m.find(id[0])->peekTime = 1000; });
    scene(level, "armor stand cart", {{"armor_stand", 0, 0, 0}, {"minecart", 0.2, 0, 0.1}},
          {{3, 0, -0.03253, -0.01627}, {3, 1, 0.33416, 0.16708}, {8, 0, -0.10284, -0.04949}, {8, 1, 0.42081, 0.21041}, {30, 0, -0.10284, -0.04949}, {30, 1, 0.42326, 0.21163}});
    scene(level, "sheep in shulker side", {{"shulker", 0.5, 0, 0.5}, {"sheep", 0.7, 0, 1.2}},
          {{3, 0, 0.50000, 0.50000}, {3, 1, 0.76919, 1.44216}, {8, 0, 0.50000, 0.50000}, {8, 1, 0.83433, 1.68025}, {30, 0, 0.50000, 0.50000}, {30, 1, 0.83433, 1.68878}});
}

// Splitscreen: each mob has to do with the nearer of two players, the one who hit it, or its owner; a blow lands on that one.
void testTwoPlayers() {
    const auto stone = blockRegistry().find("stone");
    if (!stone) return;
    Level level;
    for (int x = -2; x <= 2; ++x) {
        auto chunk = std::make_shared<Chunk>();
        for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(*stone);
        for (int z = -1; z <= 1; ++z) level.putChunk({x, z}, chunk);
    }
    Mobs* sim = nullptr;
    std::array<int, 2> hits{};
    MobsHost host;
    host.sit = [&](int seat) { sim->seat = seat; };
    host.hurtPlayer = [&](float, double, double, float) { ++hits[static_cast<std::size_t>(sim->seat)]; };
    Mobs mobs(std::move(host), 5);
    sim = &mobs;
    MobTick first, second;
    first.level = &level, first.player = {-20.5, 0.0, 0.5}, first.playerEyeY = 1.62;
    first.playerTargetable = first.playerPushable = first.playerThere = true;
    first.spawnMobs = first.spawnMonsters = false, first.daylightBurns = false, first.night = true, first.renderDistance = 4;
    second = first, second.player = {20.5, 0.0, 0.5};
    const int zombie = mobs.spawn("zombie", 17.5, 0.0, 0.5, true)->id, wolf = mobs.spawn("wolf", 19.5, 0.0, 4.5, true)->id;
    mobs.find(wolf)->tamed = true, mobs.find(wolf)->seat = 0;
    for (int t = 0; t < 100; ++t) mobs.tick(first, &second);
    LCHECK(mobs.find(zombie)->seat == 1 && mobs.find(zombie)->target == 1 && mobs.find(wolf)->seat == 0);
    LCHECK(hits[1] > 0 && hits[0] == 0 && mobs.seat == 0);
    // Gone, it turns to the one who is left; one tick with one player is as it always was.
    second.playerTargetable = second.playerThere = false;
    mobs.find(zombie)->target = 0;
    mobs.tick(first, &second);
    LCHECK(mobs.find(zombie)->seat == 0);
    // An orb goes to the nearer.
    ExperienceOrbs orbs;
    orbs.award(0.5, 0.2, 0.5, 1);
    for (int t = 0; t < 30; ++t) orbs.tick(level, std::array<double, 3>{-5.5, 0.0, 0.5}, 0.81, nullptr, std::array<double, 3>{4.5, 0.0, 0.5});
    LCHECK(orbs.orbs().empty() || orbs.orbs()[0].x > 0.6);
}
