#pragma once

#include "falcon/world/recipes.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/world/item_stack.hpp"

#include <algorithm>
#include <array>
#include <functional>
#include <string>
#include <vector>

namespace falcon {

class ItemIcons;

// The console look's crafting (LCE's): seven category tabs (Tab, the Wii's -, goes to the next), a strip of the category's recipes with
// the ones of a group (the planks, the beds) stacked on one cell (Up and Down go through them), the chosen recipe on its grid with what
// is missing in red, and the inventory. A makes one, straight from the inventory. A crafting table gives the 3x3 recipes, 2 (C) the 2x2.
// With a crafting table, Legacy4J's crafting types stand at the left side: Banner, Firework and Dye, each a page with its own tabs on
// top whose 3x3 grid is filled from the inventory (A on an item puts one in, A on a cell takes it out, A on the result makes it): the
// game's special recipes (stars, rockets, banner copies, dyed armour, pots) have no pattern to show.
// The book is this screen: its "show craftable only" button (the page's top right, Legacy4J's recipe_book/filter) cuts the strip to what can
// be made now, and the choice is saved with the player.
// ponytail: the category comes from the item's creative tab; recipes unlock on holding an ingredient (with the recipe toast, see RecipeToast).
// The PC look's book (the green button on the inventory, crafting table and furnaces; the furnaces' in the console look too) is
// RecipeBookComponent. Left out here: the search box and the recipes-to-highlight marks. The types have no picked-item slot (Legacy4J's
// green frame), the grid is filled by hand.
//
// On a second screen (scaleBelow) it is laid out for fingers, in 160 x 120 units of two pixels: the types and the filter along the top, the
// recipes in three rows of eight beside a scroll bar, the arrows of a group and the Craft button under them, the categories at the foot; the
// chosen recipe is on the first screen. A tap chooses a recipe, a second one on it makes it (A, which is on it already, makes it at once).
// A type page has its grid at the left and only what the tab takes at the right.
class CraftingScreen : public Screen {
public:
    static constexpr int kSecondCols = 8, kSecondRows = 3;
    [[nodiscard]] static constexpr Rect secondCell(int i) { return {4 + i % kSecondCols * 17, 30 + i / kSecondCols * 17, 17, 17}; }
    [[nodiscard]] static constexpr Rect secondTab(int i) { return {i * 20, 102, 20, 18}; }  // (the inventory's after the categories)
    [[nodiscard]] static constexpr Rect secondType(int i) { return {2 + i * 18, 0, 18, 17}; }
    static constexpr Rect kSecondBar{142, 30, 16, 52}, kSecondFilter{132, 0, 26, 16}, kSecondCraft{52, 83, 106, 18}, kSecondBack{4, 83, 22, 18}, kSecondNext{27, 83, 22, 18};

    // `closed`: after the screen has gone (a crafting table's menu is closed there).
    CraftingScreen(ScreenNavigator& navigator, ScreenServices& services, int grid, std::function<void()> closed = nullptr);

    void openAt(int category) { category_ = category; }
    // The row of tabs at the foot of a second screen, `current` of them the one shown (kCategories: the inventory's).
    static void drawSecondTabs(GuiGraphics& graphics, ItemIcons& icons, int current);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool mouseScrolled(double x, double y, double dy) override;
    void mouseDragged(double x, double y) override;
    void mouseReleased(double x, double y, int button) override;
    [[nodiscard]] int scaleBelow() const override { return secondScreen.there() && consoleStyle ? 2 : 1; }
    void renderAbove(GuiGraphics& graphics, int width, int height, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void onClose() override;
    bool focusFirst() override;
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }
    [[nodiscard]] const char* prompts() const override { return "A Craft|B Exit|- Category"; }

    // An element of a list to another place in it (or its end), the ones between moving up.
    template <class T>
    static void moveTo(std::vector<T>& list, std::size_t from, std::size_t to) {
        to = std::min(to, list.size() - 1);
        const auto at = [&](std::size_t i) { return list.begin() + static_cast<std::ptrdiff_t>(i); };
        if (from < to) std::rotate(at(from), at(from + 1), at(to + 1));
        else std::rotate(at(to), at(from), at(from + 1));
    }

    static constexpr int kCategories = 7;
    static constexpr int kTypes = 4;  // crafting, banner, firework, dye

protected:
    void init() override;
    void addNavTargets(std::vector<NavTarget>& out) override;

private:
    struct Option {
        bool shaped = false;
        int recipe = 0;
        ItemStack result;
    };
    struct Group {
        std::vector<Option> variants;
        int shown = 0;
        bool craftable = false;  // any variant
    };
    struct Cell {
        bool used = false;   // the recipe puts something here
        int slot = -1;       // the inventory slot it comes from, -1 when the inventory lacks it
        ItemStack shown;
    };
    void refresh();       // build() again when the inventory or the unlocked recipes are not what it was made from; what is pointed at stays in its place
    [[nodiscard]] std::size_t made() const;  // what it is made from
    void build();         // every recipe that fits the grid, sorted into categories and groups
    void showCategory(int category);
    void openInventory();  // (the last tab on a second screen)
    void craft(Group& group);
    [[nodiscard]] bool mayCraft(const CraftingMatch& match) const;
    [[nodiscard]] std::vector<Cell> plan(const Option& option) const;
    [[nodiscard]] bool craftable(const Option& option) const;
    [[nodiscard]] Rect stripCell(int visibleIndex) const;
    [[nodiscard]] Rect tab(int category) const;
    [[nodiscard]] int tabCount() const;
    [[nodiscard]] Rect sideTab(int type) const;
    [[nodiscard]] Rect invCell(int slot) const;   // the small inventory
    [[nodiscard]] Rect gridCell(int cell) const;  // a type page's grid
    [[nodiscard]] Rect resultCell() const;
    [[nodiscard]] Rect filterButton() const;  // the crafting page's "show craftable only", top right of the body
    [[nodiscard]] bool allowed(const ItemStack& stack) const;  // the chosen type tab takes it
    [[nodiscard]] int usedOf(int slot) const;
    [[nodiscard]] ItemStack placedResult() const;
    void showType(int type);
    void drawInventory(GuiGraphics& g, ItemIcons& icons);
    [[nodiscard]] bool filling() const { return secondScreen.menu && scaleBelow() == 2; }
    void renderSecond(GuiGraphics& g, int mouseX, int mouseY);
    [[nodiscard]] std::vector<int> offered() const;  // the inventory slots a type page's tab takes
    [[nodiscard]] int cells() const { return type_ == 0 ? static_cast<int>(all_[static_cast<std::size_t>(category_)].size()) : static_cast<int>(offered().size()); }
    [[nodiscard]] int rowOf() const { return !filling() ? 1 : type_ == 0 ? kSecondCols : 4; }  // how many the list scrolls by
    [[nodiscard]] int mostScroll() const;
    void scrollBarTo(double y);
    [[nodiscard]] Group* picked();  // the chosen recipe's group on a second screen
    void step(Group& group, int by) { group.shown = std::clamp(group.shown + by, 0, static_cast<int>(group.variants.size()) - 1); }
    int chosen_ = 0;
    std::size_t made_ = 0;
    bool barHeld_ = false;
    void renderType(GuiGraphics& g, ItemIcons& icons);  // a type page's body
    void craftPlaced();
    void give(const std::vector<int>& slots, const ItemStack& result, const std::vector<ItemStack>& remainders);
    [[nodiscard]] int groupAt(double x, double y) const;  // index into groups_, or -1
    [[nodiscard]] int pointerGroup() const;

    ScreenServices& services_;
    int grid_;
    std::function<void()> closed_;
    std::array<std::vector<Group>, kCategories> all_;
    int category_ = 0;  // the top tab (a type page: its own tabs)
    int type_ = 0;
    std::array<int, 9> placed_{-1, -1, -1, -1, -1, -1, -1, -1, -1};  // a type page's grid: the inventory slot in each cell
    int scroll_ = 0;  // the first group in the strip
    [[nodiscard]] Rect body() const;  // the panel without its tabs
    Rect panel_;
    int strip_ = 12;                       // cells of the strip on screen
    int leftW_ = 0, rightW_ = 0, pad_ = 0, small_ = 14;  // the two boxes under it, the grid's margin, the small slots' size
};

}  // namespace falcon
