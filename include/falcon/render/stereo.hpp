#pragma once

#include <algorithm>
#include <array>
#include <cmath>

// The 3DS's 3D: where the two eyes' pictures meet. What is as far off as the nearest thing in view lies on the screen and the rest behind it, so that
// nothing comes so far out that eyes cannot put it together: a wall one stood at was 18 pixels from one eye to the other (Ty, 2026-12-26).
namespace falcon {

inline constexpr float kNearestMost = 1.0f, kNearestLeast = 0.25f;  // blocks

struct Stereo {
    float nearest = kNearestMost;  // along the view, in blocks (GameSession::measureNearest)
    bool hand = false;             // what is drawn now is the hand and what it holds: a little depth of its own, about the screen
};
inline Stereo stereo;

// {x, y}: a corner w blocks off is moved by (x * w + y) / w of what the horizon is. A straight line of w, so that a face merged from many blocks, which only has
// corners at its ends, moves as the small ones beside it do. x is a little over 1: the world from 16 blocks on is drawn as if endlessly far, once for
// both eyes, and there the two are less than a third of a pixel apart.
[[nodiscard]] inline std::array<float, 2> stereoLine(const Stereo& s) {
    if (s.hand) return {0.25f, -0.14f};
    return {1.0f + 0.05f * s.nearest, -s.nearest};
}

// `now` on its way to `wanted`, `seconds` later: quick when something comes near, slow when it goes.
[[nodiscard]] inline float nearestLater(float now, float wanted, float seconds) {
    wanted = std::clamp(wanted, kNearestLeast, kNearestMost);
    return now + (wanted - now) * (1.0f - std::exp(-seconds / (wanted < now ? 0.08f : 0.35f)));
}

}  // namespace falcon
