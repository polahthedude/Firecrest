#pragma once

#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace falcon {

// The entity attributes an item can change that Falcon reads on the player. (The game has a few more, for mobs only.)
enum class Attribute : std::uint8_t {
    Armor, ArmorToughness, KnockbackResistance, AttackDamage, AttackSpeed, MaxHealth, MovementSpeed, SneakingSpeed, StepHeight, JumpStrength, Gravity,
    SafeFallDistance, FallDamageMultiplier, MovementEfficiency, WaterMovementEfficiency, BlockBreakSpeed, BlockReach, EntityReach, MiningEfficiency,
    AttackKnockback, BurningTime, SubmergedMiningSpeed, SweepingDamageRatio, ExplosionKnockbackResistance, Luck, OxygenBonus, Scale, MaxAbsorption, Bounciness,
    CameraDistance, AirDragModifier, FrictionModifier, Count
};
[[nodiscard]] const char* attributeName(Attribute a);  // "max_health", "movement_speed", ...

// Where a worn or held stack is, in the order AttributeBonuses::update takes them.
enum class WornSlot : std::uint8_t { MainHand, OffHand, Feet, Legs, Chest, Head };

struct ItemModifier {
    Attribute attribute = Attribute::Armor;
    int operation = 0;         // 0 add_value, 1 add_multiplied_base, 2 add_multiplied_total
    double amount = 0.0;
    std::string slot = "any";  // the slot group: any, mainhand, offhand, hand, feet, legs, chest, head, armor, body, saddle
    std::string id;
};
[[nodiscard]] bool slotGroupHas(const std::string& group, WornSlot slot);
// Whether the stack has its own attribute_modifiers component (which takes the place of the item's defaults), and what that lists.
[[nodiscard]] bool hasOwnModifiers(const ItemStack& stack);
[[nodiscard]] std::vector<ItemModifier> ownModifiers(const ItemStack& stack);

// What everything worn and held adds (LivingEntity.collectEquipmentChanges and AttributeInstance.calculateValue). Worked out again only when
// one of the six stacks changes.
class AttributeBonuses {
public:
    void update(const std::array<const ItemStack*, 6>& worn);
    // The attribute's value from its base: the added amounts, then the shares of that, then each share of the whole, one after another.
    [[nodiscard]] double apply(Attribute a, double base) const {
        const Sum &s = sums_[static_cast<std::size_t>(a)], &c = changes_[static_cast<std::size_t>(a)];
        const double total = base + s.add + c.add;
        return (total + total * (s.base + c.base)) * s.total * c.total;
    }
    // What /attribute adds to one, beside what is worn.
    void change(Attribute a, double add, double share, double total) { changes_[static_cast<std::size_t>(a)] = {add, share, total}; }

private:
    struct Sum {
        double add = 0.0, base = 0.0, total = 1.0;
    };
    std::array<Sum, static_cast<std::size_t>(Attribute::Count)> sums_{}, changes_{};
    std::array<std::pair<Item, std::string>, 6> seen_{};  // (each stack's item and components at the last working out)
};

}  // namespace falcon
