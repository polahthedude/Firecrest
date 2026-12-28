#include "falcon/game/item_names.hpp"
#include "falcon/world/attributes.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/mob.hpp"

#include <cmath>
#include <cstdio>

namespace falcon {
namespace {

// Replaces the first "%s" of a translation with `value` (the game's %s / %1$s placeholders, which is all these strings use).
std::string fill(std::string pattern, const std::string& value) {
    const std::size_t at = pattern.find("%s");
    if (at != std::string::npos) pattern.replace(at, 2, value);
    return pattern;
}
std::string fill2(std::string pattern, const std::string& a, const std::string& b) {
    return fill(fill(std::move(pattern), a), b);
}

const char* slotKey(EquipSlot slot) {
    switch (slot) {
        case EquipSlot::Head: return "item.modifiers.head";
        case EquipSlot::Chest: return "item.modifiers.chest";
        case EquipSlot::Legs: return "item.modifiers.legs";
        case EquipSlot::Feet: return "item.modifiers.feet";
        case EquipSlot::Body: return "item.modifiers.body";
        default: return "item.modifiers.any";
    }
}

}  // namespace

std::string formatTooltipNumber(double value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", std::round(value * 100.0) / 100.0);
    std::string s = buffer;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s.empty() ? "0" : s;
}

std::string itemDisplayName(const ItemStack& stack, const Language& language) {
    if (!stack.customName.empty()) return stack.customName;
    if (!stack.variantName.empty()) return stack.variantName;
    if (stack.components.find("banner_patterns") != std::string::npos && isOminousBanner(stack)) return language.get("block.minecraft.ominous_banner");  // (its item_name)
    const ItemType& type = stack.type();
    return language.get(type.translationKey.empty() ? "item.minecraft." + type.name : type.translationKey);
}

std::vector<TooltipLine> itemTooltipLines(const ItemStack& stack, const Language& language, bool advanced, const std::vector<TooltipLine>& extra) {
    std::vector<TooltipLine> lines;
    if (stack.isEmpty()) return lines;
    const ItemType& type = stack.type();
    lines.push_back({itemDisplayName(stack, language), 0xFF000000u | rarityColor(type.rarity)});
    for (const TooltipLine& e : extra) lines.push_back(e);
    // ItemContainerContents.addToTooltip: the first five stacks of a shulker box, then how many more there are.
    if (const auto inside = containerContents(stack); !inside.empty()) {
        for (std::size_t i = 0; i < inside.size() && i < 5; ++i)
            lines.push_back({fill2(language.get("container.shulkerBox.itemCount"), itemDisplayName(inside[i].second, language), std::to_string(inside[i].second.count)), 0xFFFFFFFFu});
        if (inside.size() > 5) lines.push_back({"\xC2\xA7o" + fill2(language.get("container.shulkerBox.more"), std::to_string(inside.size() - 5), ""), 0xFFFFFFFFu});
    }
    if (type.name.rfind("music_disc_", 0) == 0) lines.push_back({language.get("jukebox_song.minecraft." + type.name.substr(11)), kTooltipGray});  // (JukeboxPlayable.addToTooltip)
    // ArmorTrim.addToTooltip: "Upgrade:", the pattern and the material, both in the material's colour.
    if (const std::string trim = armorTrim(stack); !trim.empty()) {
        const std::string pattern = trim.substr(0, trim.find('/')), material = trim.substr(trim.find('/') + 1);
        const auto p = trimPattern(pattern);
        const auto m = trimMaterial(material);
        const std::uint32_t color = m ? m->color : kTooltipGray;
        lines.push_back({language.get("item.minecraft.smithing_template.upgrade"), kTooltipGray});
        lines.push_back({" " + language.get(p ? p->translate : "trim_pattern.minecraft." + pattern), color});
        lines.push_back({" " + language.get(m ? m->translate : "trim_material.minecraft." + material), color});
    }
    // ItemEnchantments.addToTooltip: each enchantment (a book's stored ones too), grey, curses red; the level unless the enchantment has one only.
    for (const bool stored : {false, true}) {
        for (const auto& [id, level] : enchantmentList(stack, stored)) {
            std::string line = language.get("enchantment.minecraft." + id);
            const auto all = currentEnchantments();
            const EnchantmentDef* def = all ? all->find(id) : nullptr;
            if (level != 1 || (def != nullptr && def->maxLevel != 1)) line += " " + language.get("enchantment.level." + std::to_string(level));
            lines.push_back({line, id.ends_with("_curse") ? 0xFFFF5555u : kTooltipGray});
        }
    }

    const bool own = hasOwnModifiers(stack);
    if (own) {  // (the stack's own list takes the place of the item's: each slot group in turn, a gain in blue, a loss in red)
        const std::vector<ItemModifier> mods = ownModifiers(stack);
        for (const char* group : {"any", "mainhand", "offhand", "hand", "feet", "legs", "chest", "head", "armor", "body", "saddle"}) {
            bool headed = false;
            for (const ItemModifier& m : mods) {
                if (m.slot != group || m.amount == 0.0) continue;
                if (!headed) {
                    lines.push_back({"", kTooltipGray});
                    lines.push_back({language.get(std::string("item.modifiers.") + group), kTooltipGray});
                    headed = true;
                }
                // (ItemAttributeModifiers.Display: shares as percentages, knockback resistance tenfold)
                const double shown = std::abs(m.amount) * (m.operation != 0 ? 100.0 : m.attribute == Attribute::KnockbackResistance ? 10.0 : 1.0);
                const std::string key = std::string(m.amount > 0.0 ? "attribute.modifier.plus." : "attribute.modifier.take.") + std::to_string(m.operation);
                std::string line = fill2(language.get(key), formatTooltipNumber(shown), language.get(std::string("attribute.name.") + attributeName(m.attribute)));
                if (const std::size_t percent = line.find("%%"); percent != std::string::npos) line.erase(percent, 1);
                lines.push_back({std::move(line), m.amount > 0.0 ? kTooltipBlue : 0xFFFF5555u});
            }
        }
    }
    if (!own && type.hasAttackModifiers) {
        lines.push_back({"", kTooltipGray});
        lines.push_back({language.get("item.modifiers.mainhand"), kTooltipGray});
        lines.push_back({" " + fill2(language.get("attribute.modifier.equals.0"), formatTooltipNumber(type.attackDamage()), language.get("attribute.name.attack_damage")),
                         kTooltipDarkGreen});
        lines.push_back({" " + fill2(language.get("attribute.modifier.equals.0"), formatTooltipNumber(type.attackSpeed()), language.get("attribute.name.attack_speed")),
                         kTooltipDarkGreen});
    }
    if (!own && type.armor > 0.0f && type.armorSlot != EquipSlot::None) {
        lines.push_back({"", kTooltipGray});
        lines.push_back({language.get(slotKey(type.armorSlot)), kTooltipGray});
        lines.push_back({fill2(language.get("attribute.modifier.plus.0"), formatTooltipNumber(type.armor), language.get("attribute.name.armor")), kTooltipBlue});
        if (type.armorToughness > 0.0f) {
            lines.push_back({fill2(language.get("attribute.modifier.plus.0"), formatTooltipNumber(type.armorToughness), language.get("attribute.name.armor_toughness")),
                             kTooltipBlue});
        }
    }
    if (advanced) {
        if (type.maxDamage > 0 && stack.isDamaged()) {
            lines.push_back({fill2(language.get("item.durability"), std::to_string(type.maxDamage - stack.damage), std::to_string(type.maxDamage)), 0xFFFFFFFFu});
        }
        lines.push_back({"minecraft:" + type.name, kTooltipDarkGray});
    }
    return lines;
}

}  // namespace falcon
