#pragma once

#include "falcon/net/multiplayer_client.hpp"

#include <algorithm>
#include <string_view>

// What a server's entity data says of a mob's looks, by its kind: the same entry is a baby's flag for one and a size for another.
namespace falcon::net {

// AgeableMob, Zombie and Zoglin keep it at 16, a piglin at 17; a small armour stand counts as one (ArmorStand.isBaby).
inline bool remoteBaby(std::string_view kind, const RemotePlayer& p) {
    if (kind == "armor_stand") return (p.standFlags & 1) != 0;
    if (kind == "piglin") return p.look(17) != 0;
    static constexpr std::string_view kOther[] = {  // (what has something else at 16, or never a baby)
        "allay", "bat", "blaze", "bogged", "breeze", "cod", "copper_golem", "creaking", "creeper", "elder_guardian", "ender_dragon", "enderman", "endermite", "evoker", "ghast", "giant", "guardian",
        "illusioner", "iron_golem", "magma_cube", "phantom", "piglin_brute", "pillager", "pufferfish", "ravager", "salmon", "shulker", "silverfish", "skeleton", "slime", "snow_golem", "spider",
        "cave_spider", "stray", "sulfur_cube", "tadpole", "tropical_fish", "vex", "vindicator", "warden", "witch", "wither", "wither_skeleton", "parched"};
    for (const std::string_view other : kOther) {
        if (kind == other) return false;
    }
    if (kind.ends_with("boat") || kind.ends_with("raft") || kind.ends_with("minecart") || kind.starts_with("wither_skull")) return false;
    return p.look(16) != 0;
}

// A slime's, magma cube's or sulfur cube's size (1, 2, 4 ...); 0 for every other kind.
inline int remoteSize(std::string_view kind, const RemotePlayer& p) {
    return kind == "slime" || kind == "magma_cube" || kind == "sulfur_cube" ? std::max(1, p.look(18, 1)) : 0;
}

// How big it is against its kind's own box.
inline float remoteScale(std::string_view kind, const RemotePlayer& p) {
    if (const int size = remoteSize(kind, p); size > 0) return static_cast<float>(size);
    if (kind == "phantom") return 1.0f + 0.15f * static_cast<float>(std::clamp(p.look(16), 0, 64));
    return remoteBaby(kind, p) ? 0.5f : 1.0f;
}

}  // namespace falcon::net
