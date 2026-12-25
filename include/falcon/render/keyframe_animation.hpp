#pragma once

#include "falcon/render/entity_model.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace falcon {

// An AnimationDefinition of the game (net.minecraft.client.animation): how long it is, whether it loops, and per model part the keyframes of
// its rotation (degrees), position (model pixels, as posVec is given) or scale ('R', 'P', 'S').
struct Keyframe {
    float time, x, y, z;
    bool catmullRom;  // AnimationChannel.Interpolations.CATMULLROM, else LINEAR
};
struct KeyframeChannel {
    std::string part;
    char target;
    std::vector<Keyframe> keys;
};
struct KeyframeAnimation {
    float length = 0.0f;
    bool looping = false;
    std::vector<KeyframeChannel> channels;
};

// KeyframeAnimations.animate: the animation `seconds` in (wrapped when it loops), added onto the parts of `model` (named anywhere in it).
// scale: how much of it (KeyframeAnimation.applyWalk: the walk speed times a factor, at most 1).
void applyKeyframes(EntityPart& model, const KeyframeAnimation& animation, float seconds, float scale = 1.0f);

// The ones Firecrest plays, and what the game calls each. Their keyframes are the game's, so they are not in this repository: they are read from
// keyframe-animations.txt in the game data, which is made from the player's own .jar (tools/animation_reader.hpp).
#define FALCON_KEYFRAME_ANIMATIONS(X) \
    X(kArmadilloRollOut, "ArmadilloAnimation.ARMADILLO_ROLL_OUT") \
    X(kArmadilloRollUp, "ArmadilloAnimation.ARMADILLO_ROLL_UP") \
    X(kArmadilloPeek, "ArmadilloAnimation.ARMADILLO_PEEK") \
    X(kArmadilloWalk, "ArmadilloAnimation.ARMADILLO_WALK") \
    X(kBatFlying, "BatAnimation.BAT_FLYING") \
    X(kBatResting, "BatAnimation.BAT_RESTING") \
    X(kBreezeIdle, "BreezeAnimation.IDLE") \
    X(kBreezeInhale, "BreezeAnimation.INHALE") \
    X(kBreezeJump, "BreezeAnimation.JUMP") \
    X(kBreezeShoot, "BreezeAnimation.SHOOT") \
    X(kBreezeSlide, "BreezeAnimation.SLIDE") \
    X(kBreezeSlideBack, "BreezeAnimation.SLIDE_BACK") \
    X(kCamelDash, "CamelAnimation.CAMEL_DASH") \
    X(kCamelIdle, "CamelAnimation.CAMEL_IDLE") \
    X(kCamelSit, "CamelAnimation.CAMEL_SIT") \
    X(kCamelSitPose, "CamelAnimation.CAMEL_SIT_POSE") \
    X(kCamelStandup, "CamelAnimation.CAMEL_STANDUP") \
    X(kCamelBabySit, "CamelBabyAnimation.CAMEL_BABY_SIT") \
    X(kCamelBabySitPose, "CamelBabyAnimation.CAMEL_BABY_SIT_POSE") \
    X(kCamelBabyStandup, "CamelBabyAnimation.CAMEL_BABY_STANDUP") \
    X(kCamelWalk, "CamelAnimation.CAMEL_WALK") \
    X(kCopperGolemChestInteractionItemDrop, "CopperGolemAnimation.COPPER_GOLEM_CHEST_INTERACTION_ITEM_DROP") \
    X(kCopperGolemChestInteractionNoitemGet, "CopperGolemAnimation.COPPER_GOLEM_CHEST_INTERACTION_NOITEM_GET") \
    X(kCopperGolemIdle, "CopperGolemAnimation.COPPER_GOLEM_IDLE") \
    X(kCopperGolemWalk, "CopperGolemAnimation.COPPER_GOLEM_WALK") \
    X(kCopperGolemWalkItem, "CopperGolemAnimation.COPPER_GOLEM_WALK_ITEM") \
    X(kCreakingAttack, "CreakingAnimation.CREAKING_ATTACK") \
    X(kCreakingInvulnerable, "CreakingAnimation.CREAKING_INVULNERABLE") \
    X(kCreakingWalk, "CreakingAnimation.CREAKING_WALK") \
    X(kFrogSwim, "FrogAnimation.FROG_SWIM") \
    X(kFrogTongue, "FrogAnimation.FROG_TONGUE") \
    X(kFrogWalk, "FrogAnimation.FROG_WALK") \
    X(kNautilusSwimming, "NautilusAnimation.SWIMMING") \
    X(kRabbitHop, "RabbitAnimation.HOP") \
    X(kRabbitIdleHeadTilt, "RabbitAnimation.IDLE_HEAD_TILT") \
    X(kSnifferDig, "SnifferAnimation.SNIFFER_DIG") \
    X(kSnifferWalk, "SnifferAnimation.SNIFFER_WALK") \
    X(kWardenAttack, "WardenAnimation.WARDEN_ATTACK") \
    X(kWardenDig, "WardenAnimation.WARDEN_DIG") \
    X(kWardenEmerge, "WardenAnimation.WARDEN_EMERGE") \
    X(kWardenRoar, "WardenAnimation.WARDEN_ROAR") \
    X(kWardenSniff, "WardenAnimation.WARDEN_SNIFF") \
    X(kWardenSonicBoom, "WardenAnimation.WARDEN_SONIC_BOOM")
#define X(name, key) extern KeyframeAnimation name;
FALCON_KEYFRAME_ANIMATIONS(X)
#undef X

// Reads them, once for a folder. False when any is missing: those are empty and move nothing (the mob stands still where it would play).
bool loadKeyframeAnimations(const std::filesystem::path& gameDataDir);

}  // namespace falcon
