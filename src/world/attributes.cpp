#include "falcon/world/attributes.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/world/item_registry.hpp"

#include <string_view>

namespace falcon {
namespace {

constexpr const char* kNames[] = {"armor", "armor_toughness", "knockback_resistance", "attack_damage", "attack_speed", "max_health", "movement_speed", "sneaking_speed",
                                  "step_height", "jump_strength", "gravity", "safe_fall_distance", "fall_damage_multiplier", "movement_efficiency",
                                  "water_movement_efficiency", "block_break_speed", "block_interaction_range", "entity_interaction_range", "mining_efficiency",
                                  "attack_knockback", "burning_time", "submerged_mining_speed", "sweeping_damage_ratio", "explosion_knockback_resistance", "luck",
                                  "oxygen_bonus", "scale", "max_absorption", "bounciness", "camera_distance", "air_drag_modifier", "friction_modifier"};
static_assert(std::size(kNames) == static_cast<std::size_t>(Attribute::Count));

std::string_view bare(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    return id;
}

}  // namespace

const char* attributeName(Attribute a) { return kNames[static_cast<std::size_t>(a)]; }

bool slotGroupHas(const std::string& group, WornSlot slot) {
    static constexpr const char* kSlot[] = {"mainhand", "offhand", "feet", "legs", "chest", "head"};
    if (group == "any" || group == kSlot[static_cast<std::size_t>(slot)]) return true;
    if (group == "hand") return slot == WornSlot::MainHand || slot == WornSlot::OffHand;
    return group == "armor" && slot >= WornSlot::Feet;
}

bool hasOwnModifiers(const ItemStack& stack) { return stack.components.find("attribute_modifiers") != std::string::npos; }

std::vector<ItemModifier> ownModifiers(const ItemStack& stack) {
    std::vector<ItemModifier> out;
    std::string value = componentValue(stack.components, "attribute_modifiers");
    if (value.empty()) value = componentValue(stack.components, "minecraft:attribute_modifiers");
    const auto parsed = value.empty() ? std::nullopt : parseSnbt(value);
    if (!parsed) return out;
    const NbtTag* list = parsed->type == NbtTag::Type::Compound ? parsed->get("modifiers") : &*parsed;  // (the older form wraps the list)
    if (list == nullptr || list->type != NbtTag::Type::List) return out;
    for (const NbtTag& t : list->items) {
        std::string_view type = t.get("type") != nullptr ? std::string_view(t.get("type")->text) : std::string_view();
        type = bare(type);
        for (std::size_t a = 0; a < std::size(kNames); ++a) {
            if (type != kNames[a]) continue;
            const std::string operation = t.getString("operation", "add_value");
            out.push_back({static_cast<Attribute>(a), operation == "add_multiplied_base" ? 1 : operation == "add_multiplied_total" ? 2 : 0, t.getDouble("amount"),
                           t.getString("slot", "any"), t.getString("id")});
            break;
        }
    }
    return out;
}

void AttributeBonuses::update(const std::array<const ItemStack*, 6>& worn) {
    bool same = true;
    for (std::size_t i = 0; i < worn.size(); ++i) {
        const Item item = worn[i]->isEmpty() ? Item::Air : worn[i]->item;
        same = same && seen_[i].first == item && (item == Item::Air || seen_[i].second == worn[i]->components);
    }
    if (same) return;
    sums_ = {};
    std::vector<std::pair<Attribute, std::string>> had;  // (one modifier of an id counts once, however many stacks carry it)
    const auto add = [this](Attribute a, int operation, double amount) {
        Sum& s = sums_[static_cast<std::size_t>(a)];
        if (operation == 1) s.base += amount;
        else if (operation == 2) s.total *= 1.0 + amount;
        else s.add += amount;
    };
    for (std::size_t i = 0; i < worn.size(); ++i) {
        const ItemStack& stack = *worn[i];
        const auto slot = static_cast<WornSlot>(i);
        seen_[i] = stack.isEmpty() ? std::pair<Item, std::string>{Item::Air, {}} : std::pair<Item, std::string>{stack.item, stack.components};
        if (stack.isEmpty()) continue;
        if (hasOwnModifiers(stack)) {
            for (const ItemModifier& m : ownModifiers(stack)) {
                if (!slotGroupHas(m.slot, slot)) continue;
                bool again = false;
                for (const auto& [a, id] : had) again = again || (a == m.attribute && !m.id.empty() && id == m.id);
                if (again) continue;
                had.emplace_back(m.attribute, m.id);
                add(m.attribute, m.operation, m.amount);
            }
            continue;
        }
        const ItemType& type = stack.type();
        if (slot == WornSlot::MainHand) {
            add(Attribute::AttackDamage, 0, type.attackDamageBonus);
            add(Attribute::AttackSpeed, 0, type.attackSpeedBonus);
        }
        static constexpr EquipSlot kEquip[] = {EquipSlot::Feet, EquipSlot::Legs, EquipSlot::Chest, EquipSlot::Head};
        if (slot >= WornSlot::Feet && type.armorSlot == kEquip[i - 2]) {
            add(Attribute::Armor, 0, type.armor);
            add(Attribute::ArmorToughness, 0, type.armorToughness);
            add(Attribute::KnockbackResistance, 0, type.knockbackResistance);
        }
    }
}

}  // namespace falcon
