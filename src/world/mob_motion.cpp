#include "falcon/world/mob_motion.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {
constexpr float kPi = 3.14159265358979f;
}

float MobMotion::random() {
    seed = seed * 1664525u + 1013904223u;
    return static_cast<float>(seed >> 8) / 16777216.0f;
}

void MobMotion::tick(std::string_view species, const MobMotionInput& in) {
    ++age;
    if (clip != MobClip::None && age >= clipEnd) play(MobClip::None);
    const auto toward = [](float& now, float& old, bool on, float up, float down) {
        old = now;
        now = on ? std::min(1.0f, now + up) : std::max(0.0f, now - down);
    };
    // Something for its own sake now and then, `every` ticks and up to 40 more apart.
    const auto idles = [&](MobClip c, int length, int every) {
        if (nextIdle == 0) nextIdle = age + every + static_cast<int>(random() * 40.0f);
        if (age < nextIdle || (clip != MobClip::None && clip != c)) return;
        nextIdle = age + every + static_cast<int>(random() * 40.0f);
        play(MobClip::None);
        play(c, length);
    };
    if (species == "slime" || species == "magma_cube" || species == "sulfur_cube") {  // AbstractCubeMob.tick: flat on landing, long as it leaps
        squishO = squish;
        squish += (squishTo - squish) * 0.5f;
        if (in.onGround != wasOnGround) squishTo = in.onGround ? -0.5f : 1.0f;
        wasOnGround = in.onGround;
        squishTo *= species == "magma_cube" ? 0.9f : 0.6f;
    } else if (species == "chicken") {  // Chicken.aiStep: the wings beat while it is off the ground
        flapO = flap, flapSpeedO = flapSpeed;
        flapSpeed = std::clamp(flapSpeed + (in.onGround ? -0.3f : 1.2f), 0.0f, 1.0f);
        if (!in.onGround && flapping < 1.0f) flapping = 1.0f;
        flapping *= 0.9f;
        flap += flapping * 2.0f;
    } else if (species == "squid" || species == "glow_squid") {  // Squid.aiStep: a stroke of the tentacles, then it glides; it lies along its way and turns about it
        if (beatSpeed == 0.0f) beatSpeed = 0.2f / (random() + 1.0f);
        tentacleO = tentacle, tiltO = tilt, spinO = spin;
        beat += beatSpeed;
        if (beat > 2.0f * kPi) {
            beat -= 2.0f * kPi;
            if (random() < 0.1f) beatSpeed = 0.2f / (random() + 1.0f);
        }
        if (in.inWater) {
            tentacle = 0.0f;
            if (beat < kPi) {
                const float at = beat / kPi;
                tentacle = std::sin(at * at * kPi) * kPi * 0.25f;
                spinSpeed = at > 0.75f ? 1.0f : spinSpeed * 0.8f;
            } else {
                spinSpeed *= 0.99f;
            }
            spin += kPi * spinSpeed * 1.5f;
            const float flat = static_cast<float>(std::sqrt(in.vx * in.vx + in.vz * in.vz));
            tilt += (-std::atan2(flat, static_cast<float>(in.vy)) * 180.0f / kPi - tilt) * 0.1f;
        } else {
            tentacle = std::abs(std::sin(beat)) * kPi * 0.25f;
            tilt += (-90.0f - tilt) * 0.02f;
        }
    } else if (species == "bee") {
        toward(roll, rollO, in.rolling, 0.2f, 0.24f);
    } else if (species == "allay") {  // Allay.tick: dancing it spins for 15 ticks of every 55
        heldO = held, spunO = spun;
        held = std::clamp(held + (in.holding ? 1 : -1), 0, 5);
        danced = in.dancing ? danced + 1 : 0;
        spun = in.dancing ? std::clamp(spun + (danced % 55 < 15 ? 1 : -1), 0, 15) : 0;
        if (!in.dancing) spunO = 0;
    } else if (species == "axolotl") {  // Axolotl.tickAdultAnimations: half a second from one way of being to the next
        toward(dead, deadO, in.playingDead, 0.1f, 0.1f);
        toward(water, waterO, !in.playingDead && in.inWater, 0.1f, 0.1f);
        toward(ground, groundO, !in.playingDead && !in.inWater && in.onGround, 0.1f, 0.1f);
        toward(moving, movingO, in.moving, 0.1f, 0.1f);
    } else if (species == "rabbit") {
        idles(MobClip::HeadTilt, 80, 180);
    } else if (species == "camel" || species == "camel_husk") {
        idles(MobClip::Idle, 80, 80);
    } else if (species == "copper_golem") {
        idles(MobClip::Idle, 70, 200);
    }
}

}  // namespace falcon
