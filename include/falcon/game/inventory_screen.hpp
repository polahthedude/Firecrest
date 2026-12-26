#pragma once

#include "falcon/game/container_screen.hpp"
#include "falcon/game/creative_inventory.hpp"

#include <memory>

namespace falcon {

// The "E" screen of survival (InventoryScreen): 176 x 166 from textures/gui/container/inventory.png: the four armor slots, the
// player's picture (a PLACEHOLDER silhouette here: a later stage draws the player), the offhand slot, the 2 x 2 crafting grid with
// its result, the 27 inventory slots and the hotbar, and the "Crafting" label. Clicks go through the menu rules.
class InventoryScreen final : public ContainerScreen {
public:
    InventoryScreen(ScreenNavigator& navigator, ScreenServices& services);
    bool mouseClicked(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;

protected:
    [[nodiscard]] std::string titleAbove() const override { return text("container.inventory"); }
    [[nodiscard]] std::string morePrompts() const override { return filling() ? "|- Category" : ""; }
    void settle(std::vector<SlotView>& views) const override;
    bool drawAbove(GuiGraphics& graphics, int width, int top, int bottom) override;
    void addNavTargets(std::vector<NavTarget>& out) override;
    ContainerMenu& menu() override;
    std::vector<SlotView> slotViews() override;
    void drawBackground(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void drawLabels(GuiGraphics& graphics, int mouseX, int mouseY) override;

private:
    void openCrafting(int category);  // (on a second screen the two are one: the categories' tabs at the foot, the inventory's last)
};

// The "E" screen of creative (CreativeModeInventoryScreen): 195 x 136, a tab bar above and below with the icons of the tabs, a grid
// of 9 x 5 items that scrolls (wheel or the scroller), a search tab with a text box, the survival inventory tab (armor, the 27 slots,
// the hotbar and the destroy slot), and the hotbar row under the grid. Click an item to take one, shift for a full stack; click
// an item with the cursor holding one to put it away. The console look has LCE's eight categories and rows of ten (216 x 136).
class CreativeScreen final : public ContainerScreen {
public:
    CreativeScreen(ScreenNavigator& navigator, ScreenServices& services);

    bool mouseClicked(double x, double y, int button) override;
    void mouseReleased(double x, double y, int button) override;
    void mouseDragged(double x, double y) override;
    bool mouseScrolled(double x, double y, double dy) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    void onClose() override;

    [[nodiscard]] CreativeInventory& logic() { return *logic_; }

protected:
    [[nodiscard]] std::string morePrompts() const override { return "|- Category"; }
    [[nodiscard]] std::string titleAbove() const override { return tabName(logic_->tab()); }
    void settle(std::vector<SlotView>& views) const override;
    void init() override;
    ContainerMenu& menu() override;
    std::vector<SlotView> slotViews() override;
    void drawBackground(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void drawLabels(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void slotClicked(const SlotView* view, int slotId, int button, ClickType type) override;
    [[nodiscard]] bool hasClickedOutside(double x, double y) const override;
    [[nodiscard]] std::vector<TooltipLine> tooltipLines(const SlotView& view) override;

private:
    [[nodiscard]] Rect tabCell(const CreativeTab& tab) const;  // (filling a second screen: two rows of tabs at its foot)
    [[nodiscard]] Rect searchBox() const;
    [[nodiscard]] int tabHeight() const;  // (how far a tab stands out: less where the screen is low)
    [[nodiscard]] int tabX(const CreativeTab& tab) const;
    [[nodiscard]] int tabY(const CreativeTab& tab) const;
    [[nodiscard]] bool shown(const CreativeTab& tab) const;  // (the operator tab only with its option on)
    [[nodiscard]] bool tabHit(const CreativeTab& tab, double x, double y) const;
    void drawTab(GuiGraphics& graphics, const CreativeTab& tab, int mouseX, int mouseY);
    [[nodiscard]] bool insideScrollbar(double x, double y) const;
    void scrollTo(double mouseY);
    [[nodiscard]] int scrollbarX() const;
    void openSearchKeyboard();  // (the console look: A on the search's tab or its box)
    [[nodiscard]] std::string tabName(const CreativeTab& tab) const;

    std::shared_ptr<const CreativeTabs> tabs_;
    std::unique_ptr<CreativeInventory> logic_;
    bool scrolling_ = false;
    bool ignoreChar_ = false;
};

}  // namespace falcon
