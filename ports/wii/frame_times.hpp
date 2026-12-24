#pragma once

#include <array>

namespace falcon::wii {

// How long the frames stayed on the TV, in retraces (1: 60 a second, 2: 30, ... the last: that many or more), and the retraces that had
// no new frame: the CPU was still making it, or the GPU still drawing it. (gx_gl.cpp counts, platform_wii.cpp logs.)
struct FrameTimes {
    std::array<int, 6> held{};
    int lateCpu = 0, lateGpu = 0;
};
FrameTimes takeFrameTimes();

}  // namespace falcon::wii
