// Brewing: PotionBrewing.addVanillaMixes and BrewingStandBlockEntity (docs/horizon-parity-gaps.md, Stage 6).
#include "falcon/world/brewing.hpp"

#include "falcon/world/effects.hpp"
#include "falcon/world/item_registry.hpp"

#include <cctype>
#include <cstdlib>
#include <string_view>

namespace falcon {

namespace {

struct Mix {
    const char* from;  // a potion, or (container mixes) a container item
    const char* ingredient;
    const char* to;
};

// PotionBrewing.addContainerRecipe.
constexpr Mix kContainerMixes[] = {{"potion", "gunpowder", "splash_potion"}, {"splash_potion", "dragon_breath", "lingering_potion"}};

// PotionBrewing.addMix / addStartMix (a start mix is water -> mundane and awkward -> the potion), in the order the game adds them.
constexpr Mix kPotionMixes[] = {
    {"water", "glowstone_dust", "thick"},
    {"water", "redstone", "mundane"},
    {"water", "nether_wart", "awkward"},
    {"water", "breeze_rod", "mundane"}, {"awkward", "breeze_rod", "wind_charged"},
    {"water", "slime_block", "mundane"}, {"awkward", "slime_block", "oozing"},
    {"water", "stone", "mundane"}, {"awkward", "stone", "infested"},
    {"water", "cobweb", "mundane"}, {"awkward", "cobweb", "weaving"},
    {"awkward", "golden_carrot", "night_vision"},
    {"night_vision", "redstone", "long_night_vision"},
    {"night_vision", "fermented_spider_eye", "invisibility"},
    {"long_night_vision", "fermented_spider_eye", "long_invisibility"},
    {"invisibility", "redstone", "long_invisibility"},
    {"water", "magma_cream", "mundane"}, {"awkward", "magma_cream", "fire_resistance"},
    {"fire_resistance", "redstone", "long_fire_resistance"},
    {"water", "rabbit_foot", "mundane"}, {"awkward", "rabbit_foot", "leaping"},
    {"leaping", "redstone", "long_leaping"},
    {"leaping", "glowstone_dust", "strong_leaping"},
    {"leaping", "fermented_spider_eye", "slowness"},
    {"long_leaping", "fermented_spider_eye", "long_slowness"},
    {"slowness", "redstone", "long_slowness"},
    {"slowness", "glowstone_dust", "strong_slowness"},
    {"awkward", "turtle_helmet", "turtle_master"},
    {"turtle_master", "redstone", "long_turtle_master"},
    {"turtle_master", "glowstone_dust", "strong_turtle_master"},
    {"swiftness", "fermented_spider_eye", "slowness"},
    {"long_swiftness", "fermented_spider_eye", "long_slowness"},
    {"water", "sugar", "mundane"}, {"awkward", "sugar", "swiftness"},
    {"swiftness", "redstone", "long_swiftness"},
    {"swiftness", "glowstone_dust", "strong_swiftness"},
    {"awkward", "pufferfish", "water_breathing"},
    {"water_breathing", "redstone", "long_water_breathing"},
    {"water", "glistering_melon_slice", "mundane"}, {"awkward", "glistering_melon_slice", "healing"},
    {"healing", "glowstone_dust", "strong_healing"},
    {"healing", "fermented_spider_eye", "harming"},
    {"strong_healing", "fermented_spider_eye", "strong_harming"},
    {"harming", "glowstone_dust", "strong_harming"},
    {"poison", "fermented_spider_eye", "harming"},
    {"long_poison", "fermented_spider_eye", "harming"},
    {"strong_poison", "fermented_spider_eye", "strong_harming"},
    {"water", "spider_eye", "mundane"}, {"awkward", "spider_eye", "poison"},
    {"poison", "redstone", "long_poison"},
    {"poison", "glowstone_dust", "strong_poison"},
    {"water", "ghast_tear", "mundane"}, {"awkward", "ghast_tear", "regeneration"},
    {"regeneration", "redstone", "long_regeneration"},
    {"regeneration", "glowstone_dust", "strong_regeneration"},
    {"water", "blaze_powder", "mundane"}, {"awkward", "blaze_powder", "strength"},
    {"strength", "redstone", "long_strength"},
    {"strength", "glowstone_dust", "strong_strength"},
    {"water", "fermented_spider_eye", "weakness"},
    {"weakness", "redstone", "long_weakness"},
    {"awkward", "phantom_membrane", "slow_falling"},
    {"slow_falling", "redstone", "long_slow_falling"},
    {"water", "ice_ball", "mundane"}, {"awkward", "ice_ball", "freezing"},
    {"freezing", "redstone", "long_freezing"},
};

bool named(const ItemStack& s, std::string_view name) { return !s.isEmpty() && s.type().name == name; }

bool isPotionItem(const ItemStack& s) { return named(s, "potion") || named(s, "splash_potion") || named(s, "lingering_potion"); }

}  // namespace

std::string potionNameOf(const ItemStack& stack) {
    const std::string& c = stack.components;
    const std::size_t at = c.find("potion_contents");
    if (at == std::string::npos) return {};
    const std::size_t ns = c.find("minecraft:", at + 15);
    if (ns == std::string::npos) return {};
    std::size_t end = ns + 10;
    while (end < c.size() && (std::islower(static_cast<unsigned char>(c[end])) || c[end] == '_')) ++end;
    return c.substr(ns + 10, end - ns - 10);
}

// ponytail: not the colours of custom_effects.
int stackTint(const ItemStack& stack) {
    if (stack.tintColor >= 0 || stack.components.find("potion_contents") == std::string::npos) return stack.tintColor;
    if (const std::size_t at = stack.components.find("custom_color:"); at != std::string::npos) return std::atoi(stack.components.c_str() + at + 13) & 0xFFFFFF;
    const std::string potion = potionNameOf(stack);
    return potion.empty() || potionEffects(potion).empty() ? -1 : static_cast<int>(potionColor(potion));
}

ItemStack makePotionStack(const char* container, const std::string& potion) {
    const auto item = itemRegistry().find(container);
    if (!item) return {};
    ItemStack s(*item, 1);
    s.components = "{\"minecraft:potion_contents\":{potion:\"minecraft:" + potion + "\"}}";
    return s;
}

bool isBrewingIngredient(const ItemStack& stack) {
    if (stack.isEmpty()) return false;
    for (const Mix& m : kContainerMixes) {
        if (named(stack, m.ingredient)) return true;
    }
    for (const Mix& m : kPotionMixes) {
        if (named(stack, m.ingredient)) return true;
    }
    return false;
}

bool isBrewingContainer(const ItemStack& stack) { return isPotionItem(stack) || named(stack, "glass_bottle"); }

bool isBrewingFuel(const ItemStack& stack) { return named(stack, "blaze_powder"); }

bool hasBrewingMix(const ItemStack& bottle, const ItemStack& ingredient) {
    if (!isPotionItem(bottle) || ingredient.isEmpty()) return false;
    for (const Mix& m : kContainerMixes) {
        if (named(bottle, m.from) && named(ingredient, m.ingredient)) return true;
    }
    const std::string potion = potionNameOf(bottle);
    for (const Mix& m : kPotionMixes) {
        if (potion == m.from && named(ingredient, m.ingredient)) return true;
    }
    return false;
}

ItemStack brewingMix(const ItemStack& ingredient, const ItemStack& bottle) {
    if (bottle.isEmpty()) return bottle;
    const std::string potion = potionNameOf(bottle);
    if (potion.empty()) return bottle;
    for (const Mix& m : kContainerMixes) {
        if (named(bottle, m.from) && named(ingredient, m.ingredient)) return makePotionStack(m.to, potion);
    }
    for (const Mix& m : kPotionMixes) {
        if (potion == m.from && named(ingredient, m.ingredient)) return makePotionStack(bottle.type().name.c_str(), m.to);
    }
    return bottle;
}

BrewingTickResult tickBrewingStand(BlockStorage& stand) {
    BrewingTickResult r;
    SimpleContainer& items = stand.items;
    BrewingState& b = stand.brewing;
    ItemStack& fuel = items.item(4);
    if (b.fuel <= 0 && isBrewingFuel(fuel)) {
        b.fuel = 20;
        fuel.shrink(1);
        if (fuel.count <= 0) fuel = ItemStack();
    }
    ItemStack& ingredient = items.item(3);
    const auto brewable = [&] {
        if (!isBrewingIngredient(ingredient)) return false;
        for (int i = 0; i < 3; ++i) {
            if (hasBrewingMix(items.item(i), ingredient)) return true;
        }
        return false;
    };
    const bool canBrew = brewable();
    if (b.brewTime > 0) {
        --b.brewTime;
        if (b.brewTime == 0 && canBrew) {  // doBrew
            const ItemStack used = ingredient;
            for (int i = 0; i < 3; ++i) items.item(i) = brewingMix(used, items.item(i));
            ingredient.shrink(1);
            if (named(used, "dragon_breath")) {  // (its crafting remainder)
                ItemStack bottle = itemRegistry().find("glass_bottle") ? ItemStack(*itemRegistry().find("glass_bottle"), 1) : ItemStack();
                if (ingredient.count <= 0) ingredient = bottle;
                else r.remainder = bottle;
            }
            if (ingredient.count <= 0) ingredient = ItemStack();
            r.brewed = true;
        } else if (!canBrew || ingredient.isEmpty() || ingredient.item != b.ingredient) {
            b.brewTime = 0;
        }
    } else if (canBrew && b.fuel > 0) {
        --b.fuel;
        b.brewTime = 400;
        b.ingredient = ingredient.item;
    }
    for (int i = 0; i < 3; ++i) {
        r.bottles[i] = !items.item(i).isEmpty();
        if (r.bottles[i] != b.bottles[i]) r.bottlesChanged = true;
        b.bottles[i] = r.bottles[i];
    }
    return r;
}

}  // namespace falcon
