#pragma once

#include "falcon/assets/nbt.hpp"

#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// One status effect on the player (MobEffectInstance): which ("speed", without the namespace), how strong (amplifier 0 is level I), how
// long (ticks; -1 for ever), and whether its icon shows.
struct StatusEffect {
    std::string id;
    int amplifier = 0;
    int duration = 0;
    bool showIcon = true;
    [[nodiscard]] bool infinite() const { return duration < 0; }
};

// The effects a player has (LivingEntity.activeEffects).
class StatusEffects {
public:
    // MobEffectInstance.update: a stronger one replaces a weaker; of the same strength the longer wins. True if it changed anything.
    bool add(const StatusEffect& e);
    bool remove(const std::string& id);
    void clear() { effects_.clear(); }
    [[nodiscard]] const StatusEffect* find(const std::string& id) const;
    // The amplifier of an effect, -1 when it is not there.
    [[nodiscard]] int level(const std::string& id) const {
        const StatusEffect* e = find(id);
        return e == nullptr ? -1 : e->amplifier;
    }
    [[nodiscard]] const std::vector<StatusEffect>& all() const { return effects_; }
    // One tick: every effect counts down; the ones that ran out are taken away and returned.
    std::vector<StatusEffect> tick();

    // MobEffect.isBeneficial (the HUD puts these in the first row).
    [[nodiscard]] static bool beneficial(const std::string& id);

    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& list);

private:
    std::vector<StatusEffect> effects_;
};

// What a food or drink does besides feeding (its consumable component's on_consume_effects): effects given with a chance, one taken away, all of them, a
// jump to somewhere near. Built in, as the potions are: items.json is a megabyte, and reading it at the first bite of each food stood a New 3DS still for
// seconds (Ty, 2026-12-26). test_items_recipes_real holds it against the game's data.
struct ConsumeEffects {
    float chance = 1.0f;
    std::vector<StatusEffect> give;
    std::string cure;
    bool clearAll = false, teleport = false;
};
[[nodiscard]] ConsumeEffects consumeEffects(std::string_view item);

// A potion's effects (the built-in potion registry: "strong_poison" is poison II for 432 ticks); empty for water and the unknown.
[[nodiscard]] std::vector<StatusEffect> potionEffects(const std::string& potion);
[[nodiscard]] std::uint32_t effectColor(const std::string& effect);  // 0xRRGGBB
[[nodiscard]] std::uint32_t potionColor(const std::string& potion);
[[nodiscard]] inline bool instantEffect(const std::string& id) { return id == "instant_health" || id == "instant_damage"; }
// MobEffectInstance.withScaledDuration: floor(duration x scale), at least 1 (a lingering cloud's quarter, a tipped arrow's eighth).
[[nodiscard]] inline int scaledDuration(int duration, float scale) {
    if (duration <= 0) return duration;
    const int d = static_cast<int>(static_cast<float>(duration) * scale);
    return d < 1 ? 1 : d;
}
// GameRenderer.getNightVisionScale: how strongly night vision lifts the dark, for `duration` ticks left (-1 is for ever). It is 1 while more
// than 200 ticks are left; in the last 10 seconds it flickers between 0.4 and 1. `partialTick` is the part of this tick that has passed.
[[nodiscard]] float nightVisionScale(int duration, float partialTick);

}  // namespace falcon
