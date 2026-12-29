#pragma once

#include "falcon/game/recipe_book_component.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/world/menu.hpp"

#include <memory>
#include <string>
#include <vector>

namespace falcon {

class GameSession;

// What every screen with slots has in common (the game's AbstractContainerScreen): a window of imageWidth x imageHeight in the
// middle of the GUI, the slots drawn with their stacks, the hovered slot highlighted, the stack on the cursor drawn under the
// mouse, the item's tooltip, and the mouse and key rules: a click, a shift-click, a double click, a drag over slots, a number
// key over a slot, Q over a slot, E to close.
class ContainerScreen : public Screen {
public:
    // Filling a second screen (scaleBelow): the picture's middle 160 is shown; from slot to slot; the inventory's first row.
    static constexpr int kSecondShift = -8, kSecondPitch = 17, kSecondRows = 69;
    // Where the player's `i`-th slot (the hotbar's nine first) is then, on the screen of 160 x 120.
    [[nodiscard]] static constexpr Rect secondSlot(int i) { return {4 + i % 9 * kSecondPitch, i < 9 ? 1 : kSecondRows + (i / 9 - 1) * kSecondPitch, 16, 16}; }

    [[nodiscard]] bool alwaysShowsPointer() const override { return true; }
    ContainerScreen(ScreenNavigator& navigator, ScreenServices& services, int imageWidth, int imageHeight);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    void mouseReleased(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    // A narrow GUI with the book over the window: Escape closes the book only (RecipeBookComponent.keyPressed).
    [[nodiscard]] bool shouldCloseOnEsc() const override { return !(book_ && book_->covers()); }
    // The inventory does not stop the game: the world goes on behind it.
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }
    [[nodiscard]] const char* prompts() const override { return prompt_.c_str(); }
    void onClose() override;
    // On a second screen: the window over all of it at twice the size, as Minecraft: New Nintendo 3DS Edition has it. The hotbar is along the
    // top (where it is while playing), the inventory's rows at the foot, what is the window's own between them, and the name and the lines of
    // what is pointed at are on the first screen.
    [[nodiscard]] int scaleBelow() const override { return secondScreen.there() && consoleStyle && fillsSecond() ? 2 : 1; }
    void renderAbove(GuiGraphics& graphics, int width, int height, const FrameTime& time) override;

    // The slot under the point (GUI coordinates), or null.
    [[nodiscard]] const SlotView* hoveredSlot(double x, double y) const;
    [[nodiscard]] int leftPos() const { return leftPos_; }
    [[nodiscard]] int topPos() const { return topPos_; }
    [[nodiscard]] bool isQuickCrafting() const { return quickCrafting_; }

protected:
    // What the buttons do to what the pointer is on now (render() asks), and what a subclass adds to it.
    [[nodiscard]] std::string promptsNow(int mouseX, int mouseY);
    [[nodiscard]] virtual std::string morePrompts() const { return {}; }
    void init() override;
    void addNavTargets(std::vector<NavTarget>& out) override;  // the slots (the d-pad goes one slot at a time)

    // Whether this window's own part fits between the hotbar and the inventory there: y 17 to 69 of the game's picture.
    [[nodiscard]] virtual bool fillsSecond() const { return true; }
    [[nodiscard]] virtual std::string titleAbove() const { return {}; }
    // Something of the window's own on the first screen, between `top` and `bottom`, in place of the item pointed at.
    virtual bool drawAbove(GuiGraphics&, int /*width*/, int /*top*/, int /*bottom*/) { return false; }
    [[nodiscard]] bool filling() const { return secondScreen.menu && scaleBelow() == 2; }
    // The player's own slots where they are there (window coordinates), whatever the window.
    virtual void settle(std::vector<SlotView>& views) const;
    // Lines about what is pointed at: a tooltip, or on the first screen when the window fills the second.
    void tell(GuiGraphics& graphics, std::vector<TooltipLine> lines, int mouseX, int mouseY);

    // What a subclass provides.
    virtual ContainerMenu& menu() = 0;
    virtual std::vector<SlotView> slotViews() = 0;
    virtual void drawBackground(GuiGraphics& graphics, int mouseX, int mouseY) = 0;
    virtual void drawLabels(GuiGraphics& graphics, int mouseX, int mouseY) { (void)graphics; (void)mouseX; (void)mouseY; }
    // A click on a slot (null: outside any slot, id -999 outside the window): the menu works it out; the creative screen overrides
    // this with its own rules.
    virtual void slotClicked(const SlotView* view, int slotId, int button, ClickType type);
    [[nodiscard]] virtual bool hasClickedOutside(double x, double y) const;
    // The lines of the tooltip of a stack in a slot (the creative screen adds the blue tab names).
    [[nodiscard]] virtual std::vector<TooltipLine> tooltipLines(const SlotView& view);
    // Called after a slot was drawn (the creative screen has nothing to add; kept for symmetry).
    [[nodiscard]] GameSession& session() const { return *services_.session; }

    [[nodiscard]] bool bound(const char* action, int key) const;
    // A number key (or F) over a slot while the cursor is empty: swaps it with that hotbar slot (or the offhand).
    bool checkHotbarKeyPressed(int key);
    [[nodiscard]] const SlotView* hovered() const { return hovered_; }
    [[nodiscard]] double nowMillis() const { return nowMillis_; }

    std::string prompt_ = "B Exit";

    // The window's own geometry.
    int imageWidth_;
    int imageHeight_;
    int leftPos_ = 0;
    int topPos_ = 0;
    ScreenServices& services_;
    std::vector<SlotView> views_;  // rebuilt every frame, before drawBackground
    // The recipe book of a crafting grid or a furnace (AbstractRecipeBookScreen): set by the screen that has one.
    std::unique_ptr<RecipeBookComponent> book_;
    void addRecipeBook(RecipeBookComponent::Setup setup);
    int mouseX_ = 0;
    int mouseY_ = 0;

private:
    // The slots as they are now, and the one pointed at, which points into them: never one without the other.
    void refreshViews();
    std::vector<TooltipLine> above_;  // the tooltip, on the first screen
    void drawSlots(GuiGraphics& graphics);
    void drawCarried(GuiGraphics& graphics, int mouseX, int mouseY);
    void recalculateQuickCraftRemaining();
    void quickCraftToSlots();
    [[nodiscard]] bool shouldAddToQuickCraft(const SlotView& view) const;
    [[nodiscard]] bool pickItemMatchesMouse(int button) const;

    const SlotView* hovered_ = nullptr;
    // The click state of AbstractContainerScreen.
    bool quickCrafting_ = false;
    int quickCraftButton_ = 0;
    int quickCraftType_ = 0;
    int quickCraftRemainder_ = 0;
    std::vector<Slot*> quickCraftSlots_;
    bool skipNextRelease_ = false;
    bool doubleClick_ = false;
    const Slot* lastClickSlot_ = nullptr;
    double lastClickMillis_ = -1.0e9;
    double nowMillis_ = 0.0;
    ItemStack lastQuickMoved_;
};

}  // namespace falcon
