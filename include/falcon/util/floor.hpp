#pragma once

namespace falcon {

// static_cast<int>(std::floor(v)) for what fits an int: a compare in place of a call (the consoles' processors have no instruction for it, and the
// mobs and what falls ask it hundreds of times a tick).
[[nodiscard]] constexpr int floorToInt(double v) {
    const int i = static_cast<int>(v);
    return v < static_cast<double>(i) ? i - 1 : i;
}
static_assert(floorToInt(-0.0) == 0 && floorToInt(2.99) == 2 && floorToInt(3.0) == 3 && floorToInt(-0.01) == -1 && floorToInt(-3.0) == -3 && floorToInt(-3.5) == -4);

}  // namespace falcon
