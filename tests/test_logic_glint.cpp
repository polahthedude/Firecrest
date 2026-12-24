// The enchantment glint's scroll (TextureTransform.setupGlintTexturing, world/enchantments.hpp).
#include "falcon/world/enchantments.hpp"
#include "test_logic.hpp"

#include <cmath>

using namespace falcon;

void testGlintUv() {
    const auto approx = [](float a, float b) { return std::abs(a - b) < 1e-5f; };
    // 123456 ms at speed 0.5: 493824 ticks; offsets 53824 / 110000 and 13824 / 30000.
    const float o0 = 53824.0f / 110000.0f, o1 = 13824.0f / 30000.0f;
    const auto origin = glintUv(0.0f, 0.0f, 0.16f, 123456.0, 0.5f);
    LCHECK(approx(origin[0], -o0) && approx(origin[1], o1));
    // One unit along u at scale 8: turned 10 degrees and scaled.
    const auto along = glintUv(1.0f, 0.0f, 8.0f, 123456.0, 0.5f);
    LCHECK(approx(along[0], 8.0f * std::cos(3.14159265f / 18.0f) - o0) && approx(along[1], 8.0f * std::sin(3.14159265f / 18.0f) + o1));
    // Glint Speed 0: no scroll at any time.
    const auto still = glintUv(0.5f, 0.25f, 0.5f, 98765432.0, 0.0f);
    const auto still2 = glintUv(0.5f, 0.25f, 0.5f, 1.0, 0.0f);
    LCHECK(approx(still[0], still2[0]) && approx(still[1], still2[1]));
}
