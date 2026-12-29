#include "falcon/game/crafting_screen.hpp"

#include "falcon/ui/menu_colors.hpp"
#include "falcon/game/inventory_screen.hpp"

#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <optional>

namespace falcon {
namespace {

constexpr int kStrip = 12;       // cells of the strip on screen, where there is room
constexpr int kMainSlots = 36;   // the hotbar and the 27 above it: what crafting takes from
constexpr int kCell = 22, kMaxPanelW = 2 * 10 + kStrip * kCell, kTabH = 24, kBodyH = 152;
constexpr std::uint32_t kDark = 0xFF404040u;

constexpr std::array<const char*, CraftingScreen::kCategories> kNames = {"Structures", "Tools & Weapons", "Food", "Armour", "Mechanisms", "Transport", "Decorations"};
constexpr std::array<const char*, CraftingScreen::kCategories> kIcons = {"oak_planks", "iron_pickaxe", "apple", "iron_chestplate", "lever", "rail", "painting"};
constexpr std::array<const char*, CraftingScreen::kCategories> kPictures = {"lce:icon_structures", "lce:icon_tools", "lce:icon_food", "lce:icon_armour", "lce:icon_mechanisms", "lce:icon_transport", "lce:icon_decoration"};

// Legacy4J's crafting types (the side tabs after plain crafting) and the tabs on top of each: a title, an icon, and what it takes.
struct Mode {
    const char* title;
    const char* icon;
    bool (*takes)(const std::string& item);
};
bool isDye(const std::string& n) { return n.ends_with("_dye"); }
constexpr std::array<const char*, CraftingScreen::kTypes> kTypeIcons = {"crafting_table", "white_banner", "firework_rocket", "light_blue_dye"};
const std::array<std::vector<Mode>, CraftingScreen::kTypes>& typeModes() {
    static const std::array<std::vector<Mode>, CraftingScreen::kTypes> kModes = {{
        {},
        {{"Copy Banner", "white_banner", [](const std::string& n) { return n.ends_with("_banner"); }},
         {"Shield", "shield", [](const std::string& n) { return n.ends_with("_banner") || n == "shield"; }}},
        {{"Firework Star", "gunpowder", [](const std::string& n) {
              return n == "gunpowder" || isDye(n) || n == "fire_charge" || n == "gold_nugget" || n == "feather" || n == "diamond" || n == "glowstone_dust" ||
                     n.ends_with("_head") || n.ends_with("_skull");
          }},
         {"Fade", "firework_star", [](const std::string& n) { return n == "firework_star" || isDye(n); }},
         {"Firework Rocket", "firework_rocket", [](const std::string& n) { return n == "paper" || n == "gunpowder" || n == "firework_star"; }}},
        {{"Armour", "leather_chestplate", [](const std::string& n) { return n.starts_with("leather_") || n == "wolf_armor" || isDye(n); }},
         {"Dyes", "light_blue_dye", isDye},
         {"Decorated Pot", "decorated_pot", [](const std::string& n) { return n == "brick" || n.ends_with("_pottery_sherd"); }}},
    }};
    return kModes;
}

// The game's slot: a grey square, dark at the top left, white at the bottom right.
void slot(GuiGraphics& g, int x, int y, int size = 18, std::uint32_t fill = menuColors.slot) {
    g.fill(x, y, x + size, y + size, menuColors.slotDark);
    g.fill(x + 1, y + 1, x + size, y + size, menuColors.slotLight);
    g.fill(x + 1, y + 1, x + size - 1, y + size - 1, fill);
}

// LCE's "missing": a light red slot with a yellow "!" badge at its top left.
void missing(GuiGraphics& g, int x, int y) {
    g.fill(x + 1, y + 1, x + 8, y + 9, 0xFF000000u);
    g.fill(x + 2, y + 2, x + 7, y + 8, 0xFFFFE000u);
    g.fill(x + 4, y + 3, x + 5, y + 6, 0xFF000000u);
    g.fill(x + 4, y + 7, x + 5, y + 8, 0xFF000000u);
}

// LCE's chosen cell: a two-pixel grey-green frame round it.
void chosen(GuiGraphics& g, int x, int y, int w, int h) {
    for (int i = 0; i < 2; ++i) {
        const std::uint32_t c = i == 0 ? 0xFF5A7D50u : 0xFFB8C8B0u;
        const int o = 2 - i;
        g.fill(x - o, y - o, x + w + o, y - o + 1, c);
        g.fill(x - o, y + h + o - 1, x + w + o, y + h + o, c);
        g.fill(x - o, y - o, x - o + 1, y + h + o, c);
        g.fill(x + w + o - 1, y - o, x + w + o, y + h + o, c);
    }
}

// A recessed box of the panel (LCE's darker grey well with a label).
void box(GuiGraphics& g, int x, int y, int w, int h) {
    g.fill(x, y, x + w, y + h, menuColors.slotDark);
    g.fill(x + 1, y + 1, x + w, y + h, menuColors.slotLight);
    g.fill(x + 1, y + 1, x + w - 1, y + h - 1, menuColors.box);
}

// LCE's category of what a recipe makes: armour and transport by name, the rest by the creative tab the item is in.
int categoryOf(const ItemStack& result) {
    const std::string& n = result.type().name;
    const auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
    if (n.ends_with("_helmet") || n.ends_with("_chestplate") || n.ends_with("_leggings") || n.ends_with("_boots") || has("horse_armor") || n == "turtle_helmet") return 3;
    if (has("rail") || has("minecart") || has("boat") || has("_raft") || n == "saddle" || n.ends_with("_on_a_stick")) return 5;
    static const std::array<std::pair<const char*, int>, 9> kTabs = {{{"minecraft:food_and_drinks", 2},
                                                                       {"minecraft:redstone_blocks", 4},
                                                                       {"minecraft:combat", 1},
                                                                       {"minecraft:tools_and_utilities", 1},
                                                                       {"minecraft:functional_blocks", 6},
                                                                       {"minecraft:colored_blocks", 6},
                                                                       {"minecraft:building_blocks", 0},
                                                                       {"minecraft:natural_blocks", 0},
                                                                       {"minecraft:ingredients", 0}}};
    if (const auto tabs = currentCreativeTabs()) {
        for (const auto& [id, category] : kTabs) {
            if (const CreativeTab* t = tabs->find(id); t != nullptr && t->contains(result)) return category;
        }
    }
    return 6;
}

}  // namespace

CraftingScreen::CraftingScreen(ScreenNavigator& navigator, ScreenServices& services, int grid, std::function<void()> closed)
    : Screen(navigator), services_(services), grid_(grid), closed_(std::move(closed)) {
    if (services_.session != nullptr) services_.session->unlockRecipes();
    build();
    for (int c = 0; c < kCategories; ++c) {  // (opens on the first category with something to make)
        if (!all_[static_cast<std::size_t>(c)].empty() && all_[static_cast<std::size_t>(c)].front().craftable) {
            category_ = c;
            break;
        }
    }
}

std::vector<CraftingScreen::Cell> CraftingScreen::plan(const Option& option) const {
    std::vector<Cell> cells(static_cast<std::size_t>(grid_ * grid_));
    const auto recipes = currentRecipeManager();
    if (!recipes || services_.session == nullptr) return cells;
    Inventory& inventory = services_.session->inventory();
    std::array<int, kMainSlots> left{};
    for (int i = 0; i < kMainSlots; ++i) left[static_cast<std::size_t>(i)] = inventory.item(i).isEmpty() ? 0 : inventory.item(i).count;
    // ponytail: the first slot that fits each ingredient, in order; an ingredient that takes "any plank" may use up the one plank another
    // needed, where a smarter choice would have fitted. Rare in the game's recipes.
    const auto fill = [&](Cell& cell, const Ingredient& ingredient) {
        cell.used = true;
        for (int i = 0; i < kMainSlots; ++i) {
            if (left[static_cast<std::size_t>(i)] > 0 && ingredient.test(inventory.item(i).item)) {
                --left[static_cast<std::size_t>(i)];
                cell.slot = i;
                cell.shown = inventory.item(i).copyWithCount(1);
                return;
            }
        }
        cell.shown = ItemStack(static_cast<Item>(ingredient.items.front()), 1);  // (what it could be: the first item it takes)
    };
    if (option.shaped) {
        const ShapedRecipe& r = recipes->shaped()[static_cast<std::size_t>(option.recipe)];
        for (int y = 0; y < r.height; ++y) {
            for (int x = 0; x < r.width; ++x) {
                const Ingredient& ingredient = r.cells[static_cast<std::size_t>(y * r.width + x)];
                if (!ingredient.empty()) fill(cells[static_cast<std::size_t>(y * grid_ + x)], ingredient);
            }
        }
    } else {
        const ShapelessRecipe& r = recipes->shapeless()[static_cast<std::size_t>(option.recipe)];
        for (std::size_t i = 0; i < r.ingredients.size(); ++i) {
            if (!r.ingredients[i].empty()) fill(cells[i], r.ingredients[i]);
        }
    }
    return cells;
}

bool CraftingScreen::craftable(const Option& option) const {
    const std::vector<Cell> cells = plan(option);
    return std::none_of(cells.begin(), cells.end(), [](const Cell& c) { return c.used && c.slot < 0; });
}

std::size_t CraftingScreen::made() const {
    if (services_.session == nullptr) return 0;
    std::size_t h = services_.session->knownRecipeCount();
    const auto mix = [&h](std::size_t v) { h = (h ^ v) * 16777619u; };
    for (int i = 0; i < kMainSlots; ++i) {
        const ItemStack& stack = services_.session->inventory().item(i);
        mix(stack.isEmpty() ? 0 : static_cast<std::size_t>(stack.item) + 1), mix(stack.isEmpty() ? 0 : static_cast<std::size_t>(stack.count));
    }
    return h;
}

// After every craft, and whenever anything else changes what the player holds: the recipes the new items open are listed at once, and what can be
// made now comes first. The group pointed at stays under the pointer, on the same recipe, so the next press makes another of it.
void CraftingScreen::refresh() {
    if (services_.session == nullptr || made() == made_) return;
    services_.session->unlockRecipes();
    auto& list = all_[static_cast<std::size_t>(category_)];
    const int at = type_ != 0 ? -1 : filling() ? chosen_ : pointerGroup();
    std::optional<Option> kept;
    if (at >= 0 && at < static_cast<int>(list.size())) {
        const Group& g = list[static_cast<std::size_t>(at)];
        kept = g.variants[static_cast<std::size_t>(g.shown)];
    }
    build();
    for (std::size_t i = 0; kept && i < list.size(); ++i) {
        auto& variants = list[i].variants;
        const auto same = std::find_if(variants.begin(), variants.end(), [&](const Option& o) { return o.shaped == kept->shaped && o.recipe == kept->recipe; });
        if (same == variants.end()) continue;
        list[i].shown = static_cast<int>(same - variants.begin());
        moveTo(list, i, static_cast<std::size_t>(at));
        break;
    }
    scroll_ = std::clamp(scroll_, 0, mostScroll());
}

void CraftingScreen::build() {
    made_ = made();
    for (auto& c : all_) c.clear();
    const auto recipes = currentRecipeManager();
    if (!recipes) return;
    const auto known = [&](const std::string& id) { return services_.session == nullptr || services_.session->recipeUnlocked(id); };  // (a recipe not unlocked is not listed)
    std::map<std::string, std::pair<int, std::size_t>> groupOf;  // group name -> category, index
    const auto offer = [&](bool shaped, int index, const ItemStack& result, const std::string& group) {
        if (result.isEmpty()) return;
        const Option option{shaped, index, result};
        const std::string key = group.empty() ? "#" + result.type().name : group;  // (no group: each result its own cell)
        auto found = groupOf.find(key);
        if (found == groupOf.end()) {
            const int category = categoryOf(result);
            auto& list = all_[static_cast<std::size_t>(category)];
            found = groupOf.emplace(key, std::pair{category, list.size()}).first;
            list.emplace_back();
        }
        all_[static_cast<std::size_t>(found->second.first)][found->second.second].variants.push_back(option);  // (another recipe of the same item too)
    };
    for (std::size_t i = 0; i < recipes->shaped().size(); ++i) {
        const ShapedRecipe& r = recipes->shaped()[i];
        if (r.width <= grid_ && r.height <= grid_ && known(r.id)) offer(true, static_cast<int>(i), r.result, r.group);
    }
    for (std::size_t i = 0; i < recipes->shapeless().size(); ++i) {
        const ShapelessRecipe& r = recipes->shapeless()[i];
        if (!r.ingredients.empty() && static_cast<int>(r.ingredients.size()) <= grid_ * grid_ && known(r.id)) offer(false, static_cast<int>(i), r.result, r.group);
    }
    // What can be made comes first (and shows its first variant that can be made); the rest after it, as the recipes come.
    for (auto& list : all_) {
        for (Group& g : list) {
            g.shown = 0;
            g.craftable = false;
            for (std::size_t v = 0; v < g.variants.size(); ++v) {
                if (craftable(g.variants[v])) {
                    g.craftable = true;
                    g.shown = static_cast<int>(v);
                    break;
                }
            }
        }
        const auto split = std::stable_partition(list.begin(), list.end(), [](const Group& g) { return g.craftable; });
        if (services_.session != nullptr && services_.session->filteringCraftable()) list.erase(split, list.end());  // (the book's filter: only what can be made)
    }
}

void CraftingScreen::openInventory() {
    ScreenNavigator& navigator = navigator_;
    ScreenServices& services = services_;
    navigator.playButtonClick();
    onClose();
    navigator.push(std::make_unique<InventoryScreen>(navigator, services));
}

void CraftingScreen::drawSecondTabs(GuiGraphics& g, ItemIcons& icons, int current) {
    for (int c = 0; c <= kCategories; ++c) {
        const Rect r = secondTab(c);
        consoleCell(g, r, c == current ? 1 : 0);
        const char* item = c < kCategories ? kIcons[static_cast<std::size_t>(c)] : "chest";
        drawMenuPicture(g, icons, c < kCategories ? kPictures[static_cast<std::size_t>(c)] : "", ItemStack(itemRegistry().find(item).value_or(Item::Air), 1), r.x + 2, r.y + 1);
    }
}

void CraftingScreen::showCategory(int category) {
    if (filling() && (category < 0 || category >= kCategories)) return openInventory();
    category_ = (category + kCategories) % kCategories;
    scroll_ = 0, chosen_ = 0;
    focusFirst();
}

bool CraftingScreen::mayCraft(const CraftingMatch& match) const {  // (the game rule limited_crafting)
    const auto& known = services_.session->inventoryMenu().player().mayCraft;
    return !known || known(match.recipeId);
}

void CraftingScreen::craft(Group& group) {
    const Option& option = group.variants[static_cast<std::size_t>(group.shown)];
    const std::vector<Cell> cells = plan(option);
    const auto recipes = currentRecipeManager();
    if (!recipes || services_.session == nullptr) return;
    if (std::any_of(cells.begin(), cells.end(), [](const Cell& c) { return c.used && c.slot < 0; })) return navigator_.playMenuSound("falcon:ui.fail");
    Inventory& inventory = services_.session->inventory();
    std::vector<ItemStack> grid(cells.size());
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (cells[i].slot >= 0) grid[i] = inventory.item(cells[i].slot).copyWithCount(1);
    }
    const auto match = recipes->find(CraftingInput::fromGrid(grid_, grid_, grid));  // (the result as the game assembles it, and what stays behind)
    if (!match || match->result.isEmpty()) return navigator_.playMenuSound("falcon:ui.fail");
    if (!mayCraft(*match)) return navigator_.playMenuSound("falcon:ui.fail");
    std::vector<int> slots;
    for (const Cell& c : cells) slots.push_back(c.slot);
    give(slots, match->result, match->remainders);
    refresh();
}

// One of each of `slots` (-1: none) out of the inventory, and the result and what stays behind into it.
void CraftingScreen::give(const std::vector<int>& slots, const ItemStack& result, const std::vector<ItemStack>& remainders) {
    if (services_.session->isRemote() && grid_ == 2) {  // (made by clicks, which the server hears; its crafting table has a window of its own)
        services_.session->inventoryMenu().craftByClicks(slots);
        navigator_.playButtonClick();
        return;
    }
    Inventory& inventory = services_.session->inventory();
    for (const int s : slots) {
        if (s < 0) continue;
        ItemStack& stack = inventory.item(s);
        stack.shrink(1);
        if (stack.isEmpty()) stack = ItemStack();
    }
    const MenuPlayer& player = services_.session->inventoryMenu().player();
    const auto add = [&](ItemStack stack) {
        if (stack.isEmpty()) return;
        inventory.add(stack);
        player.drop(stack);  // (what did not fit falls at the player's feet)
    };
    add(result);
    for (const ItemStack& rest : remainders) add(rest);  // (a bucket from the milk of a cake)
    navigator_.playButtonClick();
}

int CraftingScreen::usedOf(int slot) const { return static_cast<int>(std::count(placed_.begin(), placed_.end(), slot)); }

bool CraftingScreen::allowed(const ItemStack& stack) const {
    const auto& modes = typeModes()[static_cast<std::size_t>(type_)];
    return !stack.isEmpty() && category_ < static_cast<int>(modes.size()) && modes[static_cast<std::size_t>(category_)].takes(stack.type().name);
}

ItemStack CraftingScreen::placedResult() const {
    const auto recipes = currentRecipeManager();
    if (!recipes || services_.session == nullptr) return {};
    std::vector<ItemStack> grid(9);
    bool any = false;
    for (std::size_t i = 0; i < 9; ++i) {
        if (placed_[i] >= 0) grid[i] = services_.session->inventory().item(placed_[i]).copyWithCount(1), any = true;
    }
    if (!any) return {};
    const auto match = recipes->find(CraftingInput::fromGrid(3, 3, grid));
    return match && mayCraft(*match) ? match->result : ItemStack();
}

void CraftingScreen::craftPlaced() {
    const auto recipes = currentRecipeManager();
    if (!recipes || services_.session == nullptr) return;
    Inventory& inventory = services_.session->inventory();
    std::vector<ItemStack> grid(9);
    for (std::size_t i = 0; i < 9; ++i) {
        if (placed_[i] >= 0) grid[i] = inventory.item(placed_[i]).copyWithCount(1);
    }
    const auto match = recipes->find(CraftingInput::fromGrid(3, 3, grid));
    if (!match || match->result.isEmpty()) return navigator_.playMenuSound("falcon:ui.fail");
    if (!mayCraft(*match)) return navigator_.playMenuSound("falcon:ui.fail");
    give(std::vector<int>(placed_.begin(), placed_.end()), match->result, match->remainders);
    for (int& p : placed_) {  // (the same again while the inventory has it: a cell whose item ran out empties)
        if (p >= 0 && usedOf(p) > inventory.item(p).count) p = -1;
    }
}

void CraftingScreen::showType(int type) {
    if (type_ != type) placed_.fill(-1);
    type_ = type;
    category_ = 0;
    if (type == 0) {  // (back on the first category with something to make)
        for (int c = 0; c < kCategories; ++c) {
            if (!all_[static_cast<std::size_t>(c)].empty() && all_[static_cast<std::size_t>(c)].front().craftable) {
                category_ = c;
                break;
            }
        }
    }
    scroll_ = 0, chosen_ = 0;
    focusFirst();
}

std::vector<int> CraftingScreen::offered() const {
    std::vector<int> slots;
    if (services_.session == nullptr) return slots;
    for (int i = 0; i < kMainSlots; ++i) {
        if (allowed(services_.session->inventory().item(i))) slots.push_back(i);
    }
    return slots;
}

int CraftingScreen::mostScroll() const {
    if (!filling()) return std::max(0, cells() - strip_);
    return std::max(0, (cells() + rowOf() - 1) / rowOf() - kSecondRows) * rowOf();
}

void CraftingScreen::scrollBarTo(double y) {
    const int steps = mostScroll() / rowOf();
    scroll_ = std::clamp(static_cast<int>((y - kSecondBar.y) / kSecondBar.height * (steps + 1)), 0, steps) * rowOf();
}

CraftingScreen::Group* CraftingScreen::picked() {
    auto& list = all_[static_cast<std::size_t>(category_)];
    if (type_ != 0 || list.empty()) return nullptr;
    chosen_ = std::clamp(chosen_, 0, static_cast<int>(list.size()) - 1);
    return &list[static_cast<std::size_t>(chosen_)];
}

void CraftingScreen::init() {
    if (filling()) {
        strip_ = kSecondCols * kSecondRows;
        scroll_ = std::clamp(scroll_ / rowOf() * rowOf(), 0, mostScroll());
        return;
    }
    const int h = kTabH + kBodyH;
    const int side = grid_ == 3 ? 12 : 0;  // (room for the type tabs at the left)
    // On a narrow screen the strip shows fewer cells, and the two boxes under it go from equal halves to just what is in them.
    const int w = std::clamp(width_ - 2 * side, 232, kMaxPanelW), room = w - 16;
    strip_ = (w - 20) / kCell;
    small_ = std::clamp((room - 118) / 9, 10, 14);
    rightW_ = w == kMaxPanelW ? room / 2 : 9 * small_ + 4;
    leftW_ = room - rightW_;
    pad_ = std::clamp(leftW_ - 112, 1, 14);
    panel_ = {width_ / 2 - w / 2 + side, std::max(2, (height_ - h) / 2), w, h};
}

int CraftingScreen::tabCount() const { return type_ == 0 ? kCategories : static_cast<int>(typeModes()[static_cast<std::size_t>(type_)].size()); }

Rect CraftingScreen::body() const { return {panel_.x, panel_.y + kTabH - 2, panel_.width, kBodyH + 2}; }

Rect CraftingScreen::tab(int category) const {
    if (filling()) return secondTab(category);
    return consoleTabRect(body(), type_ == 0 ? kCategories : 4, category, kTabH - 2);
}

Rect CraftingScreen::sideTab(int type) const {
    if (filling()) return secondType(type);
    return {panel_.x - 26, panel_.y + kTabH + 4 + type * 30, 26, 28};
}

Rect CraftingScreen::invCell(int slot) const {
    if (filling()) {  // (four in a row right of the grid; nowhere when the tab does not take it or it is out of view)
        const std::vector<int> slots = offered();
        const int at = static_cast<int>(std::find(slots.begin(), slots.end(), slot) - slots.begin()) - scroll_;
        if (at < 0 || at + scroll_ >= static_cast<int>(slots.size()) || at >= 4 * kSecondRows) return {};
        return secondCell(at / 4 * kSecondCols + 4 + at % 4);
    }
    const int rightX = panel_.x + 6 + leftW_ + 4;
    const int row = slot < 9 ? 3 : (slot - 9) / 9, col = slot % 9;
    const int lowY = panel_.y + kTabH - 2 + 72;
    return {rightX + (rightW_ - 9 * small_) / 2 + col * small_, lowY + 15 + row * small_ + (row == 3 ? 3 : 0), small_, small_};
}

Rect CraftingScreen::gridCell(int cell) const {
    if (filling()) return secondCell(cell / 3 * kSecondCols + cell % 3);
    const int lowY = panel_.y + kTabH - 2 + 72;
    return {panel_.x + 6 + pad_ + (cell % 3) * 18, lowY + 16 + (cell / 3) * 18, 18, 18};
}

Rect CraftingScreen::resultCell() const {
    if (filling()) return kSecondCraft;
    const int lowY = panel_.y + kTabH - 2 + 72;
    return {panel_.x + 6 + pad_ + 82, lowY + 16 + 27 - 13, 26, 26};
}

Rect CraftingScreen::filterButton() const {
    if (filling()) return kSecondFilter;
    return {panel_.x + panel_.width - 32, panel_.y + kTabH + 2, 26, 16};  // (clear of the centred category title on the narrowest panel)
}

Rect CraftingScreen::stripCell(int visibleIndex) const {
    if (filling()) return secondCell(visibleIndex);
    return {panel_.x + 10 + visibleIndex * kCell, panel_.y + kTabH + 24, kCell, kCell};
}

int CraftingScreen::groupAt(double x, double y) const {
    if (type_ != 0) return -1;
    const auto& list = all_[static_cast<std::size_t>(category_)];
    for (int i = 0; i < strip_ && scroll_ + i < static_cast<int>(list.size()); ++i) {
        const Rect r = stripCell(i);
        if (x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height) return scroll_ + i;
    }
    return -1;
}

int CraftingScreen::pointerGroup() const {
    double px = 0.0, py = 0.0;
    navigator_.pointerPosition(px, py);
    return groupAt(px, py);
}

void CraftingScreen::addNavTargets(std::vector<NavTarget>& out) {
    if (type_ == 0) {
        const auto& list = all_[static_cast<std::size_t>(category_)];
        for (int i = 0; i < strip_ && scroll_ + i < static_cast<int>(list.size()); ++i) out.push_back({stripCell(i)});
        out.push_back({filterButton()});
        if (filling() && !list.empty()) {
            out.push_back({kSecondCraft});
            if (const Group* g = picked(); g != nullptr && g->variants.size() > 1) out.push_back({kSecondBack}), out.push_back({kSecondNext});
        }
    } else {
        for (int i = 0; i < 9; ++i) out.push_back({gridCell(i)});
        out.push_back({resultCell()});
        for (int i = 0; i < kMainSlots; ++i) {
            if (const Rect r = invCell(i); r.width > 0) out.push_back({r});
        }
    }
    for (int c = 0; c < tabCount(); ++c) out.push_back({tab(c)});
    if (grid_ == 3) {
        for (int t = 0; t < kTypes; ++t) out.push_back({sideTab(t)});
    }
}

bool CraftingScreen::focusFirst() {
    Rect r = type_ == 0 ? stripCell(0) : invCell(9);
    if (filling() && type_ != 0) r = secondCell(4);
    navigator_.pointAt(r.x + r.width / 2.0, r.y + r.height / 2.0);
    return true;
}

bool CraftingScreen::keyPressed(int key, int mods) {
    constexpr int kTab = 258, kRight = 262, kLeft = 263, kDown = 264, kUp = 265;
    auto& list = all_[static_cast<std::size_t>(category_)];
    if (key == kTab) {
        if (type_ == 0) {
            showCategory(category_ + ((mods & 1) != 0 ? -1 : 1));
        } else {
            category_ = (category_ + ((mods & 1) != 0 ? -1 : 1) + tabCount()) % tabCount();
            scroll_ = 0;
        }
        return true;
    }
    if (filling()) {  // (past the last row in view: the next one)
        double px = 0.0, py = 0.0;
        navigator_.pointerPosition(px, py);
        const bool over = px >= secondCell(type_ == 0 ? 0 : 4).x && px < kSecondBar.x;
        if (key == kDown && over && scroll_ < mostScroll() && py >= secondCell(2 * kSecondCols).y && py < kSecondBar.y + kSecondBar.height) return scroll_ += rowOf(), true;
        if (key == kUp && over && scroll_ > 0 && py >= kSecondBar.y && py < secondCell(kSecondCols).y) return scroll_ -= rowOf(), true;
        return Screen::keyPressed(key, mods);
    }
    if (type_ != 0) return Screen::keyPressed(key, mods);
    if (const int g = pointerGroup(); g >= 0) {
        Group& group = list[static_cast<std::size_t>(g)];
        if (key == kUp || key == kDown) {  // the group's other variants (LCE's vertical list on the cell)
            group.shown = std::clamp(group.shown + (key == kDown ? 1 : -1), 0, static_cast<int>(group.variants.size()) - 1);
            return true;
        }
        // The strip pages at its ends.
        if (key == kRight && g == scroll_ + strip_ - 1 && g + 1 < static_cast<int>(list.size())) return ++scroll_, true;
        if (key == kLeft && g == scroll_ && scroll_ > 0) return --scroll_, true;
    }
    return Screen::keyPressed(key, mods);
}

bool CraftingScreen::mouseClicked(double x, double y, int button) {
    const auto in = [&](const Rect& r) { return x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height; };
    for (int t = 0; grid_ == 3 && t < kTypes; ++t) {
        if (in(sideTab(t))) {
            navigator_.playButtonClick();
            showType(t);
            return true;
        }
    }
    for (int c = 0; c < tabCount(); ++c) {
        if (in(tab(c))) {
            navigator_.playButtonClick();
            if (type_ == 0) showCategory(c);
            else category_ = c, scroll_ = 0;
            return true;
        }
    }
    if (filling() && type_ == 0 && secondTab(kCategories).contains(x, y)) return openInventory(), true;
    if (filling() && button == 0 && kSecondBar.contains(x, y)) {
        barHeld_ = true, scrollBarTo(y);
        return true;
    }
    if (Group* group = filling() ? picked() : nullptr; group != nullptr) {
        if (kSecondCraft.contains(x, y)) return craft(*group), true;
        if (group->variants.size() > 1 && (kSecondBack.contains(x, y) || kSecondNext.contains(x, y))) {
            step(*group, kSecondNext.contains(x, y) ? 1 : -1);
            navigator_.playButtonClick();
            return true;
        }
        if (const int g = groupAt(x, y); g >= 0 && (g != chosen_ || button != 0)) {
            if (g == chosen_) group->shown = (group->shown + 1) % static_cast<int>(group->variants.size());  // (Y: the group's next)
            chosen_ = g;
            navigator_.playButtonClick();
            return true;
        }
    }
    if (type_ != 0 && services_.session != nullptr) {  // a type page: the grid, the result, the inventory
        for (int i = 0; i < 9; ++i) {
            if (in(gridCell(i))) return placed_[static_cast<std::size_t>(i)] = -1, true;
        }
        if (in(resultCell())) return craftPlaced(), true;
        Inventory& inventory = services_.session->inventory();
        for (int s = 0; s < kMainSlots; ++s) {
            if (!in(invCell(s))) continue;
            const ItemStack& stack = inventory.item(s);
            if (!allowed(stack) || usedOf(s) >= stack.count) return true;
            if (const auto free = std::find(placed_.begin(), placed_.end(), -1); free != placed_.end()) *free = s;
            return true;
        }
    }
    if (type_ == 0 && services_.session != nullptr && in(filterButton())) {  // the book's filter: only what can be made, or all
        services_.session->setFilteringCraftable(!services_.session->filteringCraftable());
        navigator_.playButtonClick();
        build();
        scroll_ = 0, chosen_ = 0;
        return true;
    }
    if (const int g = groupAt(x, y); g >= 0 && button == 0) {
        craft(all_[static_cast<std::size_t>(category_)][static_cast<std::size_t>(g)]);
        return true;
    }
    return Screen::mouseClicked(x, y, button);
}

void CraftingScreen::mouseDragged(double x, double y) {
    if (barHeld_) return scrollBarTo(y);
    Screen::mouseDragged(x, y);
}

void CraftingScreen::mouseReleased(double x, double y, int button) {
    barHeld_ = false;
    Screen::mouseReleased(x, y, button);
}

bool CraftingScreen::mouseScrolled(double x, double y, double dy) {
    if (filling()) return scroll_ = std::clamp(scroll_ - (dy > 0 ? rowOf() : -rowOf()), 0, mostScroll()), true;
    if (const int g = groupAt(x, y); g >= 0) {  // over a cell: its variants
        Group& group = all_[static_cast<std::size_t>(category_)][static_cast<std::size_t>(g)];
        group.shown = std::clamp(group.shown + (dy < 0 ? 1 : -1), 0, static_cast<int>(group.variants.size()) - 1);
        return true;
    }
    const int most = std::max(0, static_cast<int>(all_[static_cast<std::size_t>(category_)].size()) - strip_);
    scroll_ = std::clamp(scroll_ - (dy > 0 ? 1 : -1), 0, most);
    return true;
}

void CraftingScreen::onClose() {
    const std::function<void()> closed = closed_;
    Screen::onClose();  // (this is gone after it)
    if (closed) closed();
}

// The small inventory at the lower right; on a type page what the chosen tab does not take (or is all in the grid) is faded.
void CraftingScreen::drawInventory(GuiGraphics& g, ItemIcons& icons) {
    Inventory& inventory = services_.session->inventory();
    for (int i = 0; i < kMainSlots; ++i) {
        const Rect r = invCell(i);
        slot(g, r.x, r.y, r.width);
        const ItemStack& stack = inventory.item(i);
        if (stack.isEmpty()) continue;
        g.pushPose();
        g.pose().translate(static_cast<float>(r.x + 1), static_cast<float>(r.y + 1)).scale(static_cast<float>(small_ - 2) / 16.0f);
        drawItemStack(g, icons, stack, 0, 0);
        g.popPose();
        if (type_ != 0 && (!allowed(stack) || usedOf(i) >= stack.count)) g.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + r.height - 1, withAlphaOf(0x90000000u, menuColors.panel));
    }
}

// A type page (Legacy4J's banner, firework and dye crafting): the tab's title, the result's tooltip at the top right; the grid as filled,
// the arrow and the result at the lower left; the inventory at the lower right.
void CraftingScreen::renderType(GuiGraphics& g, ItemIcons& icons) {
    const auto& modes = typeModes()[static_cast<std::size_t>(type_)];
    const int bodyY = panel_.y + kTabH - 2, lowY = bodyY + 72, lowH = kBodyH - 76;
    const int leftX = panel_.x + 6, rightX = leftX + leftW_ + 4;
    const std::string title = modes[static_cast<std::size_t>(category_)].title;
    g.text(title, static_cast<float>(leftX + leftW_ / 2 - g.textWidth(title) / 2), static_cast<float>(bodyY + 12), kDark, false);
    const std::string hint = "Add from the inventory";
    g.text(hint, static_cast<float>(leftX + leftW_ / 2 - g.textWidth(hint) / 2), static_cast<float>(bodyY + 32), menuColors.faint, false);
    box(g, rightX, bodyY + 6, rightW_, 62);
    box(g, leftX, lowY, leftW_, lowH);
    box(g, rightX, lowY, rightW_, lowH);
    const ItemStack result = placedResult();
    if (!result.isEmpty()) {  // (dark text: the box is light)
        int y = bodyY + 10;
        for (TooltipLine line : itemTooltipLines(result, services_.language, false)) {
            if (y > bodyY + 58) break;
            while (!line.text.empty() && g.textWidth(line.text) > rightW_ - 8) line.text.pop_back();
            g.text(line.text, static_cast<float>(rightX + 4), static_cast<float>(y), kDark, false);
            y += 10;
        }
    }
    Inventory& inventory = services_.session->inventory();
    for (int i = 0; i < 9; ++i) {
        const Rect r = gridCell(i);
        slot(g, r.x, r.y, r.width);
        if (const int s = placed_[static_cast<std::size_t>(i)]; s >= 0) drawItemStack(g, icons, inventory.item(s).copyWithCount(1), r.x + 1, r.y + 1);
    }
    const Rect out = resultCell();
    const int ay = out.y + 13;
    g.fill(leftX + pad_ + 60, ay - 1, leftX + pad_ + 70, ay + 2, menuColors.mark);
    for (int i = 0; i < 4; ++i) g.fill(leftX + pad_ + 70 + i, ay - 3 + i, leftX + pad_ + 71 + i, ay + 4 - i, menuColors.mark);
    slot(g, out.x, out.y, out.width);
    if (!result.isEmpty()) drawItemStack(g, icons, result, out.x + 5, out.y + 5);
    const std::string inv = text("container.inventory");
    g.text(inv, static_cast<float>(rightX + rightW_ / 2 - g.textWidth(inv) / 2), static_cast<float>(lowY + 4), kDark, false);
    drawInventory(g, icons);
}

void CraftingScreen::renderSecond(GuiGraphics& g, int mouseX, int mouseY) {
    ItemIcons& icons = services_.session->itemIcons();
    const auto& modes = typeModes()[static_cast<std::size_t>(type_)];
    const auto itemNamed = [&](const char* name) { return ItemStack(itemRegistry().find(name).value_or(Item::Air), 1); };
    consoleGround(g, width_, height_);
    if (grid_ == 3) {
        for (int t = 0; t < kTypes; ++t) {
            const Rect r = secondType(t);
            consoleCell(g, r, t == type_ ? 1 : 0);
            drawItemStack(g, icons, itemNamed(kTypeIcons[static_cast<std::size_t>(t)]), r.x + 1, r.y);
        }
    } else {
        g.text(text("container.crafting"), 5.0f, 5.0f, kDark, false);
    }
    const std::string title = type_ == 0 ? kNames[static_cast<std::size_t>(category_)] : modes[static_cast<std::size_t>(category_)].title;
    g.text(title, static_cast<float>(width_ / 2 - g.textWidth(title) / 2), 20.0f, kDark, false);

    // The list, and under it what the Craft button makes.
    const auto item = [&](const Rect& r, const ItemStack& stack, bool faded) {
        drawItemStack(g, icons, stack, r.x + 1, r.y + 1);
        if (faded) g.fill(r.x + 1, r.y + 1, r.x + r.width, r.y + r.height, withAlphaOf(0x90000000u, menuColors.panel));
    };
    const auto square = [&](const Rect& r) { slot(g, r.x, r.y, r.width + 1); };
    ItemStack result;
    bool ok = false;
    if (type_ == 0) {
        const auto& list = all_[static_cast<std::size_t>(category_)];
        if (const int at = groupAt(mouseX, mouseY); at >= 0) chosen_ = at;
        const Group* group = picked();
        for (int i = 0; i < strip_; ++i) square(secondCell(i));
        for (int i = 0; i < strip_ && scroll_ + i < static_cast<int>(list.size()); ++i) {
            const Group& each = list[static_cast<std::size_t>(scroll_ + i)];
            item(secondCell(i), each.variants[static_cast<std::size_t>(each.shown)].result, !each.craftable);
        }
        if (const int at = chosen_ - scroll_; group != nullptr && at >= 0 && at < strip_) chosen(g, secondCell(at).x, secondCell(at).y, 18, 18);
        if (group != nullptr) {
            const Option& option = group->variants[static_cast<std::size_t>(group->shown)];
            result = option.result, ok = craftable(option);
            if (group->variants.size() > 1) {
                const bool back = group->shown > 0, next = group->shown + 1 < static_cast<int>(group->variants.size());
                consoleCell(g, kSecondBack, back ? 1 : 0), consoleCell(g, kSecondNext, next ? 1 : 0);
                g.text("<", static_cast<float>(kSecondBack.x + 9), static_cast<float>(kSecondBack.y + 5), kDark, false);
                g.text(">", static_cast<float>(kSecondNext.x + 9), static_cast<float>(kSecondNext.y + 5), kDark, false);
            }
        }
        const bool filtering = services_.session->filteringCraftable();
        g.blitSprite(std::string("recipe_book/") + (filtering ? "filter_enabled" : "filter_disabled") + (kSecondFilter.contains(mouseX, mouseY) ? "_highlighted" : ""), kSecondFilter.x, kSecondFilter.y, 26, 16);
    } else {
        Inventory& inventory = services_.session->inventory();
        const std::vector<int> slots = offered();
        scroll_ = std::min(scroll_, mostScroll());
        for (int i = 0; i < 9; ++i) {
            square(gridCell(i));
            if (const int s = placed_[static_cast<std::size_t>(i)]; s >= 0) item(gridCell(i), inventory.item(s).copyWithCount(1), false);
        }
        g.fill(59, 54, 65, 57, menuColors.faint);  // (an arrow from what there is to the grid)
        for (int i = 0; i < 4; ++i) g.fill(58 - i, 52 + i, 59 - i, 59 - i, menuColors.faint);
        for (int i = 0; i < 4 * kSecondRows; ++i) square(secondCell(i / 4 * kSecondCols + 4 + i % 4));
        for (int i = 0; i < 4 * kSecondRows && scroll_ + i < static_cast<int>(slots.size()); ++i) {
            const int s = slots[static_cast<std::size_t>(scroll_ + i)];
            item(invCell(s), inventory.item(s), usedOf(s) >= inventory.item(s).count);
        }
        result = placedResult(), ok = !result.isEmpty();
    }
    const int rows = mostScroll() / rowOf() + kSecondRows, thumb = std::max(14, kSecondBar.height * kSecondRows / rows);
    const int thumbY = mostScroll() == 0 ? 0 : (kSecondBar.height - thumb) * scroll_ / mostScroll();
    consoleWideBar(g, kSecondBar.x, kSecondBar.y, kSecondBar.width, kSecondBar.height, kSecondBar.y + thumbY, thumb);
    consoleCell(g, kSecondCraft, ok ? 2 : 0);
    if (!result.isEmpty()) drawItemStack(g, icons, result, kSecondCraft.x + 4, kSecondCraft.y + 1);
    g.text("Craft", static_cast<float>(kSecondCraft.x + kSecondCraft.width / 2 - g.textWidth("Craft") / 2), static_cast<float>(kSecondCraft.y + 5), ok ? 0xFFFFFFFFu : 0xFFC0C0C0u, true);
    if (type_ == 0) return drawSecondTabs(g, icons, category_);
    for (int c = 0; c < tabCount(); ++c) {
        const Rect r = secondTab(c);
        consoleCell(g, r, c == category_ ? 1 : 0);
        drawItemStack(g, icons, itemNamed(modes[static_cast<std::size_t>(c)].icon), r.x + 2, r.y + 1);
    }
}

// On the first screen: the chosen recipe on its grid (red with "!" where the inventory lacks something), what it makes, and how many there are.
void CraftingScreen::renderAbove(GuiGraphics& g, int width, int, const FrameTime&) {
    if (!filling() || services_.session == nullptr) return;
    ItemIcons& icons = services_.session->itemIcons();
    Inventory& inventory = services_.session->inventory();
    std::vector<Cell> cells;
    ItemStack result;
    int across = grid_;
    if (const Group* group = picked(); group != nullptr) {
        const Option& option = group->variants[static_cast<std::size_t>(group->shown)];
        cells = plan(option), result = option.result;
    } else if (type_ != 0) {
        across = 3;
        for (const int s : placed_) cells.push_back(s < 0 ? Cell{} : Cell{true, s, inventory.item(s).copyWithCount(1)});
        result = placedResult();
    } else {
        return;
    }
    const std::string name = result.isEmpty() ? typeModes()[static_cast<std::size_t>(type_)][static_cast<std::size_t>(category_)].title : itemDisplayName(result, services_.language);
    const bool big = 2 * g.textWidth(name) <= width - 40;
    const int w = std::max(232, (big ? 2 : 1) * g.textWidth(name) + 24), x = (width - w) / 2, y = 24;
    consolePanel(g, x, y, w, 150);
    if (big) bigText(g, name, width / 2 - g.textWidth(name), y + 17, kDark, false);
    else g.text(name, static_cast<float>(width / 2 - g.textWidth(name) / 2), static_cast<float>(y + 13), kDark, false);
    g.pushPose();
    g.pose().translate(static_cast<float>(width / 2 - 104), static_cast<float>(y + 32)).scale(2.0f);
    bool ok = !result.isEmpty();
    const int off = across == 3 ? 0 : 9;
    for (int i = 0; i < across * across; ++i) {
        const Cell& c = cells[static_cast<std::size_t>(i)];
        const int cx = off + i % across * 18, cy = off + i / across * 18;
        const bool lacking = c.used && c.slot < 0;
        slot(g, cx, cy, 18, lacking ? 0xFFE07070u : menuColors.slot);
        if (c.used) drawItemStack(g, icons, c.shown, cx + 1, cy + 1);
        if (lacking) missing(g, cx, cy);
        ok = ok && !lacking;
    }
    g.fill(60, 25, 68, 29, menuColors.faint);
    for (int i = 0; i < 5; ++i) g.fill(68 + i, 22 + i, 69 + i, 32 - i, menuColors.faint);
    slot(g, 78, 14, 26, ok || result.isEmpty() ? menuColors.slot : 0xFFE07070u);
    if (!result.isEmpty()) drawItemStack(g, icons, result, 83, 19);
    g.popPose();
    if (result.isEmpty()) return;
    int have = 0;
    for (int i = 0; i < kMainSlots; ++i) {
        if (inventory.item(i).item == result.item) have += inventory.item(i).count;
    }
    const std::string count = "You have " + std::to_string(have);
    g.text(count, static_cast<float>(width / 2 + 78 - g.textWidth(count) / 2), static_cast<float>(y + 120), kDark, false);
}

void CraftingScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    refresh();
    if (filling()) {
        if (services_.session != nullptr) renderSecond(g, mouseX, mouseY);
        return Screen::render(g, mouseX, mouseY, time);
    }
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    if (services_.session == nullptr) return;
    ItemIcons& icons = services_.session->itemIcons();
    const ItemRegistry& items = itemRegistry();
    const auto& modes = typeModes()[static_cast<std::size_t>(type_)];
    const auto itemNamed = [&](const char* name) { return ItemStack(items.find(name).value_or(Item::Air), 1); };
    const int bodyY = panel_.y + kTabH - 2;
    consolePanel(g, panel_.x, bodyY, panel_.width, kBodyH + 2);
    for (int c = 0; c < tabCount(); ++c) {
        const Rect r = tab(c);
        const bool open = c == category_;
        consoleTab(g, r, body(), open);
        drawMenuPicture(g, icons, type_ == 0 ? kPictures[static_cast<std::size_t>(c)] : "", itemNamed(type_ == 0 ? kIcons[static_cast<std::size_t>(c)] : modes[static_cast<std::size_t>(c)].icon), r.x + r.width / 2 - 8,
                        r.y + (open ? 4 : 5));
    }
    for (int t = 0; grid_ == 3 && t < kTypes; ++t) {  // the type tabs at the left side (a crafting table's)
        const Rect r = sideTab(t);
        consoleTab(g, r, body(), t == type_, TabSide::Left);
        drawItemStack(g, icons, itemNamed(kTypeIcons[static_cast<std::size_t>(t)]), r.x + (t == type_ ? 5 : 7), r.y + 6);
    }
    if (type_ != 0) {
        renderType(g, icons);
        Screen::render(g, mouseX, mouseY, time);
        return;
    }
    const std::string title = kNames[static_cast<std::size_t>(category_)];
    g.text(title, static_cast<float>(panel_.x + panel_.width / 2 - g.textWidth(title) / 2), static_cast<float>(bodyY + 8), kDark, false);
    if (services_.session != nullptr) {  // the book's filter button: the sprite says which it is, lit under the pointer
        const Rect fb = filterButton();
        const bool hover = mouseX >= fb.x && mouseY >= fb.y && mouseX < fb.x + fb.width && mouseY < fb.y + fb.height;
        const bool filtering = services_.session->filteringCraftable();
        g.blitSprite(std::string("recipe_book/") + (filtering ? "filter_enabled" : "filter_disabled") + (hover ? "_highlighted" : ""), fb.x, fb.y, fb.width, fb.height);
        if (hover) g.setTooltip(text(filtering ? "gui.recipebook.toggleRecipes.craftable" : "gui.recipebook.toggleRecipes.all"), mouseX, mouseY, fb.x, fb.y, fb.width, fb.height);
    }

    // The strip: a cell a group; what cannot be made is faded.
    auto& list = all_[static_cast<std::size_t>(category_)];
    const int pointed = groupAt(mouseX, mouseY);
    const auto cell = [&](const Option& option, int x, int y, bool canMake) {
        slot(g, x, y, kCell);
        drawItemStack(g, icons, option.result, x + (kCell - 16) / 2, y + (kCell - 16) / 2);
        if (!canMake) g.fill(x + 1, y + 1, x + kCell - 1, y + kCell - 1, withAlphaOf(0x90000000u, menuColors.panel));
    };
    for (int i = 0; i < strip_; ++i) {
        const Rect r = stripCell(i);
        const int index = scroll_ + i;
        if (index >= static_cast<int>(list.size())) {
            slot(g, r.x, r.y, kCell);
            continue;
        }
        const Group& group = list[static_cast<std::size_t>(index)];
        cell(group.variants[static_cast<std::size_t>(group.shown)], r.x, r.y, group.craftable);
    }
    if (scroll_ > 0) g.text("<", static_cast<float>(panel_.x + 3), static_cast<float>(stripCell(0).y + 7), kDark, false);
    if (scroll_ + strip_ < static_cast<int>(list.size())) g.text(">", static_cast<float>(panel_.x + panel_.width - 8), static_cast<float>(stripCell(0).y + 7), kDark, false);

    // Under the strip: left, the chosen recipe on its grid (red with "!" where the inventory lacks it) and what it makes.
    const int lowY = bodyY + 72, lowH = kBodyH - 76;
    const int leftX = panel_.x + 6, rightX = leftX + leftW_ + 4;
    box(g, leftX, lowY, leftW_, lowH);
    box(g, rightX, lowY, rightW_, lowH);
    if (pointed >= 0) {
        const Group& group = list[static_cast<std::size_t>(pointed)];
        const Option& option = group.variants[static_cast<std::size_t>(group.shown)];
        g.textIn(itemDisplayName(option.result, services_.language), static_cast<float>(leftX + 4), static_cast<float>(lowY + 4), leftW_ - 8, kDark, /*pointed=*/true, false, /*centred=*/true);
        const std::vector<Cell> cells = plan(option);
        const int cellSize = grid_ == 3 ? 18 : 22, gx = leftX + pad_, gy = lowY + 15 + (grid_ == 3 ? 1 : 6);
        bool ok = true;
        for (int i = 0; i < grid_ * grid_; ++i) {
            const Cell& c = cells[static_cast<std::size_t>(i)];
            const int x = gx + (i % grid_) * cellSize, y = gy + (i / grid_) * cellSize;
            const bool lacking = c.used && c.slot < 0;
            slot(g, x, y, cellSize, lacking ? 0xFFE07070u : menuColors.slot);
            if (c.used) drawItemStack(g, icons, c.shown, x + (cellSize - 16) / 2, y + (cellSize - 16) / 2);
            if (lacking) missing(g, x, y);
            ok = ok && !lacking;
        }
        const int ay = gy + grid_ * cellSize / 2;  // (a grey arrow, then the result)
        g.fill(leftX + pad_ + 60, ay - 1, leftX + pad_ + 70, ay + 2, menuColors.mark);
        for (int i = 0; i < 4; ++i) g.fill(leftX + pad_ + 70 + i, ay - 3 + i, leftX + pad_ + 71 + i, ay + 4 - i, menuColors.mark);
        const int rx = leftX + pad_ + 82, ry = ay - 13;
        slot(g, rx, ry, 26, ok ? menuColors.slot : 0xFFE07070u);
        drawItemStack(g, icons, option.result, rx + 5, ry + 5);
        if (!ok) missing(g, rx, ry);
    }
    // Right: the inventory, small (LCE shows it to see what is there).
    const std::string inv = text("container.inventory");
    g.text(inv, static_cast<float>(rightX + rightW_ / 2 - g.textWidth(inv) / 2), static_cast<float>(lowY + 4), kDark, false);
    drawInventory(g, icons);

    // Last, over the rest: the chosen cell's green frame, and when its group has more, the variants above and below it.
    if (pointed >= 0) {
        const Rect r = stripCell(pointed - scroll_);
        const Group& group = list[static_cast<std::size_t>(pointed)];
        if (group.variants.size() > 1) {
            const int above = group.shown > 0 ? 1 : 0, below = group.shown + 1 < static_cast<int>(group.variants.size()) ? 1 : 0;
            const int top = r.y - above * kCell - 9, bottom = r.y + kCell + below * kCell + 9;
            consolePanel(g, r.x - 4, top, kCell + 8, bottom - top);
            g.text("^", static_cast<float>(r.x + 8), static_cast<float>(top + 2), above != 0 ? kDark : 0xFFA0A0A0u, false);
            g.text("v", static_cast<float>(r.x + 8), static_cast<float>(bottom - 9), below != 0 ? kDark : 0xFFA0A0A0u, false);
            for (int d = -above; d <= below; ++d) {
                const Option& v = group.variants[static_cast<std::size_t>(group.shown + d)];
                cell(v, r.x, r.y + d * kCell, craftable(v));
            }
        }
        chosen(g, r.x, r.y, kCell, kCell);
    }
    Screen::render(g, mouseX, mouseY, time);
}

}  // namespace falcon
