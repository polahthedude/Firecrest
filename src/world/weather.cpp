#include "falcon/world/weather.hpp"
#include "falcon/world/world_border.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

// ServerLevel.advanceWeatherCycle.
void Weather::tick(bool advance, std::mt19937& random) {
    if (advance) {
        if (clearTime > 0) {
            --clearTime;
            thunderTime = thundering ? 0 : 1;
            rainTime = raining ? 0 : 1;
            thundering = false;
            raining = false;
        } else {
            if (thunderTime > 0) {
                if (--thunderTime == 0) thundering = !thundering;
            } else {
                thunderTime = thundering ? thunderDuration(random) : thunderDelay(random);
            }
            if (rainTime > 0) {
                if (--rainTime == 0) raining = !raining;
            } else {
                rainTime = raining ? rainDuration(random) : rainDelay(random);
            }
        }
    }
    oThunderLevel = thunderLevel;
    thunderLevel = std::clamp(thunderLevel + (thundering ? 0.01f : -0.01f), 0.0f, 1.0f);
    oRainLevel = rainLevel;
    rainLevel = std::clamp(rainLevel + (raining ? 0.01f : -0.01f), 0.0f, 1.0f);
}

void Weather::set(int clearTicks, int weatherTicks, bool rain, bool thunder) {
    clearTime = clearTicks;
    rainTime = weatherTicks;
    thunderTime = weatherTicks;
    raining = rain;
    thundering = thunder;
}

NbtTag Weather::toNbt() const {
    const auto integer = [](int v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    NbtTag t = NbtTag::compound();
    t.put("clearTime", integer(clearTime)).put("rainTime", integer(rainTime)).put("thunderTime", integer(thunderTime));
    t.put("raining", NbtTag::ofBool(raining)).put("thundering", NbtTag::ofBool(thundering));
    t.put("rainLevel", integer(static_cast<int>(rainLevel * 1000.0f + 0.5f))).put("thunderLevel", integer(static_cast<int>(thunderLevel * 1000.0f + 0.5f)));  // (thousandths)
    return t;
}

void Weather::fromNbt(const NbtTag& t) {
    if (t.type != NbtTag::Type::Compound) return;
    clearTime = static_cast<int>(t.getInt("clearTime"));
    rainTime = static_cast<int>(t.getInt("rainTime"));
    thunderTime = static_cast<int>(t.getInt("thunderTime"));
    raining = t.getBool("raining");
    thundering = t.getBool("thundering");
    rainLevel = oRainLevel = std::clamp(static_cast<float>(t.getInt("rainLevel")) / 1000.0f, 0.0f, 1.0f);
    thunderLevel = oThunderLevel = std::clamp(static_cast<float>(t.getInt("thunderLevel")) / 1000.0f, 0.0f, 1.0f);
}

// The border's numbers in thousandths (the save has no doubles of its own).
NbtTag WorldBorder::toNbt() const {
    const auto milli = [](double v) { return NbtTag::ofInteger(NbtTag::Type::Long, static_cast<std::int64_t>(std::llround(v * 1000.0))); };
    NbtTag t = NbtTag::compound();
    t.put("centerX", milli(centerX)).put("centerZ", milli(centerZ)).put("size", milli(size())).put("toSize", milli(toSize));
    t.put("lerpLeft", NbtTag::ofInteger(NbtTag::Type::Long, lerpLeft)).put("damage", milli(damagePerBlock)).put("safeZone", milli(safeZone));
    t.put("warningBlocks", NbtTag::ofInteger(NbtTag::Type::Int, warningBlocks)).put("warningTime", NbtTag::ofInteger(NbtTag::Type::Int, warningTime));
    return t;
}

void WorldBorder::fromNbt(const NbtTag& t) {
    if (t.type != NbtTag::Type::Compound) return;
    const auto milli = [&](const char* k, double fallback) { return t.get(k) ? static_cast<double>(t.getInt(k)) / 1000.0 : fallback; };
    centerX = milli("centerX", 0.0);
    centerZ = milli("centerZ", 0.0);
    fromSize = milli("size", kMaxSize);
    toSize = milli("toSize", fromSize);
    lerpTotal = lerpLeft = t.getInt("lerpLeft");
    damagePerBlock = milli("damage", 0.2);
    safeZone = milli("safeZone", 5.0);
    warningBlocks = static_cast<int>(t.getInt("warningBlocks", 5));
    warningTime = static_cast<int>(t.getInt("warningTime", 15));
}

}  // namespace falcon
