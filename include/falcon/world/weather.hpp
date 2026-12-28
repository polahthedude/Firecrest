#pragma once

#include "falcon/assets/nbt.hpp"

#include <random>

namespace falcon {

// The weather of a world with a sky (ServerLevel.advanceWeatherCycle and the level data it keeps): clear spells, rain and thunder that come and
// go on their own timers, and the rain and thunder levels that fade in and out by a hundredth a tick.
struct Weather {
    int clearTime = 0;    // ticks of clear weather left (set by /weather clear); while > 0 nothing starts
    int rainTime = 0;     // ticks until the rain starts or stops (0: a new time is drawn)
    int thunderTime = 0;  // the same for thunder
    bool raining = false, thundering = false;
    float rainLevel = 0.0f, oRainLevel = 0.0f, thunderLevel = 0.0f, oThunderLevel = 0.0f;

    // One tick. `advance`: the game rule advance_weather (when off only the levels move).
    void tick(bool advance, std::mt19937& random);
    // ServerLevel.setWeatherParameters, what /weather does.
    void set(int clearTicks, int weatherTicks, bool rain, bool thunder);
    // Level.getRainLevel / getThunderLevel (thunder counts only while it rains), between two ticks.
    [[nodiscard]] float rain(double partialTick) const { return oRainLevel + (rainLevel - oRainLevel) * static_cast<float>(partialTick); }
    [[nodiscard]] float thunder(double partialTick) const {
        return (oThunderLevel + (thunderLevel - oThunderLevel) * static_cast<float>(partialTick)) * rain(partialTick);
    }

    // WeatherAttributes on sky_light_level: how many levels the sky is darker (Level.getSkyDarken) than `darkSteps`, the hour's alone. 3 more in the
    // rain at noon, 5 in a thunderstorm.
    [[nodiscard]] float darken(float darkSteps) const {
        const float t = thunder(1.0), r = rain(1.0) - t;
        float level = 15.0f - darkSteps;
        if (r > 0.0f) level += r * 0.3125f * (4.0f - level);
        if (t > 0.0f) level += t * 0.52734375f * (4.0f - level);
        return 15.0f - level;
    }

    // The game's draws for a new spell (UniformInt): rain starts after 12000 to 180000 ticks and lasts 12000 to 24000; thunder starts after
    // 12000 to 180000 and lasts 3600 to 15600.
    static int rainDelay(std::mt19937& random) { return std::uniform_int_distribution<int>(12000, 180000)(random); }
    static int rainDuration(std::mt19937& random) { return std::uniform_int_distribution<int>(12000, 24000)(random); }
    static int thunderDelay(std::mt19937& random) { return std::uniform_int_distribution<int>(12000, 180000)(random); }
    static int thunderDuration(std::mt19937& random) { return std::uniform_int_distribution<int>(3600, 15600)(random); }

    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& tag);
};

}  // namespace falcon
