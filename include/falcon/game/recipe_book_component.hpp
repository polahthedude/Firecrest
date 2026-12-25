#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/rect.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/world/recipe_book.hpp"

#include <functional>
#include <map>
#include <string>
#include <vector>

namespace falcon {

class GuiGraphics;
class ScreenNavigator;

// The recipe book of the inventory, the crafting table and the three furnaces (RecipeBookComponent, AbstractRecipeBookScreen): the green
// button on the window, and when it is open the 147 x 166 book at its left (the window moves right; a GUI narrower than 379 has the book over
// it instead): the tabs at the book's left, the search box, the "show craftable only" filter, the pages of 20 recipe buttons with their arrows,
// the alternatives of a button (right click), and a click places the recipe in the grid from the inventory (shift: as many as can be made).
// What the player lacks is shown in the grid as a ghost (and a furnace's fuel when its slot is empty). Open and filter are kept per book.
// On a server the recipes are those it unlocked, and it places them itself (ServerboundPlaceRecipePacket).
// ponytail: no search tree (an item's
// name holds the words), no "new recipe" bounce of the buttons and tabs, no italic hint.
class RecipeBookComponent {
public:
    struct Setup {
        RecipeBookType type = RecipeBookType::Crafting;
        std::vector<Slot*> grid;  // the input slots, row by row
        int gridWidth = 1, gridHeight = 1;
        Slot* result = nullptr;
        Slot* fuel = nullptr;           // a furnace's
        int container = 0;              // the window's number (a server's)
        int buttonX = 0, buttonY = 0;  // the green button from the window's left and the GUI's middle
    };
    RecipeBookComponent(ScreenServices& services, ScreenNavigator& navigator, Setup setup);

    [[nodiscard]] bool open() const;
    [[nodiscard]] bool covers() const { return open() && narrow_; }  // the book over the window (a narrow GUI): the window is not shown
    // The window's left with the book as it is (updateScreenPosition), then where the book and button go.
    [[nodiscard]] int windowLeft(int width, int imageWidth) const;
    void place(int width, int height, int leftPos, int topPos);
    std::function<void()> onToggle;  // the window must be laid out again

    void render(GuiGraphics& g, int mouseX, int mouseY, double millis);  // the button, and the open book over the window
    void renderGhost(GuiGraphics& g, int mouseX, int mouseY);            // the ghost recipe in the slots (after the slots are drawn)
    bool mouseClicked(double x, double y, int button);
    bool keyPressed(int key, int mods);
    bool charTyped(unsigned int codePoint);
    void repeatLast();  // the recipe placed last, once more
    [[nodiscard]] bool inside(double x, double y) const;  // the book or its tabs (a click there is not outside the window)
    void slotClicked(const Slot* slot);                    // a click on a slot: one of the grid's drops the ghost
    void addNavTargets(std::vector<NavTarget>& out) const;

private:
    struct Button {
        int collection;
        std::vector<int> recipes;  // shown (fit the grid; with the filter on, can be made)
        bool craftable;
    };
    void refresh();  // the collections known, what can be made, the tab's buttons
    void rebuildView();
    void toggle();
    void setTab(int tab);
    void tryPlace(int collection, int recipe);
    std::pair<int, int> last_{-1, -1};  // the recipe placed last (the Repeat key)
    [[nodiscard]] Rect tabRect(int visibleIndex) const;
    [[nodiscard]] Rect buttonRect(int i) const;
    [[nodiscard]] int shownRecipe(const Button& b) const;
    [[nodiscard]] std::vector<int> visibleTabs() const;
    [[nodiscard]] bool fits(const BookRecipe& r) const;
    [[nodiscard]] ItemCounts stock() const;
    void drawOverlay(GuiGraphics& g, int mouseX, int mouseY);
    [[nodiscard]] Rect overlayEntry(int i) const;

    ScreenServices& services_;
    ScreenNavigator& navigator_;
    Setup setup_;
    std::vector<RecipeCollection> collections_;
    std::vector<std::vector<bool>> craftable_;  // per collection, per recipe
    std::vector<std::vector<bool>> fits_;       // the recipe fits the grid
    bool ignoreChar_ = false;
    ItemCounts stock_;                           // what craftable_ was worked out from
    std::vector<Button> view_;                   // the tab's buttons (all pages)
    int tab_ = 0, page_ = 0;
    std::string search_;
    bool searchFocused_ = false;
    bool narrow_ = false;
    int xo_ = 0, yo_ = 0;  // the book's corner
    Rect toggle_;
    int leftPos_ = 0, topPos_ = 0;
    double millis_ = 0.0;
    std::map<std::string, double> bounce_;  // recipes shown for the first time, and when
    // The alternatives of a button (OverlayRecipeComponent), -1 when closed.
    int overlayCollection_ = -1, overlayX_ = 0, overlayY_ = 0;
    std::vector<int> overlayRecipes_;
    // The ghost recipe (GhostSlots): a slot and what it cycles through.
    struct Ghost {
        const Slot* slot;
        std::vector<ItemStack> items;
        bool result;
    };
    std::vector<Ghost> ghost_;
    void showGhost(const BookRecipe& recipe);
    std::size_t shownKnown_ = 0;  // how many recipes the server had unlocked at the last refresh
};

}  // namespace falcon
