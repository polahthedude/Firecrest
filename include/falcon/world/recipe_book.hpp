#pragma once

#include "falcon/world/menu.hpp"
#include "falcon/world/recipes.hpp"

#include <functional>
#include <string>
#include <vector>

namespace falcon {

class Inventory;

// The four books of the game (RecipeBookType): the inventory's and crafting table's, the furnace's, the blast furnace's and the smoker's.
enum class RecipeBookType : std::uint8_t { Crafting, Furnace, BlastFurnace, Smoker };
// A recipe's book category as the recipe file names it ("category"): crafting's building, redstone, equipment, misc; cooking's food, blocks, misc.
enum class RecipeCategory : std::uint8_t { Misc, Building, Redstone, Equipment, Food, Blocks };

// One tab of a book (RecipeBookComponent.TabInfo): the search tab, or the recipes of one category; the one or two items on it.
struct RecipeBookTab {
    bool search = false;
    RecipeCategory category = RecipeCategory::Misc;
    const char* icon = nullptr;
    const char* icon2 = nullptr;
};
[[nodiscard]] const std::vector<RecipeBookTab>& recipeBookTabs(RecipeBookType book);

// A recipe as the book sees it: what it makes and its ingredients laid out. Shaped: width x height cells (an empty ingredient is an empty cell);
// shapeless: the ingredients in order (width 0: laid row by row over the grid); cooking: one ingredient (1 x 1).
struct BookRecipe {
    std::string id;
    ItemStack result;
    int width = 0;
    int height = 0;
    std::vector<Ingredient> ingredients;
};

// The recipes of a book in collections (RecipeCollection: one per group name, else one per recipe), in their categories, in the order of the
// recipe ids (the files'). `known`: the recipes the player has unlocked.
struct RecipeCollection {
    RecipeCategory category = RecipeCategory::Misc;
    std::vector<BookRecipe> recipes;
};
[[nodiscard]] std::vector<RecipeCollection> recipeBookCollections(const RecipeManager& recipes, RecipeBookType book, const std::function<bool(const std::string&)>& known);

// The grid cell each ingredient goes into (PlaceRecipeHelper.placeRecipe: a recipe less than half the grid wide or high is moved to the middle);
// -1 for an empty cell of a shaped pattern, or one that does not fit.
[[nodiscard]] std::vector<int> recipeGridCells(const BookRecipe& recipe, int gridWidth, int gridHeight);

// What the player has to craft with (StackedItemContents): the count of each item over the 36 inventory slots (only stacks fit for crafting:
// not worn, named or with components) plus `extra` (what is already in the grid).
using ItemCounts = std::vector<int>;  // by item id
[[nodiscard]] ItemCounts craftingStock(const Inventory& inventory, const std::vector<const ItemStack*>& extra);
// Can `times` of the recipe be made from `stock`; `chosen` (if given) gets the item used for each ingredient.
// ponytail: greedy, each ingredient takes the item it has most of; the game's matching finds a fit in the odd case greedy misses one.
[[nodiscard]] bool canCraft(const BookRecipe& recipe, ItemCounts stock, int times, std::vector<int>* chosen = nullptr);
// The most times it can be made at once (getBiggestCraftableStack), up to 64.
[[nodiscard]] int biggestCraftable(const BookRecipe& recipe, const ItemCounts& stock);

// ServerPlaceRecipe: a click on a recipe of the book. The grid (its slots, gridWidth x gridHeight) is emptied into the inventory and filled from it
// with one of the recipe (shift, `useMax`: as many as can be made; the same recipe already in the grid: one more). Ghost: the player lacks it
// (the grid is emptied; the screen shows the recipe in it). Nothing: the grid could not be emptied, or holds as many as it can.
enum class PlaceResult { Placed, Ghost, Nothing };
PlaceResult placeRecipe(const BookRecipe& recipe, const std::vector<Slot*>& grid, int gridWidth, int gridHeight, const std::vector<Slot*>& toClear, Inventory& inventory,
                        bool useMax, bool creative, const std::function<void(const ItemStack&)>& drop);

}  // namespace falcon
