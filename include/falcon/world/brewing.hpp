#pragma once

#include "falcon/world/block_containers.hpp"

#include <string>

namespace falcon {

// Brewing (PotionBrewing's vanilla mixes and BrewingStandBlockEntity). A potion stack carries the game's component text
// {"minecraft:potion_contents":{potion:"minecraft:<name>"}}, as the creative tabs write it.

// The potion a stack holds ("awkward"), or "" (no potion_contents).
[[nodiscard]] std::string potionNameOf(const ItemStack& stack);
// The colour a stack's dye and potion tints take (0xRRGGBB): its own, else its potion's, worked out from the component as the game does (a creative
// tab's and a /give's have nothing else); -1: the item model's own.
[[nodiscard]] int stackTint(const ItemStack& stack);
// A stack of `container` (potion, splash_potion, lingering_potion) holding `potion`; empty if the container item is unknown.
[[nodiscard]] ItemStack makePotionStack(const char* container, const std::string& potion);

[[nodiscard]] bool isBrewingIngredient(const ItemStack& stack);         // PotionBrewing.isIngredient
[[nodiscard]] bool isBrewingContainer(const ItemStack& stack);          // potion, splash or lingering potion, or a glass bottle (a bottle slot takes it)
[[nodiscard]] bool isBrewingFuel(const ItemStack& stack);               // #brewing_fuel: blaze powder
[[nodiscard]] bool hasBrewingMix(const ItemStack& bottle, const ItemStack& ingredient);
// PotionBrewing.mix: what `bottle` becomes with `ingredient` (the bottle itself if nothing).
[[nodiscard]] ItemStack brewingMix(const ItemStack& ingredient, const ItemStack& bottle);

struct BrewingTickResult {
    bool brewed = false;          // a brew finished (the sound plays)
    ItemStack remainder;          // what the ingredient leaves (dragon's breath: a glass bottle) when the slot still holds more: thrown out at the stand
    bool bottlesChanged = false;  // the block's has_bottle_0..2 follow `bottles`
    bool bottles[3] = {};
};
// BrewingStandBlockEntity.serverTick. Slots: 0-2 the bottles, 3 the ingredient, 4 the fuel.
BrewingTickResult tickBrewingStand(BlockStorage& stand);

}  // namespace falcon
