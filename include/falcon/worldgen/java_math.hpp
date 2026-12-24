#pragma once

// The few java.lang.Math / Mth behaviours the terrain code depends on, written out so they behave the same in C++
// (NaN handling, signed zeros, saturating double -> int conversion).

#include <climits>
#include <cmath>
#include <cstdint>

namespace falcon::worldgen {

// (int)d with Java's saturating d2i: NaN -> 0, >= 2^31 -> INT_MAX, <= -2^31 -> INT_MIN.
[[nodiscard]] inline std::int32_t javaD2I(double d) {
    if (d > -2147483648.0 && d < 2147483647.0) return static_cast<std::int32_t>(d);
    if (d != d) return 0;
    return d > 0.0 ? INT_MAX : INT_MIN;
}

// Mth.floor(double) = (int)Math.floor(d)
[[nodiscard]] inline std::int32_t javaFloor(double d) {
    // In range, floor(d) is the truncation corrected for negative fractions (no libm call); the rest saturates like d2i.
    if (d > -2147483648.0 && d < 2147483647.0) {
        const auto i = static_cast<std::int32_t>(d);
        return i - (d < static_cast<double>(i) ? 1 : 0);
    }
    return javaD2I(std::floor(d));
}
// Mth.floor(float) = (int)Math.floor((double)f)
[[nodiscard]] inline std::int32_t javaFloorF(float f) { return javaD2I(std::floor(static_cast<double>(f))); }

// Math.min / Math.max (float): NaN propagates, min(-0, +0) = -0, max(-0, +0) = +0.
[[nodiscard]] inline float jmin(float a, float b) {
    if (a < b) return a;
    if (b < a) return b;
    if (a != a) return a;
    if (b != b) return b;
    if (a == 0.0f) return std::signbit(a) ? a : b;  // both zero: the negative one wins
    return a;
}
[[nodiscard]] inline float jmax(float a, float b) {
    if (a > b) return a;
    if (b > a) return b;
    if (a != a) return a;
    if (b != b) return b;
    if (a == 0.0f) return std::signbit(a) ? b : a;  // both zero: the positive one wins
    return a;
}

// Mth.clamp(float, lo, hi) = (x < lo) ? lo : Math.min(x, hi)
[[nodiscard]] inline float clampf(float x, float lo, float hi) { return x < lo ? lo : jmin(x, hi); }

// Mth.lerp(float t, float a, float b) = a + t * (b - a), every operation rounded to float (build with -ffp-contract=off).
[[nodiscard]] inline float lerpf(float t, float a, float b) { return a + t * (b - a); }
// Mth.sin and Mth.cos: 26.4's 65536-entry table, rounded to the nearest entry. The table would be 256 KB, and the library's sine and a 64-bit conversion are
// slow on the Wii: a short series gives every entry to the bit (testMthSin).
[[nodiscard]] inline float mthSinIndex(std::uint32_t i) {
    const std::uint32_t quarter = (i + 8192u) >> 14;  // (the nearest quarter turn, and what is left: at most an eighth of a turn)
    const double x = static_cast<double>(static_cast<std::int32_t>(i) - static_cast<std::int32_t>(quarter << 14)) / 10430.378350470453;
    const double z = x * x;
    const double v = (quarter & 1u) == 0
                         ? x + x * z * (-1.66666666666666324348e-01 + z * (8.33333333332248946124e-03 + z * (-1.98412698298579493134e-04 + z * (2.75573137070700676789e-06 + z * -2.50507602534068634195e-08))))
                         : 1.0 - z * (0.5 - z * (4.16666666666666019037e-02 + z * (-1.38888888888741095749e-03 + z * (2.48015872894767294178e-05 + z * (-2.75573143513906633035e-07 + z * 2.08757232129817482790e-09)))));
    return static_cast<float>((quarter & 2u) == 0 ? v : 0.0 - v);
}
[[nodiscard]] inline float mthSinEntry(double at) {
    const double nearest = at + 0.5;  // (never below 0)
    return mthSinIndex((nearest < 2147483648.0 ? static_cast<std::uint32_t>(static_cast<std::int32_t>(nearest)) : static_cast<std::uint32_t>(static_cast<std::int64_t>(nearest))) & 65535u);
}
[[nodiscard]] inline float mthSin(double angle) { return angle >= 0.0 ? mthSinEntry(angle * 10430.378350470453) : -mthSinEntry(-angle * 10430.378350470453); }
[[nodiscard]] inline float mthCos(double angle) { return mthSinEntry(std::abs(angle) * 10430.378350470453 + 16384.0); }
[[nodiscard]] inline float weigh(float t, float a, float b) { return (1.0f - t) * a + t * b; }  // (26.4's Upscaler: rounds otherwise than lerpf)

[[nodiscard]] inline std::int32_t floorDiv(std::int32_t a, std::int32_t b) {
    std::int32_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) --q;
    return q;
}
[[nodiscard]] inline std::int32_t floorMod(std::int32_t a, std::int32_t b) { return a - floorDiv(a, b) * b; }

}  // namespace falcon::worldgen
