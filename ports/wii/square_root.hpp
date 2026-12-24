// The square root of a double, exactly as the library's (correctly rounded), from an estimate of 1 / sqrt(x): the Wii's CPU has no square root
// and newlib works it out bit by bit, which was 4 % of the time chunks take. `estimate` must be good to 1 in 4096 (the CPU's frsqrte is).
#pragma once

#include <cmath>

namespace falcon::wii {

// x from 1e-200 to 1e200 (the caller keeps the rest: zero, negatives, infinity). Needs a fused multiply and add, which the CPU has.
inline double rootFromEstimate(double x, double estimate) {
    double g = x * estimate, h = 0.5 * estimate;  // near sqrt(x) and 1 / (2 sqrt(x)); each step doubles the bits that are right
    for (int i = 0; i < 3; ++i) {
        const double r = std::fma(-g, h, 0.5);
        g = std::fma(g, r, g);
        h = std::fma(h, r, h);
    }
    return std::fma(std::fma(-g, g, x), h, g);  // what is left of x after g * g, exactly, rounds the last bit right
}

}  // namespace falcon::wii
