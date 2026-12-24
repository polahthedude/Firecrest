// The mobs' moving parts (render/mob_pose.cpp, world/mob_motion.cpp): every kind the game animates moves on the game's own model, the rods of a
// blaze stand where BlazeModel puts them, and what goes on from tick to tick: a slime's squish, a squid's stroke, a rabbit's hops, a breeze's moments.
#include "falcon/assets/asset_locator.hpp"
#include "falcon/render/keyframe_animation.hpp"
#include "falcon/render/mob_pose.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/mob.hpp"
#include "test_logic.hpp"

#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>

namespace {

using namespace falcon;

double apart(const EntityPart& a, const EntityPart& b) {
    double d = 0.0;
    for (std::size_t i = 0; i < 3; ++i) d += std::abs(a.offset[i] - b.offset[i]) + std::abs(a.rotation[i] - b.rotation[i]) + std::abs(a.scale[i] - b.scale[i]);
    for (std::size_t i = 0; i < a.children.size() && i < b.children.size(); ++i) d += apart(a.children[i], b.children[i]);
    return d;
}

bool finite(const EntityPart& p) {
    for (std::size_t i = 0; i < 3; ++i) {
        if (!std::isfinite(p.offset[i]) || !std::isfinite(p.rotation[i]) || !std::isfinite(p.scale[i])) return false;
    }
    for (const EntityPart& c : p.children) {
        if (!finite(c)) return false;
    }
    return true;
}

void testGameModels() {
    const auto assets = locateAssets(std::nullopt);
    std::string error;
    if (!assets.location || !loadEntityModel(assets.location->root.parent_path(), "minecraft:blaze#main", error)) {
        std::printf("  (the mobs' poses on the game's models: no game data here, not checked)\n");
        return;
    }
    const auto dataDir = assets.location->root.parent_path();
    if (!loadKeyframeAnimations(dataDir)) {
        std::printf("  (the mobs' poses: no keyframe-animations.txt in the game data, see tools/make_animations.cpp; not checked)\n");
        return;
    }
    // type, model; whether it moves while it stands still (else only when it walks)
    static constexpr struct { const char *type, *model; bool idle; } kMoving[] = {
        {"blaze", "blaze", true}, {"breeze", "breeze", true}, {"bat", "bat", true}, {"ghast", "ghast", true}, {"happy_ghast", "happy_ghast", true}, {"squid", "squid", true},
        {"glow_squid", "glow_squid", true}, {"phantom", "phantom", true}, {"vex", "vex", true}, {"bee", "bee", true}, {"chicken", "chicken", true}, {"spider", "spider", false},
        {"cave_spider", "cave_spider", false}, {"silverfish", "silverfish", true}, {"endermite", "endermite", true}, {"cod", "cod", true}, {"salmon", "salmon", true},
        {"tropical_fish", "tropical_fish_small", true}, {"tropical_fish_large", "tropical_fish_large", true}, {"tadpole", "tadpole", true}, {"pufferfish", "pufferfish_big", true},
        {"pufferfish_medium", "pufferfish_medium", true}, {"pufferfish_small", "pufferfish_small", true}, {"dolphin", "dolphin", true}, {"turtle", "turtle", false},
        {"strider", "strider", true}, {"wither", "wither", true}, {"ravager", "ravager", false}, {"hoglin", "hoglin", false}, {"creaking", "creaking", false},
        {"copper_golem", "copper_golem", false}, {"camel", "camel", false}, {"nautilus", "nautilus", true}, {"allay", "allay", true}, {"witch", "witch", true},
        {"piglin", "piglin", true}, {"wolf", "wolf", false}, {"cat", "cat", false}, {"horse", "horse", false}, {"warden", "warden", true}, {"axolotl", "axolotl", true},
        {"magma_cube", "magma_cube", true}};
    for (const auto& k : kMoving) {
        const auto model = loadEntityModel(dataDir, std::string("minecraft:") + k.model + "#main", error);
        LCHECK(model.has_value());
        if (!model) continue;
        MobMotion motion;
        MobMotionInput in;
        in.onGround = false, in.inWater = true;
        const auto at = [&](double age, float walk) {
            MobPose pose;
            pose.motion = &motion;
            pose.id = 9;
            pose.onGround = false, pose.moving = true;
            pose.ageTicks = age;
            pose.walkPosition = walk, pose.walkSpeed = k.idle ? 0.0f : 0.8f;
            EntityPart posed = *model;
            poseMob(posed, k.type, false, pose);
            return posed;
        };
        for (int t = 0; t < 6; ++t) motion.tick(k.type, in);
        const EntityPart a = at(6.0, 1.0f);
        for (int t = 0; t < 5; ++t) motion.tick(k.type, in);
        const EntityPart b = at(11.0, k.idle ? 1.0f : 3.0f);
        if (!(apart(a, b) > 0.02) || !finite(a) || !finite(b)) std::printf("  %s stands stiff\n", k.type);
        LCHECK(apart(a, b) > 0.02 && finite(a) && finite(b));
    }
    // AbstractBoatModel: the oars at rest mirror each other, and a rowing one moves.
    EntityPart boat = *loadEntityModel(dataDir, "minecraft:boat/oak#main", error);
    MobPose rowed;
    poseMob(boat, "oak_boat", false, rowed);
    const EntityPart still = *boat.find("left_paddle"), right = *boat.find("right_paddle");
    LCHECK(std::abs(still.rotation[1] + right.rotation[1] - 3.14159265f) < 1.0e-4f && still.rotation[0] == right.rotation[0]);
    rowed.rowing = {1.2f, 0.0f};
    poseMob(boat, "oak_boat", false, rowed);
    LCHECK(std::abs(boat.find("left_paddle")->rotation[1] - still.rotation[1]) > 0.1f && boat.find("right_paddle")->rotation[1] == right.rotation[1]);
    // BlazeModel.setupAnim at 10 ticks: rod 5, the second of the middle ring: pi/4 + 0.3 pi + pi/2 round, 7 out, 2 + cos(5) up.
    EntityPart blaze = *loadEntityModel(dataDir, "minecraft:blaze#main", error);
    MobPose pose;
    pose.ageTicks = 10.0;
    poseMob(blaze, "blaze", false, pose);
    const EntityPart* rod = blaze.find("part5");
    LCHECK(rod != nullptr && std::abs(rod->offset[0] - 7.0f * std::cos(1.05f * 3.14159265f)) < 1.0e-3f && std::abs(rod->offset[1] - (2.0f + std::cos(5.0f))) < 1.0e-3f);
}

void testTicks() {
    MobMotion slime;
    MobMotionInput in;
    in.onGround = false;
    float longest = 0.0f, flattest = 0.0f;
    for (int t = 0; t < 10; ++t) slime.tick("slime", in), longest = std::max(longest, slime.squish);
    in.onGround = true;
    for (int t = 0; t < 10; ++t) slime.tick("slime", in), flattest = std::min(flattest, slime.squish);
    LCHECK(longest > 0.3f && flattest < -0.1f && std::abs(slime.squish) < 0.05f);

    MobMotion squid;  // the tentacles open once a beat, up to a quarter of pi, and are shut through the glide
    in.inWater = true;
    in.vy = 0.1;
    int shut = 0;
    float widest = 0.0f;
    for (int t = 0; t < 200; ++t) squid.tick("squid", in), widest = std::max(widest, squid.tentacle), shut += squid.tentacle == 0.0f ? 1 : 0;
    LCHECK(widest > 0.7f && widest < 0.79f && shut > 80 && shut < 120 && std::abs(squid.tilt) < 1.0f);

    MobMotion breeze;
    breeze.play(MobClip::Shoot, 19);
    for (int t = 0; t < 18; ++t) breeze.tick("breeze", in);
    LCHECK(breeze.clip == MobClip::Shoot);
    breeze.tick("breeze", in);
    LCHECK(breeze.clip == MobClip::None);
}

void testInTheWorld() {
    installBlockRegistry(BlockRegistry::makeMinimal());
    Level level;
    for (int cz = -2; cz <= 2; ++cz) {
        for (int cx = -2; cx <= 2; ++cx) {
            auto chunk = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) chunk->sections[static_cast<std::size_t>(s)] = uniformSection(*blockRegistry().find("stone"));
            level.putChunk({cx, cz}, chunk);
        }
    }
    MobTick in;
    in.level = &level;
    in.player = {9.5, 0.0, 0.5};
    in.playerEyeY = 1.62;
    in.playerTargetable = true;
    in.difficulty = 2;
    in.renderDistance = 3;
    MobsHost host;
    Mobs mobs(host, 7);
    const int rabbit = mobs.spawn("rabbit", 0.5, 0.0, 0.5)->id;
    std::set<MobClip> seen;
    bool hopped = false, slid = false;
    int breeze = 0;
    for (int t = 0; t < 1200; ++t) {
        if (t == 600) {  // (after the rabbit, which it would shoulder about)
            mobs.find(rabbit)->health = 0.0f;
            breeze = mobs.spawn("breeze", 0.5, 0.0, 4.5)->id;
        }
        mobs.tick(in);
        if (const Mob* r = mobs.find(rabbit)) {
            hopped = hopped || (!r->onGround && r->motion.clip == MobClip::Hop && r->y > 0.1);
            // (it gets on by hops: on the ground it stands, but for the slide of a landing)
            slid = slid || (r->onGround && r->motion.clip != MobClip::Hop && std::abs(r->x - r->xo) + std::abs(r->z - r->zo) > 0.08);
        }
        if (const Mob* b = mobs.find(breeze)) seen.insert(b->motion.clip);
    }
    LCHECK(hopped);
    LCHECK(!slid);
    LCHECK(seen.count(MobClip::Shoot) != 0 && seen.count(MobClip::Inhale) != 0 && seen.count(MobClip::Jump) != 0 && seen.count(MobClip::Slide) != 0);
}

}  // namespace

void testMobPoses() {
    testGameModels();
    testTicks();
    testInTheWorld();
}
