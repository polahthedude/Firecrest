#pragma once

#include "falcon/game/container_screen.hpp"
#include "falcon/game/remote_menu.hpp"
#include "falcon/ui/widgets.hpp"

#include <string>

namespace falcon {

// The window of a container that a server opened (a chest, a furnace, a crafting table ...): the game's own picture for it, the slots where the game puts them, the title the server
// gave, and the player's inventory under it. Clicks are played out by the menu and told to the server (see RemoteMenu).
class RemoteContainerScreen final : public ContainerScreen {
public:
    RemoteContainerScreen(ScreenNavigator& navigator, ScreenServices& services, RemoteMenu& menu, std::string title);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool mouseScrolled(double x, double y, double dy) override;
    void mouseDragged(double x, double y) override;
    void mouseReleased(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    // The names of enchantments by their number in the server's registry (for the clue of an enchanting table): set by the session.
    std::function<std::string(int enchantment, int level)> enchantmentName;

protected:
    [[nodiscard]] std::string morePrompts() const override {
        const SlotView* h = hovered();
        return menu_.kind() == RemoteMenuKind::Crafter && menu_.carried().isEmpty() && h != nullptr && h->slot->index < 9 && !h->slot->hasItem() ? "|A Lock" : "";
    }
    // (the trades and the beacon are too wide: they stay at one pixel a unit)
    [[nodiscard]] bool fillsSecond() const override;
    [[nodiscard]] std::string titleAbove() const override { return title_; }
    void settle(std::vector<SlotView>& views) const override;
    // A large chest there: three of its rows at a time beside a scroll bar at the screen's edge.
    [[nodiscard]] bool scrollsChest() const { return filling() && menu_.kind() == RemoteMenuKind::Chest && menu_.rows() > 3; }
    void scrollChestTo(double y);
    int chestRow_ = 0;
    bool chestScrolling_ = false;
    [[nodiscard]] Rect enchantRow(int button) const;  // an offer's button on the screen
    [[nodiscard]] Rect cutCell(int shown) const;      // the `shown`-th recipe or pattern in view
    [[nodiscard]] int cutBarHeight() const { return filling() ? 50 : 58; }
    void init() override;
    ContainerMenu& menu() override { return menu_; }
    std::vector<SlotView> slotViews() override;
    [[nodiscard]] std::vector<TooltipLine> tooltipLines(const SlotView& view) override;
    void slotClicked(const SlotView* view, int slotId, int button, ClickType type) override;
    void drawBackground(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void drawLabels(GuiGraphics& graphics, int mouseX, int mouseY) override;
    void addNavTargets(std::vector<NavTarget>& out) override;

private:
    std::int64_t galacticSeed_ = 0;  // (the enchanting table's words: Random state while the rows are drawn)
    [[nodiscard]] int enchantButtonAt(double x, double y) const;  // the button of an enchanting table under the point (0-2), or -1
    [[nodiscard]] bool canEnchant(int button) const;
    [[nodiscard]] int tradeRowAt(double x, double y) const;  // the offer in the list under the point (its number), or -1
    // LCE's villager screen (25 Merchant screen): the offers in a row of ten over the price and the inventory, side by side.
    [[nodiscard]] bool lceTrades() const { return consoleStyle && menu_.kind() == RemoteMenuKind::Merchant; }
    // The same row for what a stonecutter cuts and a loom weaves (LCE's have it too): ten cells of 24 from (13, 20), an arrow at an end with more.
    [[nodiscard]] bool lceStrip() const { return consoleStyle && (menu_.kind() == RemoteMenuKind::Merchant || (!filling() && (menu_.kind() == RemoteMenuKind::Stonecutter || menu_.kind() == RemoteMenuKind::Loom))); }
    [[nodiscard]] int stripSize() const { return menu_.kind() == RemoteMenuKind::Merchant ? static_cast<int>(menu_.offers.size()) : listSize(); }
    [[nodiscard]] Rect stripCell(int shown) const { return {leftPos_ + 13 + shown * 26, topPos_ + 20, 24, 24}; }
    [[nodiscard]] int stripAt(double x, double y) const;  // the cell's number in the whole list, or -1
    void drawStripPanel(GuiGraphics& graphics);           // the panel, the two boxes, the slots, the arrow between price and result
    void drawStripCell(GuiGraphics& graphics, int index, bool chosen, bool red, int mouseX, int mouseY);
    // A furnace's own part stands a little to the right in the console look, for its labels.
    [[nodiscard]] int cookX() const {
        const RemoteMenuKind k = menu_.kind();
        return consoleStyle && (k == RemoteMenuKind::Furnace || k == RemoteMenuKind::BlastFurnace || k == RemoteMenuKind::Smoker) ? 14 : 0;
    }
    int chestPitch_ = 0;  // the console look's chest too tall for the screen (a double one): its rows this far apart, with no labels; else 0
    [[nodiscard]] int tradesShown() const { return lceTrades() ? 10 : 7; }
    void selectTrade(int index);
    void drawTrades(GuiGraphics& graphics, int mouseX, int mouseY);
    // BeaconScreen: the power buttons (22 x 22), the confirm button, what the player has chosen (an effect's number + 1, 0 none; taken from the
    // menu's data when that changes).
    struct BeaconButton {
        int x, y, code, tier;
        bool primary, upgrade;
    };
    [[nodiscard]] std::vector<BeaconButton> beaconButtons() const;
    [[nodiscard]] bool beaconActive(const BeaconButton& b) const;
    [[nodiscard]] bool beaconCanConfirm() const;
    [[nodiscard]] int beaconConfirmX() const { return leftPos_ + (consoleStyle ? 196 : 164); }
    [[nodiscard]] int beaconConfirmY() const { return topPos_ + (consoleStyle ? 104 : 107); }
    void drawBeacon(GuiGraphics& graphics, int mouseX, int mouseY);
    int beaconPrimary_ = 0, beaconSecondary_ = 0, beaconSeen_[2] = {-1, -1};
    // A stonecutter (StonecutterScreen): the recipe under the point (its number in the list), or -1; the list drawn as buttons.
    [[nodiscard]] int cutAt(double x, double y) const;
    [[nodiscard]] int listSize() const { return static_cast<int>(menu_.kind() == RemoteMenuKind::Loom ? menu_.loomPatterns().size() : menu_.cuts().size()); }
    [[nodiscard]] int listRows() const { return menu_.kind() == RemoteMenuKind::Loom ? 4 : 3; }  // (rows of four in view)
    [[nodiscard]] int cutOffscreenRows() const { return (listSize() + 3) / 4 - listRows(); }
    // A loom (LoomScreen): the pattern button under the point, or -1; the buttons, the scroller, the result's banner.
    [[nodiscard]] int patternAt(double x, double y) const;
    void drawLoom(GuiGraphics& graphics, int mouseX, int mouseY);
    void scrollCutsTo(float offs);
    void drawCuts(GuiGraphics& graphics, int mouseX, int mouseY);
    struct SmithingIcons {
        const std::vector<const char*>* list = nullptr;
        int from = 0;  // the change it began with
    };
    [[nodiscard]] std::string_view smithingTemplate() const;  // "netherite_upgrade", "armor_trim", or nothing
    void drawSmithing(GuiGraphics& graphics);
    void drawEnchantBook(GuiGraphics& graphics);
    std::array<SmithingIcons, 3> smithingIcons_;
    double smithingSince_ = -1.0;
    RemoteMenu& menu_;
    std::string title_;
    EditBox* rename_ = nullptr;  // the anvil's name box
    int renamedFor_ = -2;        // the item whose name the box shows
    bool settingName_ = false;
    int scrollOff_ = 0;        // a villager's list: the first offer in view
    int selectedTrade_ = -1;
    [[nodiscard]] int cutBarTop() const;
    void drawConsoleCutBar(GuiGraphics& graphics, bool scrolls);
    void drawCutGround(GuiGraphics& g);
    float cutScroll_ = 0.0f;  // a stonecutter's scroller (0 to 1), the first recipe shown, the scroller held
    int cutStart_ = 0;
    bool cutScrolling_ = false;
    const void* cutsFor_ = nullptr;  // the list the scroll is for (a new list goes back to the top)
};

}  // namespace falcon
