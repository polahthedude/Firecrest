#include "falcon/world/recipe_book.hpp"

#include "falcon/world/enchantments.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <map>
#include <tuple>

namespace falcon {

const std::vector<RecipeBookTab>& recipeBookTabs(RecipeBookType book) {
    using C = RecipeCategory;
    static const RecipeBookTab kSearch{true, C::Misc, "compass", nullptr};
    static const std::vector<RecipeBookTab> kTabs[4] = {
        {kSearch, {false, C::Equipment, "iron_axe", "golden_sword"}, {false, C::Building, "bricks", nullptr}, {false, C::Misc, "lava_bucket", "apple"},
         {false, C::Redstone, "redstone", nullptr}},
        {kSearch, {false, C::Food, "porkchop", nullptr}, {false, C::Blocks, "stone", nullptr}, {false, C::Misc, "lava_bucket", "emerald"}},
        {kSearch, {false, C::Blocks, "redstone_ore", nullptr}, {false, C::Misc, "iron_shovel", "golden_leggings"}},
        {kSearch, {false, C::Food, "porkchop", nullptr}},
    };
    return kTabs[static_cast<int>(book)];
}

std::vector<RecipeCollection> recipeBookCollections(const RecipeManager& recipes, RecipeBookType book, const std::function<bool(const std::string&)>& known) {
    struct Found {
        std::string group;
        std::uint8_t category;
        BookRecipe recipe;
    };
    std::vector<Found> found;
    if (book == RecipeBookType::Crafting) {
        for (const ShapedRecipe& r : recipes.shaped()) {
            if (known(r.id)) found.push_back({r.group, r.category, {r.id, r.result, r.width, r.height, r.cells}});
        }
        for (const ShapelessRecipe& r : recipes.shapeless()) {
            if (known(r.id)) found.push_back({r.group, r.category, {r.id, r.result, 0, 0, r.ingredients}});
        }
        // TransmuteRecipe.display: the input, then the material, shapeless; the result is the input's kind dyed.
        for (const TransmuteRecipe& r : recipes.transmute()) {
            if (known(r.id)) found.push_back({r.group, r.category, {r.id, ItemStack(r.result), 0, 0, {r.input, r.material}}});
        }
    } else {
        const CookingKind kind = book == RecipeBookType::Furnace ? CookingKind::Smelting : book == RecipeBookType::BlastFurnace ? CookingKind::Blasting : CookingKind::Smoking;
        for (const CookingRecipe& r : recipes.cooking()) {
            if (r.kind == kind && known(r.id)) found.push_back({r.group, r.category, {r.id, r.result, 1, 1, {r.ingredient}}});
        }
    }
    for (Found& f : found) {  // (BlastingRecipe / SmokingRecipe.recipeBookCategory: a blast furnace has blocks and misc; a smoker food only)
        if (book == RecipeBookType::BlastFurnace && f.category != static_cast<std::uint8_t>(RecipeCategory::Blocks)) f.category = static_cast<std::uint8_t>(RecipeCategory::Misc);
        if (book == RecipeBookType::Smoker) f.category = static_cast<std::uint8_t>(RecipeCategory::Food);
    }
    std::stable_sort(found.begin(), found.end(), [](const Found& a, const Found& b) { return a.recipe.id < b.recipe.id; });
    std::vector<RecipeCollection> out;
    std::map<std::pair<std::uint8_t, std::string>, std::size_t> byGroup;
    for (Found& f : found) {
        if (f.recipe.result.isEmpty()) continue;
        if (!f.group.empty()) {
            const auto [it, fresh] = byGroup.emplace(std::pair{f.category, f.group}, out.size());
            if (!fresh) {
                out[it->second].recipes.push_back(std::move(f.recipe));
                continue;
            }
        }
        out.push_back({static_cast<RecipeCategory>(f.category), {std::move(f.recipe)}});
    }
    return out;
}

std::vector<int> recipeGridCells(const BookRecipe& recipe, int gridWidth, int gridHeight) {
    std::vector<int> cells(recipe.ingredients.size(), -1);
    if (recipe.width == 0) {  // shapeless: row by row from the first cell
        for (std::size_t i = 0; i < cells.size() && static_cast<int>(i) < gridWidth * gridHeight; ++i) cells[i] = static_cast<int>(i);
        return cells;
    }
    if (recipe.width > gridWidth || recipe.height > gridHeight) return cells;
    const int offX = recipe.width * 2 < gridWidth ? (gridWidth - recipe.width) / 2 : 0;
    const int offY = recipe.height * 2 < gridHeight ? (gridHeight - recipe.height) / 2 : 0;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (recipe.ingredients[i].empty()) continue;
        const int x = static_cast<int>(i) % recipe.width, y = static_cast<int>(i) / recipe.width;
        cells[i] = (y + offY) * gridWidth + x + offX;
    }
    return cells;
}

namespace {

// StackedItemContents: a worn, named or otherwise changed stack is not used up by crafting.
bool usable(const ItemStack& s) { return !s.isEmpty() && s.damage == 0 && s.customName.empty() && !isEnchanted(s); }  // (Inventory.isUsableForCrafting)

}  // namespace

ItemCounts craftingStock(const Inventory& inventory, const std::vector<const ItemStack*>& extra) {
    ItemCounts stock(itemRegistry().size() + 1, 0);
    const auto account = [&](const ItemStack& s) {
        if (usable(s) && itemId(s.item) < stock.size()) stock[itemId(s.item)] += s.count;
    };
    for (int i = 0; i < Inventory::kMainSize; ++i) account(static_cast<const Container&>(inventory).item(i));
    for (const ItemStack* s : extra) account(*s);
    return stock;
}

bool canCraft(const BookRecipe& recipe, ItemCounts stock, int times, std::vector<int>* chosen) {
    if (chosen != nullptr) chosen->clear();
    for (const Ingredient& ingredient : recipe.ingredients) {
        int best = -1;
        for (const std::uint16_t id : ingredient.items) {
            if (id < stock.size() && (best < 0 || stock[id] > stock[static_cast<std::size_t>(best)])) best = id;
        }
        if (!ingredient.empty() && (best < 0 || stock[static_cast<std::size_t>(best)] < times)) return false;
        if (best >= 0 && !ingredient.empty()) stock[static_cast<std::size_t>(best)] -= times;
        if (chosen != nullptr) chosen->push_back(ingredient.empty() ? -1 : best);
    }
    return true;
}

int biggestCraftable(const BookRecipe& recipe, const ItemCounts& stock) {
    int n = 0;
    while (n < 64 && canCraft(recipe, stock, n + 1)) ++n;
    return n;
}

PlaceResult placeRecipe(const BookRecipe& recipe, const std::vector<Slot*>& grid, int gridWidth, int gridHeight, const std::vector<Slot*>& toClear, Inventory& inventory,
                        bool useMax, bool creative, const std::function<void(const ItemStack&)>& drop) {
    if (!creative) {  // testClearGrid: what is in the grid must fit in the inventory (in creative it may fall out)
        Inventory room = inventory;
        for (const Slot* s : toClear) {
            ItemStack stack = s->getItem();
            if (!stack.isEmpty() && (room.add(stack), !stack.isEmpty())) return PlaceResult::Nothing;
        }
    }
    const std::vector<int> cells = recipeGridCells(recipe, gridWidth, gridHeight);
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (cells[i] < 0 && !recipe.ingredients[i].empty()) return PlaceResult::Nothing;  // (too big for the grid)
    }
    std::vector<const ItemStack*> inGrid;
    for (const Slot* s : grid) inGrid.push_back(&s->getItem());
    const ItemCounts stock = craftingStock(inventory, inGrid);
    // The grid already holds this recipe: every ingredient in its cell, nothing else.
    std::vector<const Ingredient*> expected(grid.size(), nullptr);
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (cells[i] >= 0) expected[static_cast<std::size_t>(cells[i])] = &recipe.ingredients[i];
    }
    bool matches = true;
    for (std::size_t c = 0; c < grid.size(); ++c) {
        const ItemStack& s = grid[c]->getItem();
        matches = matches && (expected[c] == nullptr ? s.isEmpty() : !s.isEmpty() && expected[c]->test(s.item));
    }
    const auto clear = [&] {
        for (Slot* s : toClear) {
            const ItemStack stack = s->getItem();
            if (stack.isEmpty()) continue;
            s->set(ItemStack());
            inventory.placeItemBack(stack, drop);
        }
    };
    if (!matches && !canCraft(recipe, stock, 1)) {
        clear();
        return PlaceResult::Ghost;
    }
    const int biggest = biggestCraftable(recipe, stock);
    int amount = useMax ? biggest : 1;
    if (matches) {
        int least = 1 << 30;
        for (const Slot* s : grid) {
            const ItemStack& st = s->getItem();
            if (st.isEmpty()) continue;
            if (std::min(biggest, st.maxStackSize()) < st.count + 1) return PlaceResult::Nothing;  // (as many as can be)
            least = std::min(least, st.count);
        }
        if (!useMax) amount = least + 1;
    }
    std::vector<int> chosen;
    if (!canCraft(recipe, stock, amount, &chosen)) return PlaceResult::Nothing;
    int fits = amount;
    for (const int id : chosen) {
        if (id >= 0) fits = std::min(fits, itemRegistry().item(static_cast<Item>(id)).maxStack);
    }
    if (fits != amount && !canCraft(recipe, stock, amount = fits, &chosen)) return PlaceResult::Nothing;
    clear();
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (cells[i] < 0 || chosen[i] < 0) continue;
        Slot& slot = *grid[static_cast<std::size_t>(cells[i])];
        for (int left = amount; left > 0;) {  // moveItemToGrid: from the first stack of that item that fits on what is there
            int from = -1;
            for (int k = 0; k < Inventory::kMainSize && from < 0; ++k) {
                const ItemStack& s = inventory.item(k);
                if (usable(s) && itemId(s.item) == chosen[i] && (slot.getItem().isEmpty() || isSameItemSameComponents(s, slot.getItem()))) from = k;
            }
            if (from < 0) break;
            ItemStack taken = inventory.removeItem(from, left);
            left -= taken.count;
            if (!slot.getItem().isEmpty()) taken.count += slot.getItem().count;
            slot.set(std::move(taken));
        }
    }
    return PlaceResult::Placed;
}

}  // namespace falcon
