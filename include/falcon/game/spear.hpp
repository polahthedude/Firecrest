#pragma once

#include <algorithm>
#include <cmath>
#include <string_view>

namespace falcon {

// kinetic_weapon.delay_ticks by material: the ticks a spear's use is held before its blow counts as charged. Let go sooner, and there is no stab.
[[nodiscard]] inline int spearChargeTicks(std::string_view item) {
    if (item.starts_with("netherite_")) return 8;
    if (item.starts_with("diamond_")) return 10;
    if (item.starts_with("copper_")) return 13;
    if (item.starts_with("iron_")) return 12;
    if (item.starts_with("golden_") || item.starts_with("stone_")) return 14;
    return 15;  // wooden
}

[[nodiscard]] inline bool spearCharged(int heldTicks, std::string_view item) { return heldTicks >= spearChargeTicks(item); }

// KineticWeapon.damageEntities on held use: a stab from the charge on. It hits while the speed relative to the mob is 4.6 blocks a second or more, for the
// material's damage time (seconds of use past the charge), with 1 plus the relative speed times the multiplier, rounded down. It knocks back while the
// attacker's own speed is 5.1 blocks a second or more, for the knockback time. heldTicks: the ticks the use is held.
struct SpearStabEffect {
    float damage = 0.0f;  // 0: no hit
    bool knockback = false;
};

[[nodiscard]] inline SpearStabEffect spearStabEffect(int heldTicks, std::string_view item, double attackerSpeed, double relativeSpeed) {
    float multiplier = 0.7f;
    double damageSeconds = 15.0, knockbackSeconds = 10.0;  // wooden
    if (item.starts_with("netherite_")) multiplier = 1.2f, damageSeconds = 8.75, knockbackSeconds = 5.5;
    else if (item.starts_with("diamond_")) multiplier = 1.075f, damageSeconds = 10.0, knockbackSeconds = 6.5;
    else if (item.starts_with("copper_")) multiplier = 0.82f, damageSeconds = 12.5, knockbackSeconds = 8.25;
    else if (item.starts_with("iron_")) multiplier = 0.95f, damageSeconds = 11.25, knockbackSeconds = 6.75;
    else if (item.starts_with("golden_")) multiplier = 0.7f, damageSeconds = 13.75, knockbackSeconds = 8.5;
    else if (item.starts_with("stone_")) multiplier = 0.82f, damageSeconds = 13.75, knockbackSeconds = 9.0;
    const int used = heldTicks - spearChargeTicks(item);
    if (used < 0) return {};
    SpearStabEffect effect;
    if (used <= static_cast<int>(damageSeconds * 20.0) && relativeSpeed >= 4.6) effect.damage = 1.0f + static_cast<float>(std::floor(relativeSpeed * multiplier));
    effect.knockback = used <= static_cast<int>(knockbackSeconds * 20.0) && attackerSpeed >= 5.1;
    return effect;
}

// Lunge (post_piercing_attack of a jab, enchantment/lunge.json): a forward dash, the exhaustion, and the sound of the level.
struct LungeDash {
    double impulse = 0.0;  // blocks a tick, along the look (horizontal: coordinate_scale 1, 0, 1)
    float exhaustion = 0.0f;
    int sound = 0;         // item.spear.lunge_1 to lunge_3
};

// 0.458 a level for the impulse, 4 plus 4 a level above the first for the exhaustion. Each jab also costs the held item 1 damage.
// Only a jab from a spear dashes: any other item gives no dash (impulse 0).
[[nodiscard]] inline LungeDash spearLunge(std::string_view item, int lungeLevel) {
    if (!item.ends_with("_spear") || lungeLevel <= 0) return {};
    return {0.458 * lungeLevel, 4.0f + 4.0f * static_cast<float>(lungeLevel - 1), std::min(lungeLevel - 1, 2)};
}

}  // namespace falcon
