#include "falcon/render/mob_pose.hpp"

#include "falcon/render/keyframe_animation.hpp"
#include "falcon/world/mob_motion.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace falcon {
namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kRad = kPi / 180.0f;

float lerp(float a, float from, float to) { return from + (to - from) * a; }
float lerpAngle(float a, float from, float to) { return from + a * std::remainder(to - from, 2.0f * kPi); }

}  // namespace

void poseMob(EntityPart& model, std::string_view type, bool baby, const MobPose& pose) {
    static const MobMotion kStill;
    const MobMotion& m = pose.motion != nullptr ? *pose.motion : kStill;
    const float partial = pose.partial, age = static_cast<float>(pose.ageTicks);
    const float walk = pose.walkPosition, speed = pose.walkSpeed, step = walk * 0.6662f;
    const float yaw = pose.headYaw * kRad, pitch = pose.headPitch * kRad;
    const float clipTicks = static_cast<float>(m.age - m.clipAge) + partial;
    const auto part = [&](std::string_view name) -> EntityPart& {
        static EntityPart none;  // (what a model lacks is posed on this one: a baby has fewer parts)
        EntityPart* found = model.findDeep(name);
        return found != nullptr ? *found : none;
    };
    const auto numbered = [&](const char* name, int i) -> EntityPart& { return part(name + std::to_string(i)); };
    const auto xRot = [&](std::string_view name, float v) { part(name).rotation[0] = v; };
    const auto look = [&](std::string_view name) {
        EntityPart& p = part(name);
        p.rotation[0] = pitch;
        p.rotation[1] = yaw;
    };
    const auto play = [&](const KeyframeAnimation& a, float ticks) { applyKeyframes(model, a, ticks / 20.0f); };
    const auto walkBy = [&](const KeyframeAnimation& a, float position, float strength, float timeBy, float strengthBy) {  // KeyframeAnimation.applyWalk
        if (strength > 0.0f) applyKeyframes(model, a, position * 0.05f * timeBy, std::min(1.0f, strength * strengthBy));
    };

    if (type.ends_with("_boat") || type.ends_with("_raft")) {  // AbstractBoatModel.animatePaddle: at rest both hang half way
        for (int i = 0; i < 2; ++i) {
            const float t = pose.rowing[static_cast<std::size_t>(i)];
            EntityPart& oar = part(i == 0 ? "left_paddle" : "right_paddle");
            const float dip = lerp((std::sin(-t) + 1.0f) / 2.0f, -kPi / 3.0f, -kPi / 12.0f), sweep = lerp((std::sin(-t + 1.0f) + 1.0f) / 2.0f, -kPi / 4.0f, kPi / 4.0f);
            oar.rotation[0] = dip;
            oar.rotation[1] = i == 0 ? sweep : kPi - sweep;
        }
    } else if (type == "blaze") {  // three rings of four rods, each turning its own way
        for (int i = 0; i < 12; ++i) {
            const int ring = i / 4;
            const float n = static_cast<float>(i);
            const float turn = (ring == 0 ? age * -0.1f * kPi : ring == 1 ? kPi / 4.0f + age * 0.03f * kPi : 0.47123894f + age * -0.05f * kPi) + static_cast<float>(i % 4) * kPi / 2.0f;
            const float wide = ring == 0 ? 9.0f : ring == 1 ? 7.0f : 5.0f;
            const float up = ring == 2 ? 11.0f + std::cos((n * 1.5f + age) * 0.5f) : (ring == 0 ? -2.0f : 2.0f) + std::cos((n * 2.0f + age) * 0.25f);
            numbered("part", i).offset = {std::cos(turn) * wide, up, std::sin(turn) * wide};
        }
    } else if (type == "breeze") {
        if (m.clip == MobClip::None) play(kBreezeIdle, clipTicks);
        else if (m.clip == MobClip::Shoot) play(kBreezeShoot, clipTicks);
        else if (m.clip == MobClip::Inhale) play(kBreezeInhale, clipTicks);
        else if (m.clip == MobClip::Jump) play(kBreezeJump, clipTicks);
        else if (m.clip == MobClip::Slide) play(kBreezeSlide, clipTicks);
        if (const float since = static_cast<float>(m.age - m.slideEnd) + partial; m.clip != MobClip::Slide && since < 2.0f) play(kBreezeSlideBack, since);
    } else if (type == "bat") {
        part("head").rotation = {0.0f, pose.resting ? yaw : 0.0f, 0.0f};
        play(pose.resting ? kBatResting : kBatFlying, age);
    } else if (type == "ghast" || type == "happy_ghast") {
        if (type == "happy_ghast" && !pose.body.empty()) part("body").scale = {0.9375f, 0.9375f, 0.9375f};
        for (int i = 0; i < 9; ++i) numbered("tentacle", i).rotation[0] = 0.2f * std::sin(age * 0.3f + static_cast<float>(i)) + 0.4f;
    } else if (type == "squid" || type == "glow_squid") {
        for (int i = 0; i < 8; ++i) numbered("tentacle", i).rotation[0] = lerp(partial, m.tentacleO, m.tentacle);
    } else if (type == "magma_cube") {  // its slices come apart as it leaps
        const float squish = std::max(0.0f, lerp(partial, m.squishO, m.squish));
        for (int i = 0; i < 8; ++i) numbered("cube", i).offset[1] = static_cast<float>(i - 4) * squish * 1.7f;
    } else if (type == "phantom") {
        const float beat = age * 7.448451f * kRad, wing = std::cos(beat) * 16.0f * kRad, tail = -(5.0f + std::cos(beat * 2.0f) * 5.0f) * kRad;
        part("left_wing_base").rotation[2] = part("left_wing_tip").rotation[2] = wing;
        part("right_wing_base").rotation[2] = part("right_wing_tip").rotation[2] = -wing;
        xRot("tail_base", tail);
        xRot("tail_tip", tail);
    } else if (type == "vex") {
        look("head");
        const float sway = std::cos(age * 5.5f * kRad) * 0.1f;
        EntityPart& right = part("right_arm");
        EntityPart& left = part("left_arm");
        right.rotation[2] = 0.62831855f + sway;
        left.rotation[2] = -0.62831855f - sway;
        xRot("body", pose.charging ? 0.0f : 0.15707964f);
        if (pose.charging) {  // the sword raised; with nothing in hand both arms forward
            right.rotation = {pose.holding ? 3.6651914f : -1.2217305f, 0.2617994f, -0.47123888f - sway};
            if (!pose.holding) left.rotation = {-1.2217305f, -0.2617994f, 0.47123888f + sway};
        }
        const float flap = 1.0995574f + std::cos(age * 45.836624f * kRad) * kRad * 16.2f;
        part("left_wing").rotation = {0.47123888f, flap, -0.47123888f};
        part("right_wing").rotation = {0.47123888f, -flap, 0.47123888f};
    } else if (type == "bee") {
        EntityPart& bone = part("bone");
        if (pose.stung) part("stinger").polygons.clear();
        if (!pose.onGround) {
            const float wing = std::cos(age * 120.32113f * kRad) * kPi * 0.15f;
            part("right_wing").rotation[1] = 0.0f;
            part("right_wing").rotation[2] = wing;
            part("left_wing").rotation = {part("right_wing").rotation[0], 0.0f, -wing};
            for (const char* legs : {"front_legs", "middle_legs", "back_legs"}) xRot(legs, kPi / 4.0f);
            if (!pose.angry) {  // it bobs, legs and feelers swaying
                const float bob = std::cos(age * 0.18f);
                bone.rotation[0] = 0.1f + bob * kPi * 0.025f;
                bone.offset[1] -= bob * 0.9f;
                xRot("front_legs", -bob * kPi * 0.1f + kPi / 8.0f);
                xRot("back_legs", -bob * kPi * 0.05f + kPi / 4.0f);
                xRot("left_antenna", bob * kPi * 0.03f);
                xRot("right_antenna", bob * kPi * 0.03f);
            }
        }
        if (const float roll = lerp(partial, m.rollO, m.roll); roll > 0.0f) bone.rotation[0] = lerpAngle(roll, bone.rotation[0], 3.0915928f);
    } else if (type == "chicken") {
        const float flap = (std::sin(lerp(partial, m.flapO, m.flap)) + 1.0f) * lerp(partial, m.flapSpeedO, m.flapSpeed);
        part("right_wing").rotation[2] = flap;
        part("left_wing").rotation[2] = -flap;
    } else if (type == "spider" || type == "cave_spider") {  // each pair of legs a quarter of a step after another
        static constexpr const char* kLegs[4] = {"hind_leg", "middle_hind_leg", "middle_front_leg", "front_leg"};
        static constexpr float kPhase[4] = {0.0f, kPi, kPi / 2.0f, kPi * 1.5f};
        for (int i = 0; i < 4; ++i) {
            const float swing = -std::cos(step * 2.0f + kPhase[i]) * 0.4f * speed, lift = std::abs(std::sin(step + kPhase[i]) * 0.4f) * speed;
            EntityPart& right = part(std::string("right_") + kLegs[i]);
            EntityPart& left = part(std::string("left_") + kLegs[i]);
            right.rotation[1] += swing, right.rotation[2] += lift;
            left.rotation[1] -= swing, left.rotation[2] -= lift;
        }
    } else if (type == "silverfish" || type == "endermite") {  // a wave down the body
        const bool fish = type == "silverfish";
        const int n = fish ? 7 : 4;
        for (int i = 0; i < n; ++i) {
            const float at = age * 0.9f + static_cast<float>(i) * 0.15f * kPi, far = static_cast<float>(std::abs(i - 2));
            EntityPart& p = numbered("segment", i);
            p.rotation[1] = std::cos(at) * kPi * (fish ? 0.05f : 0.01f) * (1.0f + far);
            p.offset[0] = std::sin(at) * kPi * (fish ? 0.2f : 0.1f) * far;
        }
        if (fish) {
            part("layer0").rotation[1] = part("segment2").rotation[1];
            for (const auto& [layer, of] : {std::pair{"layer1", "segment4"}, std::pair{"layer2", "segment1"}}) {
                part(layer).rotation[1] = part(of).rotation[1];
                part(layer).offset[0] = part(of).offset[0];
            }
        }
    } else if (type == "cod") {
        part("tail_fin").rotation[1] = (pose.inWater ? -0.45f : -0.675f) * std::sin(0.6f * age);
    } else if (type == "salmon") {
        part("body_back").rotation[1] = (pose.inWater ? -0.25f : -0.325f) * std::sin((pose.inWater ? 0.6f : 1.02f) * age);
    } else if (type.starts_with("tropical_fish")) {
        part("tail").rotation[1] = (pose.inWater ? -0.45f : -0.675f) * std::sin(0.6f * age);
    } else if (type == "tadpole") {
        part("tail").rotation[1] = (pose.inWater ? -0.25f : -0.375f) * std::sin(0.3f * age);
    } else if (type.starts_with("pufferfish")) {
        const float fin = -0.2f + 0.4f * std::sin(age * 0.2f);
        const bool small = type == "pufferfish_small";
        part(small ? "right_fin" : "right_blue_fin").rotation[2] = fin;
        part(small ? "left_fin" : "left_blue_fin").rotation[2] = -fin;
    } else if (type == "dolphin") {
        look("body");
        part("head").rotation = {0.0f, 0.0f, 0.0f};
        if (pose.moving) {
            const float wave = std::cos(age * 0.3f);
            part("body").rotation[0] += -0.05f - 0.05f * wave;
            xRot("tail", -0.1f * wave);
            xRot("tail_fin", -0.2f * wave);
        }
    } else if (type == "turtle") {
        if (!pose.hasEgg) part("egg_belly").polygons.clear();
        else model.offset[1] -= 1.0f;
        if (!pose.inWater && pose.onGround) {  // it hauls itself along; digging in its eggs the front legs dig
            const float at = walk * 5.0f, front = std::cos((pose.laying ? 4.0f : 1.0f) * at) * 8.0f * speed * (pose.laying ? 2.0f : 1.0f), hind = std::cos(at) * 3.0f * speed;
            part("right_front_leg").rotation[1] = -front;
            part("left_front_leg").rotation[1] = front;
            part("right_hind_leg").rotation[1] = -hind;
            part("left_hind_leg").rotation[1] = hind;
        } else {
            const float paddle = std::cos(step * 0.6f) * 0.5f * speed;
            xRot("right_hind_leg", paddle);
            xRot("left_hind_leg", -paddle);
            part("right_front_leg").rotation[2] = -paddle;
            part("left_front_leg").rotation[2] = paddle;
        }
    } else if (type == "strider") {
        const float s = std::min(speed, 0.25f), at = walk * 1.5f;
        EntityPart& body = part("body");
        EntityPart& left = part("left_leg");
        EntityPart& right = part("right_leg");
        body.rotation = {pose.riding ? 0.0f : pitch, pose.riding ? 0.0f : yaw, 0.4f * std::sin(at) * s};
        left.rotation[0] = std::sin(at * 0.5f) * 2.0f * s;
        right.rotation[0] = -left.rotation[0];
        left.rotation[2] = kPi / 18.0f * std::cos(at * 0.5f) * s;
        right.rotation[2] = -left.rotation[2];
        if (!baby) {  // the bristles stream back and shiver; the body bobs between the legs  (ponytail: a baby's stay still)
            const float back = -std::cos(at) * s;
            const auto bristles = [&](const std::string& side, float way) {
                part(side + "_top_bristle").rotation[2] = way * 0.87266463f + back * 0.6f + 0.1f * std::sin(age * 0.4f);
                part(side + "_middle_bristle").rotation[2] = way * 1.134464f + back * 1.2f + 0.1f * std::sin(age * 0.2f);
                part(side + "_bottom_bristle").rotation[2] = way * 1.2217305f + back * 1.3f - 0.05f * std::sin(age * 0.4f);
            };
            bristles("right", -1.0f);
            bristles("left", 1.0f);
            body.offset[1] = 2.0f - 4.0f * std::cos(at) * s;
            left.offset[1] = 8.0f - 4.0f * std::sin(at * 0.5f) * s;
            right.offset[1] = 8.0f + 4.0f * std::sin(at * 0.5f) * s;
        }
    } else if (type == "wither") {
        look("center_head");
        for (std::size_t i = 0; i < 2; ++i) part(i == 0 ? "right_head" : "left_head").rotation = {pose.sidePitch[i] * kRad, pose.sideYaw[i] * kRad, 0.0f};
        const float wave = std::cos(age * 0.1f), ribs = (0.065f + 0.05f * wave) * kPi;
        xRot("ribcage", ribs);
        part("tail").offset = {-2.0f, 6.9f + std::cos(ribs) * 10.0f, -0.5f + std::sin(ribs) * 10.0f};
        xRot("tail", (0.265f + 0.1f * wave) * kPi);
    } else if (type == "ravager") {
        EntityPart& neck = part("neck");
        if (pose.attack > 0.0f) {  // it lunges, its mouth snapping
            const float t = pose.attack, wave = (1.0f + (std::abs(std::fmod(t, 10.0f) - 5.0f) - 2.5f) / 2.5f) * 0.5f, reach = wave * wave * wave * 12.0f;
            neck.offset[2] = -6.5f + reach;
            neck.offset[1] = -7.0f - reach * std::sin(neck.rotation[0]);
            xRot("mouth", t > 5.0f ? std::sin((t - 4.0f) / 4.0f) * kPi * 0.4f : kPi / 20.0f * std::sin(kPi * t / 10.0f));
        } else {  // (RavagerModel.setupAnim: stunned it sways with its head down, roaring its mouth is open)
            const bool stunned = pose.stunned > 0.0f;
            neck.offset = {stunned ? std::sin(pose.stunned / 40.0f * 10.0f) * 3.0f : 0.0f, -7.0f + std::sin(neck.rotation[0]), 5.5f};
            neck.rotation[0] = stunned ? 0.21991149f : 0.0f;
            xRot("mouth", kPi * (stunned ? 0.05f : 0.01f));
            if (!stunned && pose.roar > 0.0f) xRot("mouth", kPi / 2.0f * std::sin((20.0f - pose.roar) / 20.0f * kPi * 0.25f));
        }
        look("head");
        const float swing = std::cos(step) * 0.4f * speed;
        for (const char* leg : {"right_hind_leg", "left_front_leg"}) xRot(leg, swing);
        for (const char* leg : {"left_hind_leg", "right_front_leg"}) xRot(leg, -swing);
    } else if (type == "hoglin" || type == "zoglin") {
        part("right_ear").rotation[2] = -0.6981317f - speed * std::sin(walk);
        part("left_ear").rotation[2] = 0.6981317f + speed * std::sin(walk);
        const float butt = 1.0f - std::abs(10.0f - 2.0f * pose.attack) / 10.0f;  // (the head down, and tossed up through a blow)
        part("head").rotation = {lerp(butt, 0.87266463f, -0.34906584f), yaw, 0.0f};
        const float swing = std::cos(walk) * 1.2f * speed;
        for (const char* leg : {"right_front_leg", "left_hind_leg"}) xRot(leg, swing);
        for (const char* leg : {"left_front_leg", "right_hind_leg"}) xRot(leg, -swing);
    } else if (type == "creaking") {
        look("head");
        if (!pose.frozen) walkBy(kCreakingWalk, walk, speed, 1.0f, 1.0f);
        if (pose.attack > 0.0f) play(kCreakingAttack, 15.0f - pose.attack);
        if (pose.twitch > 0.0f) play(kCreakingInvulnerable, pose.twitch);
    } else if (type == "snow_golem") {
        const float turn = yaw * 0.25f, s = std::sin(turn), c = std::cos(turn);
        part("upper_body").rotation[1] = turn;
        EntityPart& left = part("left_arm");
        EntityPart& right = part("right_arm");
        left.rotation[1] = turn;
        right.rotation[1] = turn + kPi;
        left.offset[0] = c * 5.0f, left.offset[2] = -s * 5.0f;
        right.offset[0] = -c * 5.0f, right.offset[2] = s * 5.0f;
    } else if (type == "copper_golem") {
        look("head");
        walkBy(pose.holding ? kCopperGolemWalkItem : kCopperGolemWalk, walk, speed, 2.0f, 2.5f);
        if (pose.holding) {
            for (const float side : {1.0f, -1.0f}) {
                EntityPart& arm = part(side > 0.0f ? "left_arm" : "right_arm");
                arm.rotation[0] = std::min(arm.rotation[0], -0.87266463f);
                arm.rotation[1] = side * std::max(side * arm.rotation[1], 0.1134464f);
                arm.rotation[2] = side * std::max(side * arm.rotation[2], 0.064577185f);
            }
        }
        if (pose.atChest > 0.0f) play(pose.holding ? kCopperGolemChestInteractionItemDrop : kCopperGolemChestInteractionNoitemGet, pose.atChest);
        else if (m.clip == MobClip::Idle) play(kCopperGolemIdle, clipTicks);
    } else if (type == "camel" || type == "camel_husk") {
        EntityPart& head = part("head");
        const float down = pose.dashCooldown > 0.0f ? std::clamp(std::clamp(pose.headPitch, -25.0f, 45.0f) + 45.0f * pose.dashCooldown / 55.0f, -25.0f, 70.0f) : std::clamp(pose.headPitch, -25.0f, 45.0f);
        head.rotation[0] = down * kRad;
        head.rotation[1] = std::clamp(pose.headYaw, -30.0f, 30.0f) * kRad;
        walkBy(kCamelWalk, walk, speed, 2.0f, 2.5f);
        if (m.clip == MobClip::Sit) play(baby ? kCamelBabySitPose : kCamelSitPose, clipTicks);
        else if (m.clip == MobClip::SitDown) play(baby ? kCamelBabySit : kCamelSit, clipTicks);
        else if (m.clip == MobClip::StandUp) play(baby ? kCamelBabyStandup : kCamelStandup, clipTicks);
        else if (m.clip == MobClip::Dash) play(kCamelDash, clipTicks);
        else if (m.clip == MobClip::Idle) play(kCamelIdle, clipTicks);
    } else if (type == "rabbit") {  // ponytail: a baby hops by the grown one's keyframes
        if (m.clip != MobClip::HeadTilt) look("head");
        if (m.clip == MobClip::Hop) play(kRabbitHop, clipTicks);
        else if (m.clip == MobClip::HeadTilt) play(kRabbitIdleHeadTilt, clipTicks);
    } else if (type.find("nautilus") != std::string::npos) {
        part("body").rotation = {std::clamp(pose.headPitch, -10.0f, 10.0f) * kRad, std::clamp(pose.headYaw, -10.0f, 10.0f) * kRad, 0.0f};
        walkBy(kNautilusSwimming, walk + age / 5.0f, speed + 0.2f, 2.0f, 3.0f);
    } else if (type == "enderman") {
        for (const char* limb : {"right_arm", "left_arm", "right_leg", "left_leg"}) {
            EntityPart& p = part(limb);
            if (!pose.riding || p.name.ends_with("arm")) p.rotation[0] = std::clamp(p.rotation[0] * 0.5f, -0.4f, 0.4f);
        }
        if (pose.holding) {  // (a block in its arms)
            part("right_arm").rotation = {-0.5f, 0.0f, 0.05f};
            part("left_arm").rotation = {-0.5f, 0.0f, -0.05f};
        }
        if (pose.angry) {  // its jaw drops
            part("head").offset[1] -= 5.0f;
            part("hat").offset[1] += 5.0f;
        }
    } else if (type == "allay") {
        EntityPart& root = part("root");
        EntityPart& head = part("head");
        const float run = std::min(speed / 0.3f, 1.0f), rest = 1.0f - run, held = lerp(partial, static_cast<float>(m.heldO), static_cast<float>(m.held)) / 5.0f;
        const float flap = std::cos(age * 20.0f * kRad + walk) * kPi * 0.15f + speed, drift = age * 9.0f * kRad;
        if (pose.dancing) {
            const float beat = std::cos(age * 8.0f * kRad + speed), turn = lerp(partial, static_cast<float>(m.spunO), static_cast<float>(m.spun)) / 15.0f;
            if (m.danced % 55 < 15) root.rotation[1] = 4.0f * kPi * turn;
            root.rotation[2] = beat * 16.0f * kRad * (1.0f - turn);
            head.rotation[1] = beat * 30.0f * kRad * (1.0f - turn);
            head.rotation[2] = beat * 14.0f * kRad * (1.0f - turn);
        } else {
            look("head");
        }
        part("right_wing").rotation[0] = part("left_wing").rotation[0] = 0.43633232f * rest;
        part("right_wing").rotation[1] = -kPi / 4.0f + flap;
        part("left_wing").rotation[1] = kPi / 4.0f - flap;
        xRot("body", run * kPi / 4.0f);
        root.offset[1] += std::cos(drift) * 0.25f * rest;
        const float forward = held * lerp(run, -kPi / 3.0f, -1.134464f), out = 0.43633232f - std::cos(drift + kPi * 1.5f) * kPi * 0.075f * rest * (1.0f - held);
        part("right_arm").rotation = {forward, 0.27925268f * held, out};
        part("left_arm").rotation = {forward, -0.27925268f * held, -out};
    } else if (type == "bogged" && pose.sheared) {
        part("mushrooms").scale = {0.0f, 0.0f, 0.0f};
    } else if (type == "witch") {
        xRot("right_leg", part("right_leg").rotation[0] * 0.5f);
        xRot("left_leg", part("left_leg").rotation[0] * 0.5f);
        EntityPart& nose = part("nose");
        const float at = age * 0.01f * static_cast<float>(pose.id % 10);
        nose.rotation = {std::sin(at) * 4.5f * kRad, 0.0f, std::cos(at) * 2.5f * kRad};
        if (pose.holding) nose.offset = {0.0f, 1.0f, -1.5f}, nose.rotation[0] = -0.9f;
    } else if (type == "piglin" || type == "piglin_brute" || type == "zombified_piglin") {  // (their ears, 30 degrees out)
        const float at = age * 0.1f + walk * 0.5f, wide = 0.08f + speed * 0.4f;
        part("left_ear").rotation[2] = -kPi / 6.0f - std::cos(at * 1.2f) * wide;
        part("right_ear").rotation[2] = kPi / 6.0f + std::cos(at) * wide;
    } else if (type == "wolf") {
        EntityPart& tail = part("tail");
        tail.rotation[0] = pose.tailAngle;
        tail.rotation[1] = pose.angry ? 0.0f : std::cos(step) * 1.4f * speed;
    } else if (type == "cat" || type == "ocelot") {
        if (!pose.sitting) {
            const float swing = std::cos(step) * speed;
            for (const char* leg : {"left_hind_leg", "right_front_leg"}) xRot(leg, swing);
            for (const char* leg : {"right_hind_leg", "left_front_leg"}) xRot(leg, -swing);
            if (!baby) xRot("tail2", 1.7278761f + kPi / 4.0f * std::cos(walk) * speed);
        }
    } else if (EntityPart* headParts = model.find("head_parts"); headParts != nullptr) {  // the horse family but llamas and camels: head, legs, tail, and rearing
        const float g = std::min(1.0f, pose.stand), h = 1.0f - g;
        const float nod = pitch + (speed > 0.2f ? std::cos(walk * 0.8f) * 0.15f * speed : 0.0f), turn = std::clamp(pose.headYaw, -20.0f, 20.0f) * kRad;
        headParts->rotation[0] = g * (0.2617994f + nod) + h * (kPi / 6.0f + nod);
        headParts->rotation[1] = turn;
        headParts->offset[1] += g * -8.0f;
        headParts->offset[2] = lerp(g, headParts->offset[2], -4.0f);
        EntityPart& body = part("body");
        body.rotation[0] = g * -kPi / 4.0f + h * body.rotation[0];
        const float swing = std::cos((pose.inWater ? 0.2f : 1.0f) * step + kPi), kick = std::cos(age * 0.6f + kPi);
        for (const float side : {1.0f, -1.0f}) {
            EntityPart& front = part(side > 0.0f ? "left_front_leg" : "right_front_leg");
            front.offset[1] -= 12.0f * g;
            front.offset[2] += 4.0f * g;
            front.rotation[0] = (-kPi / 3.0f + side * kick) * g + side * swing * 0.8f * speed * h;
            part(side > 0.0f ? "left_hind_leg" : "right_hind_leg").rotation[0] = 0.2617994f * g - side * swing * 0.5f * speed * h;
        }
        EntityPart& tail = part("tail");
        const float size = baby ? 0.5f : 1.0f;
        tail.rotation[0] = (baby ? -kPi / 2.0f : 0.0f) + kPi / 6.0f + speed * 0.75f;
        tail.offset[1] += speed * size;
        tail.offset[2] += speed * 2.0f * size;
    } else if (type == "warden") {
        look("head");
        EntityPart& head = part("head");
        EntityPart& body = part("body");
        const float s = std::min(0.5f, 3.0f * speed), at = walk * 0.8662f, c = std::cos(at), sn = std::sin(at), less = std::min(0.35f, s);
        const float ic = std::cos(age * 0.1f), is = std::sin(age * 0.1f);
        head.rotation[2] += 0.3f * sn * s + 0.06f * ic;
        head.rotation[0] += 1.2f * std::cos(at + kPi / 2.0f) * less + 0.06f * is;
        body.rotation[2] = 0.1f * sn * s + 0.025f * is;
        body.rotation[0] = c * less + 0.025f * ic;
        xRot("left_leg", c * s);
        xRot("right_leg", -c * s);
        part("left_arm").rotation = {-0.8f * c * s, 0.0f, 0.0f};
        part("right_arm").rotation = {-0.8f * sn * s, 0.0f, 0.0f};
        const float feelers = pose.tendrils * std::cos(age * 2.25f) * kPi * 0.1f;
        xRot("left_tendril", feelers);
        xRot("right_tendril", -feelers);
        // ponytail: no blow a server's warden strikes shows (its keyframes run by the ticks of one simulated here)
    } else if (type == "axolotl" && !baby) {  // ponytail: a baby only turns its head
        const auto eased = [&](float now, float old) { return 0.5f - 0.5f * std::cos(kPi * lerp(partial, old, now)); };
        const float dead = eased(m.dead, m.deadO), water = eased(m.water, m.waterO), ground = eased(m.ground, m.groundO), moving = eased(m.moving, m.movingO);
        EntityPart &body = part("body"), &head = part("head"), &tail = part("tail"), &top = part("top_gills"), &gillL = part("left_gills"), &gillR = part("right_gills");
        EntityPart &hind = part("left_hind_leg"), &front = part("left_front_leg"), &hindR = part("right_hind_leg"), &frontR = part("right_front_leg");
        const auto add = [](EntityPart& p, float x, float y, float z, float by) {
            p.rotation[0] += x * by;
            p.rotation[1] += y * by;
            p.rotation[2] += z * by;
        };
        const auto gills = [&](float up, float out, float by) {
            add(top, up, 0.0f, 0.0f, by);
            add(gillL, 0.0f, out, 0.0f, by);
            add(gillR, 0.0f, -out, 0.0f, by);
        };
        head.rotation = {0.0f, 0.0f, 0.0f};
        body.rotation[1] += yaw;
        if (const float by = std::min(moving, water); by > 1.0e-5f) {  // swimming
            const float s = std::sin(age * 0.33f), c = std::cos(age * 0.33f);
            add(body, pitch + 0.13f * s, 0.0f, 0.0f, by);
            add(head, -0.234f * s, 0.0f, 0.0f, by);
            body.offset[1] -= 0.45f * c * by;
            gills(-0.5f * s - 0.8f, 0.3f * s + 0.9f, by);
            add(tail, 0.0f, 0.3f * std::cos(age * 0.297f), 0.0f, by);
            add(hind, 1.8849558f, -0.4f * s, kPi / 2.0f, by);
            add(front, 1.8849558f, -0.2f * c - 0.1f, kPi / 2.0f, by);
        }
        if (const float by = std::min(1.0f - moving, water); by > 1.0e-5f) {  // hanging in the water
            const float c = std::cos(age * 0.075f), nod = -0.15f + 0.075f * c;
            add(body, nod, 0.0f, 0.0f, by);
            add(head, -nod, 0.0f, 0.0f, by);
            body.offset[1] -= std::sin(age * 0.075f) * 0.15f * by;
            gills(0.2f * c, -0.3f * c - 0.19f, by);
            add(hind, 2.3561945f - c * 0.11f, 0.47123894f, 1.7278761f, by);
            add(front, kPi / 4.0f - c * 0.2f, 2.042035f, 0.0f, by);
            add(tail, 0.0f, 0.5f * c, 0.0f, by);
        }
        if (const float by = std::min(moving, ground); by > 1.0e-5f) {  // crawling
            const float s = std::sin(age * 0.11f), c = std::cos(age * 0.11f), sway = (c * c - 2.0f * c) / 5.0f, gill = 0.6f - 0.08f * (c * c + 2.0f * s);
            add(head, 0.0f, 0.09f * c, 0.0f, by);
            add(tail, 0.0f, 0.09f * c, 0.0f, by);
            gills(gill, -gill, by);
            add(hind, 0.9424779f, 1.5f - sway, -0.1f, by);
            add(front, 1.0995574f, kPi / 2.0f - 0.7f * c, 0.0f, by);
            add(hindR, 0.9424779f, -1.0f - sway, 0.0f, by);
            add(frontR, 1.0995574f, -kPi / 2.0f - 0.7f * c, 0.0f, by);
        }
        if (const float by = std::min(1.0f - moving, ground); by > 1.0e-5f) {  // lying still
            const float s = std::sin(age * 0.09f), c = std::cos(age * 0.09f), breath = s * s - 2.0f * s, gill = 0.6f + 0.05f * (c * c - 3.0f * s);
            add(head, -0.09f * breath, 0.0f, -0.2f, by);
            add(tail, 0.0f, -0.1f + 0.1f * breath, 0.0f, by);
            gills(gill, -gill, by);
            add(hind, 1.1f, 1.0f, 0.0f, by);
            add(front, 0.8f, 2.3f, -0.5f, by);
        }
        if (dead > 1.0e-5f) {  // playing dead, on its side
            add(hind, 1.4137167f, 1.0995574f, kPi / 4.0f, dead);
            add(front, kPi / 4.0f, 2.042035f, 0.0f, dead);
            add(body, -0.15f, 0.0f, 0.35f, dead);
        }
        const float mirror = 1.0f - std::min(ground, moving);  // (the right legs as the left ones, but crawling)
        add(hindR, hind.rotation[0], -hind.rotation[1], -hind.rotation[2], mirror);
        add(frontR, front.rotation[0], -front.rotation[1], -front.rotation[2], mirror);
    }
}

}  // namespace falcon
