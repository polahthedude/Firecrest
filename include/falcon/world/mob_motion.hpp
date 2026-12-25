#pragma once

#include <cstdint>
#include <limits>
#include <string_view>

namespace falcon {

// A moment of a mob that the game plays as a keyframed animation.
enum class MobClip : std::uint8_t { None, Shoot, Inhale, Jump, Slide, Hop, HeadTilt, Idle, Dash, Sit, Attack, SitDown, StandUp };

// What a mob does this tick, as far as its looks go by it.
struct MobMotionInput {
    bool onGround = true, inWater = false;
    bool playingDead = false;  // an axolotl
    bool dancing = false, holding = false;  // an allay
    bool rolling = false;      // a bee about to sting
    bool moving = false;       // it walks, swims or turns
    double vx = 0.0, vy = 0.0, vz = 0.0;
};

// The looks of a mob that go on from tick to tick and that nothing but its picture depends on (what the game's client keeps in the entity: a slime's
// squish, a squid's tentacles, a chicken's wings, the animation states). The same for a mob simulated here and one a server tells about; MobPose
// carries it to the renderer. ...O: the last tick's.
struct MobMotion {
    int age = 0;
    std::uint32_t seed = 0;
    MobClip clip = MobClip::None;
    int clipAge = 0, clipEnd = 0;  // the tick it began, and the one it is over at
    int slideEnd = -100;           // a breeze: when its last slide ended
    int nextIdle = 0;              // a rabbit, camel or copper golem: when it next does something for its own sake
    bool wasOnGround = true;
    float squish = 0.0f, squishO = 0.0f, squishTo = 0.0f;                                         // a slime, magma or sulfur cube
    float flap = 0.0f, flapO = 0.0f, flapSpeed = 0.0f, flapSpeedO = 0.0f, flapping = 1.0f;        // a chicken
    float beat = 0.0f, beatSpeed = 0.0f, spinSpeed = 0.0f;                                        // a squid: where in its stroke (0..2 pi) it is
    float tentacle = 0.0f, tentacleO = 0.0f, tilt = 0.0f, tiltO = 0.0f, spin = 0.0f, spinO = 0.0f;  // (radians; degrees; degrees)
    float roll = 0.0f, rollO = 0.0f;                                                              // a bee, 0..1
    int danced = 0, spun = 0, spunO = 0, held = 0, heldO = 0;                                     // an allay
    float dead = 0.0f, deadO = 0.0f, water = 0.0f, waterO = 0.0f, ground = 0.0f, groundO = 0.0f, moving = 0.0f, movingO = 0.0f;  // an axolotl, 0..1

    // Plays `c` for that many ticks; one that plays already goes on.
    void play(MobClip c, int ticks = std::numeric_limits<int>::max() / 2) {
        if (c != clip) {
            if (clip == MobClip::Slide) slideEnd = age;
            clip = c;
            clipAge = age;
        }
        clipEnd = age + ticks;
    }
    // Once a tick; `species` without the namespace.
    void tick(std::string_view species, const MobMotionInput& in);

private:
    float random();
};

}  // namespace falcon
