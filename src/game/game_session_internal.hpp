#pragma once

// The small things the parts of GameSession share (game_session*.cpp): the length of a tick, a printf into a string, a little statistics, the light a held item gives.
#include "falcon/game/game_session.hpp"
#include "falcon/util/console.hpp"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

namespace falcon {
namespace session {

inline constexpr double kReach = 5.0;
inline constexpr double kRepeatDelay = 0.25;  // holding break or place repeats this often
inline constexpr int kLoadRadius = 3;         // chunks around the spawn that must be ready before play starts (the game's PLAYER_SPAWN ticket, 3)
#ifdef FALCON_CONSOLE
inline constexpr double kLoadTimeoutSeconds = 300.0;  // (a Wii makes the spawn area in ~100 s: at 30 it opened on empty sky)
#else
inline constexpr double kLoadTimeoutSeconds = 30.0;  // the game's client wait timeout (LevelLoadTracker.CLIENT_WAIT_TIMEOUT_MS)
#endif
inline constexpr double kTickSeconds = 0.05;  // the game runs at 20 ticks a second
inline constexpr int kMaxRemoteTicksPerFrame = 2;  // the same on a server, where a burst of ticks is what an anti-cheat flags as a fast client
inline constexpr int kMaxTicksPerFrame = 10;  // after a stall the game catches up by at most this many ticks and drops the rest

inline std::string format(const char* pattern, ...) {
    char buffer[512];
    va_list args;
    va_start(args, pattern);
    std::vsnprintf(buffer, sizeof(buffer), pattern, args);
    va_end(args);
    return buffer;
}

// The potion of a stack, from its potion_contents component ("harming"); empty when it has none (game_session_effects.cpp).
std::string potionOf(const ItemStack& stack);
const char* shotType(const Projectile& p);  // the entity type a shot is, by name ("spectral_arrow"); empty for none
using falcon::effectColor;
using falcon::potionColor;
int mapIdOf(const ItemStack& stack);  // a filled map's map_id, -1 for none (game_session_maps.cpp)
void dressPotion(ItemStack& stack);  // a potion's name and colour from its kind (game_session_containers.cpp)

// FALCON_LOW_MEM=1: a console-sized budget for measuring (no LODs, a 4 MB chunk cache; see world_renderer.hpp).
inline bool lowMemory() { static const bool on = std::getenv("FALCON_LOW_MEM") != nullptr; return on; }

// FALCON_WORKERS=n: how many threads make chunks with FALCON_LOW_MEM. Little memory and few cores are two things: the Wii has one core (1, the
// default), the New 3DS two beside the main thread's (ports/3ds/game.cpp sets 2).
inline unsigned lowMemoryWorkers() {
    static const unsigned n = [] {
        const char* e = std::getenv("FALCON_WORKERS");
        return static_cast<unsigned>(std::clamp(e != nullptr ? std::atoi(e) : 1, 1, 8));
    }();
    return n;
}

// Chunks are made and meshed on this many threads: about half the logical cores (min 3, max 8), so loading and
// terrain fill-in are quick while the main and render threads - and anything else running - still keep cores.
inline unsigned workerCount() { if (lowMemory()) return lowMemoryWorkers(); return std::clamp(std::thread::hardware_concurrency() / 2, 3u, 8u); }
// ... and while the world loads (the loading screen: nothing else is going on) all but two of them, at below-normal priority.
inline unsigned loadWorkerCount() { if (lowMemory()) return lowMemoryWorkers(); return std::clamp(std::thread::hardware_concurrency() > 2 ? std::thread::hardware_concurrency() - 2 : 1u, workerCount(), 16u); }
// ... and while LOD tiles are being made (just arrived, or flying fast): three quarters of the cores (at most 12), until the tiles are there. The threads run at below-normal priority.
inline unsigned lodWorkerCount() { if (lowMemory()) return lowMemoryWorkers(); return std::clamp(std::thread::hardware_concurrency() * 3 / 4, workerCount(), 12u); }

// A body that glides with elytra (AvatarRenderer.setupRotations, HumanoidModel.setupAnim): the body leans over as it picks up speed (in the first 10 ticks), turns toward where it
// is going when that is not where it looks, and the limbs hardly swing at speed. `flown` is how long it has glided (ticks, with the part of this one), the look is in degrees, the
// motion is per tick.
inline void poseGliding(BodyPose& pose, float flown, float lookYaw, float lookPitch, double deltaX, double deltaY, double deltaZ) {
    pose.fallFlying = true;
    pose.glideLean = std::clamp(flown * flown / 100.0f, 0.0f, 1.0f) * (-90.0f - lookPitch);
    const double yawRad = static_cast<double>(lookYaw) * 0.017453292519943295, pitchRad = static_cast<double>(lookPitch) * 0.017453292519943295;
    const double viewX = -std::sin(yawRad) * std::cos(pitchRad), viewZ = std::cos(yawRad) * std::cos(pitchRad);
    const double moving = deltaX * deltaX + deltaZ * deltaZ, looking = viewX * viewX + viewZ * viewZ;
    pose.glideTurn = 0.0f;
    if (moving > 1.0E-5 && looking > 1.0E-5) {
        const double dot = std::clamp((deltaX * viewX + deltaZ * viewZ) / std::sqrt(moving * looking), -1.0, 1.0);
        const double cross = deltaX * viewZ - deltaZ * viewX;
        pose.glideTurn = static_cast<float>((cross > 0.0 ? 1.0 : cross < 0.0 ? -1.0 : 0.0) * std::acos(dot));
    }
    double k = (deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ) / 0.2;
    k = k * k * k;
    pose.limbScale = static_cast<float>(std::max(1.0, k));
}

// The banner_pattern tag of what a loom's pattern slot holds (nothing: the patterns that need no item).
inline std::string loomTagOf(const ItemStack& item) {
    if (item.isEmpty()) return "no_item_required";
    const std::string& n = item.type().name;
    return "pattern_item/" + n.substr(0, n.size() - std::string_view("_banner_pattern").size());
}
inline double megabytes(std::size_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

inline float percentile(std::vector<float> values, double p) {
    if (values.empty()) return 0.0f;
    std::sort(values.begin(), values.end());
    return values[std::min(values.size() - 1, static_cast<std::size_t>(p * static_cast<double>(values.size())))];
}

inline float average(const std::vector<float>& values) {
    return values.empty() ? 0.0f : std::accumulate(values.begin(), values.end(), 0.0f) / static_cast<float>(values.size());
}

inline const char* facing(float yaw) {
    float y = std::fmod(yaw, 360.0f);
    if (y < 0) y += 360.0f;
    static constexpr const char* kNames[4] = {"south (towards +Z)", "west (towards -X)", "north (towards -Z)", "east (towards +X)"};
    return kNames[static_cast<int>((y + 45.0f) / 90.0f) % 4];
}

// The block light (0..15) an item gives off while it is held: the light of the block it places (a torch 14, a lantern 15, glowstone
// 15, a redstone torch 7, ...), 0 for everything else. A block that only glows in some states (a furnace) is judged by its default.
inline int carriedLightLevel(const ItemStack& stack) {
    if (stack.isEmpty()) return 0;
    const ItemType& type = stack.type();
    if (!type.isBlockItem()) return 0;
    const BlockRegistry& registry = blockRegistry();
    const auto& blocks = registry.blocks();
    if (static_cast<std::size_t>(type.blockIndex) >= blocks.size()) return 0;
    return registry.state(static_cast<Block>(blocks[static_cast<std::size_t>(type.blockIndex)].defaultState)).emission;
}

}  // namespace session
using namespace session;
double trialSpinSpeed(std::string_view state);  // (game_session_trial.cpp)
}  // namespace falcon
