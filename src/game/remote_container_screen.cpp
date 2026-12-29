#include "falcon/game/remote_container_screen.hpp"

#include "falcon/ui/menu_colors.hpp"
#include "falcon/render/block_entity_quads.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/ui/widgets.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {
constexpr std::uint32_t kLabelColor = 0xFF404040u;
}

RemoteContainerScreen::RemoteContainerScreen(ScreenNavigator& navigator, ScreenServices& services, RemoteMenu& menu, std::string title)
    : ContainerScreen(navigator, services, menu.imageWidth(), menu.imageHeight()), menu_(menu), title_(std::move(title)) {
    // The recipe book of a crafting table (CraftingScreen) and of the furnaces (AbstractFurnaceScreen), in a world of this computer or a server's.
    if (services.session == nullptr) return;
    RecipeBookComponent::Setup book;
    book.container = menu.containerId();
    const RemoteMenuKind kind = menu.kind();
    if (kind == RemoteMenuKind::Crafting) {
        for (int i = 1; i <= 9; ++i) book.grid.push_back(&menu.slot(i));
        book.gridWidth = book.gridHeight = 3;
        book.result = &menu.slot(0);
        book.buttonX = 5;
        book.buttonY = -49;
    } else if (kind == RemoteMenuKind::Furnace || kind == RemoteMenuKind::BlastFurnace || kind == RemoteMenuKind::Smoker) {
        book.type = kind == RemoteMenuKind::Furnace ? RecipeBookType::Furnace : kind == RemoteMenuKind::BlastFurnace ? RecipeBookType::BlastFurnace : RecipeBookType::Smoker;
        book.grid = {&menu.slot(0)};
        book.fuel = &menu.slot(1);
        book.result = &menu.slot(2);
        book.buttonX = 20;
        book.buttonY = -49;
    } else {
        return;
    }
    addRecipeBook(std::move(book));
}

namespace {

// "%s . . . ?" and "Enchantment Cost: %1$d": the arguments put in the places of %s, %d, %1$s, %1$d.
std::string formatText(const std::string& pattern, const std::vector<std::string>& args) {
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%' || i + 1 >= pattern.size()) {
            out += pattern[i];
            continue;
        }
        if (pattern[i + 1] == 's' || pattern[i + 1] == 'd') {
            if (next < args.size()) out += args[next++];
            ++i;
        } else if (i + 3 < pattern.size() && pattern[i + 1] >= '1' && pattern[i + 1] <= '9' && pattern[i + 2] == '$') {
            const std::size_t n = static_cast<std::size_t>(pattern[i + 1] - '1');
            if (n < args.size()) out += args[n];
            i += 3;
        } else {
            out += pattern[i];
        }
    }
    return out;
}

}  // namespace

// CrafterScreen.slotClicked: a click on an empty grid slot with nothing on the cursor switches it off, a click on one that is off switches it on (and then puts
// down what the cursor holds); a number key with something under it switches it on too.
void RemoteContainerScreen::slotClicked(const SlotView* view, int slotId, int button, ClickType type) {
    if (menu_.kind() == RemoteMenuKind::Crafter && view != nullptr && slotId >= 0 && slotId < 9 && !view->slot->hasItem()) {
        const bool off = menu_.data(slotId) != 0;
        const bool on = off && (type == ClickType::Pickup || (type == ClickType::Swap && !menu_.player().inventory->item(button).isEmpty()));
        if (on || (!off && type == ClickType::Pickup && menu_.carried().isEmpty())) {
            menu_.switchSlot(slotId, !off);
            navigator_.playButtonClick();
        }
    }
    ContainerScreen::slotClicked(view, slotId, button, type);
    menu_.refreshCrafter();
}

bool RemoteContainerScreen::fillsSecond() const {
    switch (menu_.kind()) {
        case RemoteMenuKind::Merchant:
        case RemoteMenuKind::Beacon: return false;
        default: return true;
    }
}

void RemoteContainerScreen::settle(std::vector<SlotView>& views) const {
    ContainerScreen::settle(views);
    if (menu_.kind() == RemoteMenuKind::Smithing && filling()) {
        for (std::size_t i = 0; i < 3; ++i) views[i].x += 2;  // (their frame in sight)
    }
    if (!scrollsChest()) return;
    for (SlotView& v : views) v.x -= 3;  // (the bar's room)
}

void RemoteContainerScreen::scrollChestTo(double y) {
    const int most = menu_.rows() - 3;
    chestRow_ = std::clamp(static_cast<int>((y - 18.0) / 51.0 * (most + 1)), 0, most);
}

Rect RemoteContainerScreen::enchantRow(int button) const {
    if (filling()) return {leftPos_ + 60, topPos_ + 18 + button * 17, 108, 17};
    return {leftPos_ + 60, topPos_ + 14 + 19 * button, 108, 19};
}

Rect RemoteContainerScreen::cutCell(int shown) const {
    const int col = shown % 4, row = shown / 4;
    if (menu_.kind() == RemoteMenuKind::Loom) return {leftPos_ + 60 + col * 14, filling() ? topPos_ + 17 + row * 13 : topPos_ + 13 + row * 14, 14, filling() ? 13 : 14};
    return {leftPos_ + 52 + col * 16, filling() ? topPos_ + 18 + row * 17 : topPos_ + 14 + row * 18, 16, filling() ? 17 : 18};
}

void RemoteContainerScreen::init() {
    if (consoleStyle && !filling() && menu_.kind() == RemoteMenuKind::Chest) {
        imageHeight_ = 114 + menu_.rows() * 18;
        chestPitch_ = imageHeight_ > height_ ? std::clamp((height_ - 14) / (menu_.rows() + 4), 16, 18) : 0;
        if (chestPitch_ != 0) imageHeight_ = (menu_.rows() + 4) * chestPitch_ + 14;
    }
    if (lceStrip()) {  // (the row over a price box and the inventory's, side by side)
        imageWidth_ = 286;
        imageHeight_ = 152;
    }
    ContainerScreen::init();
    rename_ = nullptr;
    renamedFor_ = -2;
    if (menu_.kind() == RemoteMenuKind::Anvil) {  // AnvilScreen: the name box over the picture's own
        rename_ = &addEditBox({leftPos_ + 62, topPos_ + 24, filling() ? 99 : 103, 12}, "", 50);
        rename_->bordered = false;
        rename_->onChange = [this](const std::string& value) {
            if (!settingName_ && menu_.onRename) menu_.onRename(value);
        };
    }
}

std::vector<TooltipLine> RemoteContainerScreen::tooltipLines(const SlotView& view) {
    std::vector<TooltipLine> lines = ContainerScreen::tooltipLines(view);
    if (const int next = menu_.playingNext(); next >= 0 && view.slot == &menu_.slot(next)) lines.push_back({services_.language.get("record.playingNext"), 0xFFFFFFFFu});  // (JukeboxScreen)
    return lines;
}

int RemoteContainerScreen::stripAt(double x, double y) const {
    for (int i = 0; i < 10 && scrollOff_ + i < stripSize(); ++i) {
        if (stripCell(i).contains(x, y)) return scrollOff_ + i;
    }
    return -1;
}

void RemoteContainerScreen::drawStripPanel(GuiGraphics& g) {
    consolePanel(g, leftPos_, topPos_, imageWidth_, imageHeight_);
    consoleWell(g, leftPos_ + 6, topPos_ + 50, 102, imageHeight_ - 56);
    consoleWell(g, leftPos_ + 112, topPos_ + 50, imageWidth_ - 118, imageHeight_ - 56);
    const int result = static_cast<int>(views_.size()) - 37;
    for (int i = 0; i < static_cast<int>(views_.size()); ++i) {
        const SlotView& v = views_[static_cast<std::size_t>(i)];
        consoleSlot(g, leftPos_ + v.x - (i == result ? 5 : 1), topPos_ + v.y - (i == result ? 5 : 1), i == result ? 26 : 18);
    }
    // The arrow of the furnace's picture, drawn here in the light grey of trade_arrow: the picture's own stands on a patch of the panel's grey, which
    // showed in the well's darker one (Ty, 2026-12-25).
    const int ax = leftPos_ + 54, ay = topPos_ + 90;
    const std::uint32_t arrow = menuColors.pack ? menuColors.light : 0xFFC6C6C6u;
    g.fill(ax + 1, ay + 7, ax + 15, ay + 10, arrow);
    for (int c = 0; c < 8; ++c) g.fill(ax + 15 + c, ay + 1 + c, ax + 16 + c, ay + 16 - c, arrow);
    for (int i = std::max(0, stripSize() - scrollOff_); i < 10; ++i) consoleSlot(g, stripCell(i).x, stripCell(i).y, 24);  // (the cells left over)
    if (scrollOff_ > 0) consoleArrow(g, leftPos_ + 6, topPos_ + 27, ArrowWay::Left);
    if (scrollOff_ + 10 < stripSize()) consoleArrow(g, leftPos_ + imageWidth_ - 11, topPos_ + 27, ArrowWay::Right);
}

void RemoteContainerScreen::drawStripCell(GuiGraphics& g, int index, bool chosen, bool red, int mouseX, int mouseY) {
    const Rect r = stripCell(index - scrollOff_);
    if (chosen) g.fill(r.x - 2, r.y - 2, r.x + 26, r.y + 26, 0xFF5A6E5Au);
    consoleSlot(g, r.x, r.y, 24);
    if (red) g.fill(r.x + 1, r.y + 1, r.x + 23, r.y + 23, 0xFFD23C3Cu);
    if (stripAt(mouseX, mouseY) == index) g.fill(r.x + 1, r.y + 1, r.x + 23, r.y + 23, 0x60FFFFFFu);
}

// The offers of a villager in the window's list: seven rows (MerchantScreen), a click chooses one, and the wheel moves the list.
int RemoteContainerScreen::tradeRowAt(double x, double y) const {
    if (lceTrades()) return stripAt(x, y);
    for (int i = 0; i < 7; ++i) {
        const int index = scrollOff_ + i;
        if (index >= static_cast<int>(menu_.offers.size())) break;
        const double rx = leftPos_ + 5, ry = topPos_ + 18 + i * 20;
        if (x >= rx && x < rx + 88 && y >= ry && y < ry + 20) return index;
    }
    return -1;
}

void RemoteContainerScreen::selectTrade(int index) {
    if (index < 0 || index >= static_cast<int>(menu_.offers.size())) return;
    selectedTrade_ = index;
    if (menu_.onSelectTrade) menu_.onSelectTrade(index);  // (the server puts what the offer costs into the two slots)
}

// StonecutterScreen: 4 x 3 buttons of 16 x 18 from (52, 14); a scroller of 12 x 15 at x 119 travelling 41 from y 15.
int RemoteContainerScreen::cutAt(double x, double y) const {
    if (lceStrip()) return stripAt(x, y);
    const int count = static_cast<int>(menu_.cuts().size());
    for (int i = cutStart_; i < std::min(cutStart_ + 12, count); ++i) {
        if (cutCell(i - cutStart_).contains(x, y)) return i;
    }
    return -1;
}

void RemoteContainerScreen::scrollCutsTo(float offs) {
    cutScroll_ = std::clamp(offs, 0.0f, 1.0f);
    cutStart_ = std::max(0, static_cast<int>(cutScroll_ * static_cast<float>(cutOffscreenRows()) + 0.5f)) * 4;
}

// The console look's bar of a stonecutter or a loom, over the place of the picture's own; it is 56 high.
int RemoteContainerScreen::cutBarTop() const { return filling() ? topPos_ + 19 : topPos_ + (menu_.kind() == RemoteMenuKind::Loom ? 13 : 15); }

// Under a stonecutter or a loom that fills the second screen: the console's grey, its slots, and one sunken field under all it offers.
void RemoteContainerScreen::drawCutGround(GuiGraphics& g) {
    consoleGround(g, width_, height_);
    const bool loom = menu_.kind() == RemoteMenuKind::Loom;
    const Rect first = cutCell(0), last = cutCell(loom ? 15 : 11);
    consoleWell(g, first.x - 1, cutBarTop() - 1, last.x + last.width + 2 - first.x, 50);
    if (loom) consoleWell(g, leftPos_ + 139, topPos_ + 18, 20, 34);
    for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
}

void RemoteContainerScreen::drawConsoleCutBar(GuiGraphics& g, bool scrolls) {
    const int x = leftPos_ + 118, y = cutBarTop() - 1;
    if (filling()) return consoleWideBar(g, x, y, 13, 50, y + static_cast<int>(cutScroll_ * 34.0f), scrolls ? 16 : 50);
    g.fill(x, y, x + 14, y + 58, menuColors.panel);  // (the panel's grey)
    consoleScrollbar(g, x + 3, y - kConsoleScrollArrow, 58 + 2 * kConsoleScrollArrow, cutScroll_, scrolls);
}

// LoomScreen: 4 x 4 buttons of 14 x 14 from (60, 13), the scroller at x 119 travelling 41 from y 13.
int RemoteContainerScreen::patternAt(double x, double y) const {
    if (lceStrip()) return stripAt(x, y);
    const int count = static_cast<int>(menu_.loomPatterns().size());
    for (int i = cutStart_; i < std::min(cutStart_ + 16, count); ++i) {
        if (cutCell(i - cutStart_).contains(x, y)) return i;
    }
    return -1;
}

// LoomScreen.extractBackground: the empty slots' pictures, the scroller, the result's banner (or the six-layer error), the pattern buttons
// (each a grey 5 x 10 flag with the pattern in white).
void RemoteContainerScreen::drawLoom(GuiGraphics& g, int mouseX, int mouseY) {
    const struct { int slot; const char* icon; int x, y; } kEmpty[] = {{0, "banner", 13, 26}, {1, "dye", 33, 26}, {2, "banner_pattern", 23, 45}};
    for (const auto& e : kEmpty) {
        if (menu_.slot(e.slot).hasItem()) continue;
        const SlotView& v = views_[static_cast<std::size_t>(e.slot)];
        g.blitSprite(std::string("container/slot/") + e.icon, leftPos_ + (lceStrip() ? v.x : e.x), topPos_ + (lceStrip() ? v.y : e.y), 16, 16);
    }
    const int count = static_cast<int>(menu_.loomPatterns().size());
    if (lceStrip()) {
    } else if (consoleStyle) drawConsoleCutBar(g, count > 16);
    else g.blitSprite(count > 16 ? "container/loom/scroller" : "container/loom/scroller_disabled", leftPos_ + 119, topPos_ + 13 + static_cast<int>(41.0f * cutScroll_), 12, 15);
    const ItemStack& result = menu_.slot(3).getItem();
    if (menu_.loomFull() && menu_.slot(1).hasItem()) {
        g.blitSprite("container/loom/error", leftPos_ + (lceStrip() ? 79 : 138), topPos_ + (lceStrip() ? 111 : 52), 26, 26);
    } else if (!result.isEmpty()) {  // (ponytail: a flat picture of the flag, not the model)
        const std::string& name = result.type().name;
        const int flagX = leftPos_ + (lceStrip() ? 82 : 141), flagY = topPos_ + (lceStrip() ? 66 : filling() ? 19 : 8), flagW = lceStrip() || !filling() ? 20 : 16;
        const auto argb = [](std::uint32_t rgb) { return 0xFF000000u | rgb; };
        g.blit(g.textures().get("entity/banner/base.png"), flagX, flagY, 1.0f, 1.0f, flagW, 2 * flagW, 20, 40, 64, 64, argb(dyeDiffuseColor(name.substr(0, name.size() - 7))));
        for (const auto& [pattern, color] : bannerPatterns(result)) {
            g.blit(g.textures().get("entity/banner/" + pattern + ".png"), flagX, flagY, 1.0f, 1.0f, flagW, 2 * flagW, 20, 40, 64, 64, argb(dyeDiffuseColor(color)));
        }
    }
    const int over = patternAt(mouseX, mouseY);
    for (int i = scrollOff_; lceStrip() && i < std::min(scrollOff_ + 10, count); ++i) {  // (the banner's and the dye's own colours, as LCE shows them)
        drawStripCell(g, i, i == menu_.selectedPattern(), false, mouseX, mouseY);
        const Rect r = stripCell(i - scrollOff_);
        const std::string &flag = menu_.slot(0).getItem().type().name, &dye = menu_.slot(1).getItem().type().name;
        g.fill(r.x + 7, r.y + 2, r.x + 17, r.y + 22, 0xFF000000u | dyeDiffuseColor(flag.substr(0, flag.size() - 7)));
        g.blit(g.textures().get("entity/banner/" + menu_.loomPatterns()[static_cast<std::size_t>(i)] + ".png"), r.x + 7, r.y + 2, 1.0f, 1.0f, 10, 20, 20, 40, 64, 64, 0xFF000000u | dyeDiffuseColor(dye.substr(0, dye.size() - 4)));
    }
    for (int i = cutStart_; !lceStrip() && i < std::min(cutStart_ + 16, count); ++i) {
        const int x = cutCell(i - cutStart_).x, y = cutCell(i - cutStart_).y;
        g.blitSprite(i == menu_.selectedPattern() ? "container/loom/pattern_selected" : i == over ? "container/loom/pattern_highlighted" : "container/loom/pattern", x, y, 14, 14);
        g.fill(x + 4, y + 2, x + 9, y + 12, 0xFF000000u | dyeDiffuseColor("gray"));
        g.blit(g.textures().get("entity/banner/" + menu_.loomPatterns()[static_cast<std::size_t>(i)] + ".png"), x + 4, y + 2, 0.0f, 1.0f, 5, 10, 21, 40, 64, 64);
    }
    if (over >= 0) {  // the pattern's name in the dye's colour ("block.minecraft.banner.<pattern>.<colour>")
        const std::string& dye = menu_.slot(1).getItem().type().name;
        const std::string key = "block.minecraft.banner." + menu_.loomPatterns()[static_cast<std::size_t>(over)] + "." + dye.substr(0, dye.size() - 4);
        tell(g, {{services_.language.get(key), 0xFFFFFFFFu}}, mouseX, mouseY);
    }
}

void RemoteContainerScreen::mouseDragged(double x, double y) {
    if (chestScrolling_) return scrollChestTo(y);
    if (consoleStyle && cutScrolling_ && menu_.kind() != RemoteMenuKind::Merchant) {
        scrollCutsTo((static_cast<float>(y - cutBarTop() + 1) - static_cast<float>(kConsoleScrollThumb) / 2.0f) / static_cast<float>(cutBarHeight() - kConsoleScrollThumb));
        return;
    }
    if (cutScrolling_ && menu_.kind() == RemoteMenuKind::Loom && menu_.loomPatterns().size() > 16) {  // (LoomScreen.mouseDragged)
        scrollCutsTo((static_cast<float>(y) - static_cast<float>(topPos_ + 13) - 7.5f) / 41.0f);
        return;
    }
    if (cutScrolling_ && menu_.cuts().size() > 12) {
        scrollCutsTo((static_cast<float>(y) - static_cast<float>(topPos_ + 14) - 7.5f) / (54.0f - 15.0f));
        return;
    }
    ContainerScreen::mouseDragged(x, y);
}

void RemoteContainerScreen::mouseReleased(double x, double y, int button) {
    cutScrolling_ = false;
    if (chestScrolling_) return void(chestScrolling_ = false);
    ContainerScreen::mouseReleased(x, y, button);
}

void RemoteContainerScreen::drawCuts(GuiGraphics& g, int mouseX, int mouseY) {
    const int count = static_cast<int>(menu_.cuts().size());
    const bool scrolls = count > 12;
    if (lceStrip()) {
    } else if (consoleStyle) drawConsoleCutBar(g, scrolls);
    else g.blitSprite(scrolls ? "container/stonecutter/scroller" : "container/stonecutter/scroller_disabled", leftPos_ + 119, topPos_ + 15 + static_cast<int>(41.0f * cutScroll_), 12, 15);
    ItemIcons& icons = session().itemIcons();
    const int over = cutAt(mouseX, mouseY);
    for (int i = scrollOff_; lceStrip() && i < std::min(scrollOff_ + 10, count); ++i) {
        drawStripCell(g, i, i == menu_.selectedCut(), false, mouseX, mouseY);
        drawItemStack(g, icons, menu_.cuts()[static_cast<std::size_t>(i)]->result, stripCell(i - scrollOff_).x + 4, stripCell(i - scrollOff_).y + 4);
    }
    for (int i = cutStart_; !lceStrip() && i < std::min(cutStart_ + 12, count); ++i) {
        const int x = cutCell(i - cutStart_).x, y = cutCell(i - cutStart_).y + (filling() ? 1 : 2);
        if (filling()) {  // (as slots are: nothing, or LCE's blue under the chosen one)
            if (i == menu_.selectedCut() || i == over) g.fill(x, y - 1, x + 16, y + 16, i == menu_.selectedCut() ? 0xFF7F89C9u : 0x80FFFFFFu);
        } else g.blitSprite(i == menu_.selectedCut() ? "container/stonecutter/recipe_selected" : i == over ? "container/stonecutter/recipe_highlighted" : "container/stonecutter/recipe", x, y - 1, 16, 18);
        drawItemStack(g, icons, menu_.cuts()[static_cast<std::size_t>(i)]->result, x, y);
    }
    if (over >= 0) tell(g, {{itemDisplayName(menu_.cuts()[static_cast<std::size_t>(over)]->result, services_.language), 0xFFFFFFFFu}}, mouseX, mouseY);
}

bool RemoteContainerScreen::mouseScrolled(double x, double y, double dy) {
    if (scrollsChest()) {
        chestRow_ = std::clamp(chestRow_ - (dy > 0 ? 1 : -1), 0, menu_.rows() - 3);
        return true;
    }
    if (lceStrip()) {
        scrollOff_ = std::clamp(scrollOff_ - (dy > 0 ? 1 : -1), 0, std::max(0, stripSize() - 10));
        return true;
    }
    if ((menu_.kind() == RemoteMenuKind::Stonecutter && menu_.cuts().size() > 12) || (menu_.kind() == RemoteMenuKind::Loom && menu_.loomPatterns().size() > 16)) {
        scrollCutsTo(cutScroll_ - static_cast<float>(dy) / static_cast<float>(cutOffscreenRows()));
        return true;
    }
    if (menu_.kind() == RemoteMenuKind::Merchant && static_cast<int>(menu_.offers.size()) > tradesShown()) {
        scrollOff_ = std::clamp(scrollOff_ - static_cast<int>(dy > 0 ? 1 : -1), 0, static_cast<int>(menu_.offers.size()) - tradesShown());
        return true;
    }
    return ContainerScreen::mouseScrolled(x, y, dy);
}

void RemoteContainerScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    if (menu_.kind() == RemoteMenuKind::Merchant && selectedTrade_ < 0 && !menu_.offers.empty()) selectTrade(0);  // the first offer is chosen when they come
    if (menu_.kind() == RemoteMenuKind::Stonecutter || menu_.kind() == RemoteMenuKind::Loom) {  // a new list starts at the top (containerChanged)
        const void* list = menu_.kind() == RemoteMenuKind::Loom ? (menu_.loomPatterns().empty() ? nullptr : static_cast<const void*>(menu_.loomPatterns().data()))
                                                                : (menu_.cuts().empty() ? nullptr : static_cast<const void*>(menu_.cuts().front()));
        if (list != cutsFor_ || list == nullptr) {
            cutsFor_ = list;
            cutScroll_ = 0.0f;
            cutStart_ = 0;
            scrollOff_ = 0;
        }
    }
    if (rename_ != nullptr) {  // the box shows the name of the thing in the first slot, and can be used only when there is one
        const ItemStack& first = menu_.slot(0).getItem();
        const int key = first.isEmpty() ? -1 : static_cast<int>(first.item);
        if (key != renamedFor_) {
            renamedFor_ = key;
            settingName_ = true;
            rename_->setText(first.isEmpty() ? std::string() : itemDisplayName(first, services_.language));
            settingName_ = false;
            if (!first.isEmpty()) setFocus(rename_);
        }
        rename_->active = !first.isEmpty();
    }
    ContainerScreen::render(g, mouseX, mouseY, time);
}

bool RemoteContainerScreen::keyPressed(int key, int mods) {
    if (rename_ != nullptr && rename_->focused && key != GLFW_KEY_ESCAPE && !(consoleStyle && key >= GLFW_KEY_RIGHT && key <= GLFW_KEY_UP)) {  // typing a name: the keys are the box's (E must not close the window)
        if (rename_->keyPressed(key, mods)) return true;
        return true;
    }
    if (menu_.kind() == RemoteMenuKind::Merchant && selectedTrade_ >= 0 && services_.session != nullptr && services_.session->keyIs("key.repeatRecipeOrTrade", key)) {
        navigator_.playButtonClick();
        selectTrade(selectedTrade_);
        return true;
    }
    if (lceStrip()) {  // (the d-pad at an end of the row)
        const int at = stripAt(mouseX_, mouseY_);
        if (key == GLFW_KEY_RIGHT && at == scrollOff_ + 9 && at + 1 < stripSize()) return ++scrollOff_, true;
        if (key == GLFW_KEY_LEFT && at >= 0 && at == scrollOff_ && at > 0) return --scrollOff_, true;
    }
    if (const SlotView* at = hovered(); scrollsChest() && at != nullptr && at->slot->index < menu_.rows() * 9) {  // (past the last row in view)
        if (key == GLFW_KEY_DOWN && at->y == 18 + 2 * kSecondPitch && chestRow_ < menu_.rows() - 3) return ++chestRow_, true;
        if (key == GLFW_KEY_UP && at->y == 18 && chestRow_ > 0) return --chestRow_, true;
    }
    return ContainerScreen::keyPressed(key, mods);
}

void RemoteContainerScreen::charTyped(unsigned int codePoint) {
    if (rename_ != nullptr && rename_->focused) {
        rename_->charTyped(codePoint);
        return;
    }
    ContainerScreen::charTyped(codePoint);
}

int RemoteContainerScreen::enchantButtonAt(double x, double y) const {
    for (int i = 0; i < 3; ++i) {
        if (enchantRow(i).contains(x, y)) return i;
    }
    return -1;
}

// EnchantmentMenu.clickMenuButton: the button has an offer, the lapis is there (one, two or three for the three buttons) and so are the levels (or the player builds freely).
bool RemoteContainerScreen::canEnchant(int button) const {
    const int cost = menu_.data(button);
    if (cost <= 0) return false;
    if (menu_.player().infiniteMaterials) return true;
    const int lapis = menu_.slot(1).getItem().isEmpty() ? 0 : menu_.slot(1).getItem().count;
    return lapis >= button + 1 && menu_.experienceLevel && menu_.experienceLevel() >= cost;
}

bool RemoteContainerScreen::mouseClicked(double x, double y, int button) {
    if (scrollsChest() && button == 0 && x >= width_ - 7 && y >= 18 && y < 69) {
        chestScrolling_ = true, scrollChestTo(y);
        return true;
    }
    if (menu_.kind() == RemoteMenuKind::Beacon && button == 0) {
        for (const BeaconButton& b : beaconButtons()) {
            if (x < b.x || x >= b.x + 22 || y < b.y || y >= b.y + 22) continue;
            if (beaconActive(b)) {
                (b.primary ? beaconPrimary_ : beaconSecondary_) = b.code;
                navigator_.playButtonClick();
            }
            return true;
        }
        const int cx = beaconConfirmX(), cy = beaconConfirmY();
        if (x >= cx && x < cx + 22 && y >= cy && y < cy + 22) {
            if (beaconCanConfirm()) {  // BeaconScreen's confirm: the powers to the server (or the beacon here), then the window closes
                navigator_.playButtonClick();
                if (menu_.onBeacon) menu_.onBeacon(beaconPrimary_, beaconSecondary_);
                onClose();
            }
            return true;
        }
        if (!consoleStyle && x >= cx + 26 && x < cx + 48 && y >= cy && y < cy + 22) {
            navigator_.playButtonClick();
            onClose();
            return true;
        }
    }
    if (menu_.kind() == RemoteMenuKind::Merchant && button == 0) {
        const int row = tradeRowAt(x, y);
        if (row >= 0) {
            selectTrade(row);
            return true;
        }
    }
    if (menu_.kind() == RemoteMenuKind::Loom && button == 0) {
        const int which = patternAt(x, y);
        if (which >= 0 && menu_.selectPattern(which)) {
            if (menu_.onButton) menu_.onButton(which);
            return true;
        }
        if (!lceStrip() && x >= leftPos_ + 119 && x < leftPos_ + 131 && y >= topPos_ + 13 && y < topPos_ + 69) cutScrolling_ = true;
    }
    if (menu_.kind() == RemoteMenuKind::Stonecutter && button == 0) {
        const int which = cutAt(x, y);
        if (which >= 0 && menu_.selectCut(which)) {
            if (menu_.onButton) menu_.onButton(which);
            return true;
        }
        if (!lceStrip() && x >= leftPos_ + 119 && x < leftPos_ + 131 && y >= topPos_ + 9 && y < topPos_ + (filling() ? 68 : 63)) cutScrolling_ = true;
    }
    if (menu_.kind() == RemoteMenuKind::Enchanting && button == 0) {
        const int which = enchantButtonAt(x, y);
        if (which >= 0) {
            if (canEnchant(which) && menu_.onButton) menu_.onButton(which);
            return true;
        }
    }
    return ContainerScreen::mouseClicked(x, y, button);
}

std::vector<SlotView> RemoteContainerScreen::slotViews() {
    std::vector<SlotView> views;
    for (int i = 0; i < menu_.slotCount(); ++i) views.push_back({&menu_.slot(i), menu_.slot(i).x, menu_.slot(i).y});
    if (lceStrip()) {  // the price and the result in the left box, the inventory in the right one
        static constexpr int kPay[3][2] = {{12, 90}, {30, 90}, {84, 90}}, kCut[2][2] = {{24, 90}, {84, 90}}, kWeave[4][2] = {{12, 80}, {32, 80}, {22, 100}, {84, 116}};
        const int own = static_cast<int>(views.size()) - 36;
        const int(*place)[2] = own == 3 ? kPay : own == 2 ? kCut : kWeave;
        for (std::size_t i = 0; i < views.size(); ++i) {
            const int j = static_cast<int>(i) - own;
            if (j < 0) views[i].x = place[i][0], views[i].y = place[i][1];
            else views[i].x = 116 + j % 9 * 18, views[i].y = j < 27 ? 66 + j / 9 * 18 : 126;
        }
    }
    if (cookX() != 0) for (std::size_t i = 0; i < 3; ++i) views[i].x += cookX();
    if (filling()) {  // (what is the window's own, between the hotbar and the inventory; the player's slots: settle)
        const bool chest = menu_.kind() == RemoteMenuKind::Chest || menu_.kind() == RemoteMenuKind::Shulker;
        for (std::size_t i = 0; i < views.size(); ++i) {
            const int n = static_cast<int>(i);
            if (chest) views[i].x = 4 - kSecondShift + n % 9 * kSecondPitch, views[i].y = 18 + n / 9 * kSecondPitch;
            else views[i].y = std::clamp(views[i].y, 18, 18 + 2 * kSecondPitch);
        }
        if (scrollsChest()) {  // (the rows out of view are not there)
            for (SlotView& v : views) v.y -= chestRow_ * kSecondPitch;
            const int slots = menu_.rows() * 9, first = chestRow_ * 9;
            views.erase(views.begin() + first + 27, views.begin() + slots);
            views.erase(views.begin(), views.begin() + first);
        }
    }
    if (chestPitch_ != 0) {
        const int rows = menu_.rows();
        for (std::size_t i = 0; i < views.size(); ++i) {
            const int row = static_cast<int>(i) / 9;
            views[i].y = 6 + row * chestPitch_ + (row >= rows ? 2 : 0) + (row >= rows + 3 ? 2 : 0);
        }
    }
    return views;
}

void RemoteContainerScreen::addNavTargets(std::vector<NavTarget>& out) {
    if (menu_.kind() == RemoteMenuKind::Beacon) {
        for (const BeaconButton& b : beaconButtons()) out.push_back({{b.x + 3, b.y + 3, 16, 16}});
        out.push_back({{beaconConfirmX() + 3, beaconConfirmY() + 3, 16, 16}});
    }
    if (lceStrip()) {
        for (int i = 0; i < 10 && scrollOff_ + i < stripSize(); ++i) out.push_back({{leftPos_ + 17 + i * 26, topPos_ + 24, 16, 16}});
    } else if (menu_.kind() == RemoteMenuKind::Stonecutter || menu_.kind() == RemoteMenuKind::Loom) {
        const int most = menu_.kind() == RemoteMenuKind::Loom ? 16 : 12;
        for (int i = cutStart_; i < std::min(cutStart_ + most, listSize()); ++i) out.push_back({cutCell(i - cutStart_)});
    }
    ContainerScreen::addNavTargets(out);
    if (menu_.kind() == RemoteMenuKind::Enchanting) {  // (after the slots, where a window opens)
        for (int i = 0; i < 3; ++i) out.push_back({enchantRow(i)});
    }
}

// BeaconScreen's buttons: a row of each tier's powers for the primary (centred on x 76, from y 22, 25 apart), then the secondary's regeneration and
// the primary's upgrade (centred on 167, at y 47). LCE (28 Beacon screen): the primary's rows in its box after the tier's pyramid, the
// secondary's under its pyramid.
std::vector<RemoteContainerScreen::BeaconButton> RemoteContainerScreen::beaconButtons() const {
    std::vector<BeaconButton> out;
    for (int tier = 0; tier < 3; ++tier) {
        const int count = kBeaconTiers[tier][1].name != nullptr ? 2 : 1;
        const int width = count * 22 + (count - 1) * 2;
        for (int c = 0; c < count; ++c) {
            const int x = consoleStyle ? 67 + c * 24 - width / 2 + 12 : 76 + c * 24 - width / 2;
            const int y = consoleStyle ? 24 + tier * 26 : 22 + tier * 25;
            out.push_back({leftPos_ + x, topPos_ + y, kBeaconTiers[tier][c].code, tier, true, false});
        }
    }
    const int sx = consoleStyle ? 171 : 167, sy = consoleStyle ? 52 : 47;
    out.push_back({leftPos_ + sx - 23, topPos_ + sy, kBeaconTiers[3][0].code, 3, false, false});
    if (beaconPrimary_ != 0) out.push_back({leftPos_ + sx + 1, topPos_ + sy, beaconPrimary_, 3, false, true});  // (BeaconUpgradePowerButton: the primary at level II)
    return out;
}

bool RemoteContainerScreen::beaconActive(const BeaconButton& b) const { return b.tier < menu_.data(0); }

bool RemoteContainerScreen::beaconCanConfirm() const { return !menu_.slot(0).getItem().isEmpty() && beaconPrimary_ != 0; }

void RemoteContainerScreen::drawBeacon(GuiGraphics& g, int mouseX, int mouseY) {
    if (menu_.data(1) != beaconSeen_[0] || menu_.data(2) != beaconSeen_[1]) {  // (what the beacon has: the choice starts from it)
        beaconSeen_[0] = beaconPrimary_ = menu_.data(1);
        beaconSeen_[1] = beaconSecondary_ = menu_.data(2);
    }
    ItemIcons& icons = session().itemIcons();
    const auto over = [&](int x, int y) { return mouseX >= x && mouseX < x + 22 && mouseY >= y && mouseY < y + 22; };
    if (consoleStyle) {
        consolePanel(g, leftPos_, topPos_, imageWidth_, imageHeight_);
        consoleWell(g, leftPos_ + 6, topPos_ + 6, 108, 96);
        consoleWell(g, leftPos_ + 118, topPos_ + 6, 106, 96);
        for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
        // each tier's pyramid (LCE's picture of it: a beacon on a stepped mound, a step more for each tier; ponytail: drawn with fills)
        const auto pyramid = [&](int x, int y, int steps) {
            g.fill(x + 9, y, x + 10, y + 8, 0xFF2A2A2Au);
            for (int s = 0; s < steps; ++s) {
                const int half = 2 + s * 2 + (4 - steps), top = y + 8 + s * 3;
                g.fill(x + 10 - half, top, x + 10 + half - 1, top + 3, s == 0 ? 0xFF7FE0A0u : 0xFF3FA060u);
            }
        };
        for (int tier = 0; tier < 3; ++tier) pyramid(leftPos_ + 14, topPos_ + 26 + tier * 26, tier + 2);
        pyramid(leftPos_ + 161, topPos_ + 26, 5);
    } else {
        g.blit(g.textures().get("gui/container/beacon.png"), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 256, 256);
    }
    // what pays for it
    const char* const kPay[] = {"netherite_ingot", "emerald", "diamond", "gold_ingot", "iron_ingot"};
    static constexpr int kPayX[] = {20, 41, 63, 86, 108};
    for (int i = 0; i < 5; ++i) {
        if (const auto item = itemRegistry().find(kPay[i])) drawItem(g, icons, ItemStack(*item, 1), leftPos_ + (consoleStyle ? 14 + i * 20 : kPayX[i]), topPos_ + 109);
    }
    std::vector<TooltipLine> tip;
    for (const BeaconButton& b : beaconButtons()) {
        const bool active = beaconActive(b), selected = b.code == (b.primary ? beaconPrimary_ : beaconSecondary_), hovered = over(b.x, b.y);
        if (consoleStyle) {
            consoleSlot(g, b.x, b.y, 22);
            if (selected) {
                g.fill(b.x, b.y, b.x + 22, b.y + 1, 0xFFFFFFFFu);
                g.fill(b.x, b.y + 21, b.x + 22, b.y + 22, 0xFFFFFFFFu);
                g.fill(b.x, b.y, b.x + 1, b.y + 22, 0xFFFFFFFFu);
                g.fill(b.x + 21, b.y, b.x + 22, b.y + 22, 0xFFFFFFFFu);
            }
            if (hovered && active) g.fill(b.x + 1, b.y + 1, b.x + 21, b.y + 21, 0x50FFFFFFu);
        } else {
            g.blitSprite(!active ? "container/beacon/button_disabled" : selected ? "container/beacon/button_selected" : hovered ? "container/beacon/button_highlighted" : "container/beacon/button", b.x, b.y, 22, 22);
        }
        const char* name = beaconPowerName(b.code);
        if (name == nullptr) continue;
        g.blit(g.textures().get(std::string("mob_effect/") + name + ".png"), b.x + 2, b.y + 2, 0.0f, 0.0f, 18, 18, 18, 18);
        if (!active) g.fill(b.x + 1, b.y + 1, b.x + 21, b.y + 21, 0x90373737u);
        if (hovered) tip.push_back({text(std::string("effect.minecraft.") + name) + (b.upgrade ? " II" : ""), 0xFFFFFFFFu});
    }
    const int cx = beaconConfirmX(), cy = beaconConfirmY();
    const bool ok = beaconCanConfirm();
    if (consoleStyle) {
        consoleSlot(g, cx, cy, 22);
        if (ok && over(cx, cy)) g.fill(cx + 1, cy + 1, cx + 21, cy + 21, 0x50FFFFFFu);
    } else {
        g.blitSprite(!ok ? "container/beacon/button_disabled" : over(cx, cy) ? "container/beacon/button_highlighted" : "container/beacon/button", cx, cy, 22, 22);
    }
    g.blitSprite("container/beacon/confirm", cx + 2, cy + 2, 18, 18);
    if (!ok) g.fill(cx + 1, cy + 1, cx + 21, cy + 21, 0x90373737u);
    if (!consoleStyle) {  // the cancel button beside it (LCE: B)
        g.blitSprite(over(cx + 26, cy) ? "container/beacon/button_highlighted" : "container/beacon/button", cx + 26, cy, 22, 22);
        g.blitSprite("container/beacon/cancel", cx + 28, cy + 2, 18, 18);
    }
    if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
}

void RemoteContainerScreen::drawBackground(GuiGraphics& g, int mouseX, int mouseY) {
    if (menu_.kind() == RemoteMenuKind::Beacon) {
        drawBeacon(g, mouseX, mouseY);
        return;
    }
    const auto picture = [&](const char* name) {
        if (!consoleStyle) {
            g.blit(g.textures().get(name), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 256, 256);
            return;
        }
        // LCE's look for the stations with art of their own (brewing tubes, the anvil's hammer, ...): the console frame round the inside
        // of the game's picture (its fill is the panel's grey), then the console's slot squares over the picture's.
        if (filling()) {  // (only the picture's middle, without its name and the player's slots, which are elsewhere here)
            consoleGround(g, width_, height_);
            g.blit(g.textures().get(name), leftPos_ + 8, topPos_ + 17, 8.0f, 17.0f, imageWidth_ - 16, menu_.kind() == RemoteMenuKind::Hopper ? 24 : 52, 256, 256);  // (the hopper's is a low window)
        } else {
            consolePanel(g, leftPos_, topPos_, imageWidth_, imageHeight_);
            g.blit(g.textures().get(name), leftPos_ + 4, topPos_ + 4, 4.0f, 4.0f, imageWidth_ - 8, imageHeight_ - 8, 256, 256);
        }
        for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
    };
    // The hammer of an anvil or a smithing table stands beside the name, which the window that fills the second screen leaves out: there it is whole, and lower.
    const auto lowHammer = [&](const char* name, int from, int to) {
        if (!filling()) return;
        const bool anvil = from == 17;
        g.fill(leftPos_ + 8, topPos_ + 19, leftPos_ + (anvil ? 168 : 65), topPos_ + (anvil ? 46 : 66), 0xFFC6C6C6u);
        g.blit(g.textures().get(name), leftPos_ + to, topPos_ + 18, static_cast<float>(from), 7.0f, 30, 30, 256, 256);
        for (std::size_t i = 0; i < (anvil ? 1u : 3u); ++i) consoleSlot(g, leftPos_ + views_[i].x - 1, topPos_ + views_[i].y - 1);
    };
    if (lceTrades()) {  // 25 Merchant screen: the offers' row, then the price box (what is paid, the arrow, the result) and the inventory's
        drawStripPanel(g);
        drawTrades(g, mouseX, mouseY);
        return;
    }
    const RemoteMenuKind kind = menu_.kind();
    const bool furnace = kind == RemoteMenuKind::Furnace || kind == RemoteMenuKind::BlastFurnace || kind == RemoteMenuKind::Smoker;
    if (consoleStyle && (furnace || kind == RemoteMenuKind::Chest)) {
        // LCE's look (24 Chest, 54 Furnace; the other stations: picture() above): the console panel with its slots drawn; the furnace keeps the
        // picture's empty flame and arrow, and its result slot is LCE's bigger one. ponytail: "Ingredient" and "Fuel" in English only.
        if (filling()) consoleGround(g, width_, height_);
        else consolePanel(g, leftPos_, topPos_, imageWidth_, imageHeight_);
        const std::vector<SlotView>& views = views_;
        for (std::size_t i = 0; i < views.size(); ++i) {
            const bool result = furnace && i == 2;
            consoleSlot(g, leftPos_ + views[i].x - (result ? 5 : 1), topPos_ + views[i].y - (result ? 5 : 1), result ? 26 : 18);
        }
        if (scrollsChest()) {
            const int thumb = 51 * 3 / menu_.rows();
            consoleWideBar(g, width_ - 6, 18, 6, 51, 18 + (51 - thumb) * chestRow_ / (menu_.rows() - 3), thumb);
        }
        if (furnace) {
            const Texture2D& t = g.textures().get(kind == RemoteMenuKind::Furnace ? "gui/container/furnace.png" : kind == RemoteMenuKind::BlastFurnace ? "gui/container/blast_furnace.png" : "gui/container/smoker.png");
            g.blit(t, leftPos_ + cookX() + 56, topPos_ + 36, 56.0f, 36.0f, 14, 14, 256, 256);
            g.blit(t, leftPos_ + cookX() + 79, topPos_ + 34, 79.0f, 34.0f, 24, 17, 256, 256);
            for (int i = 0; i < 2; ++i) {
                const std::string name = i == 0 ? "Ingredient" : "Fuel";
                g.text(name, static_cast<float>(leftPos_ + views[static_cast<std::size_t>(i)].x - 5 - g.textWidth(name)), static_cast<float>(topPos_ + views[static_cast<std::size_t>(i)].y + 4), kLabelColor, /*shadow=*/false);
            }
        } else {
            return;
        }
    }
    switch (menu_.kind()) {
        case RemoteMenuKind::Chest: {  // ContainerScreen: the top (the rows) and the bottom (the inventory) of the same picture
            const Texture2D& texture = g.textures().get("gui/container/generic_54.png");
            const int rowsHeight = menu_.rows() * 18 + 17;
            g.blit(texture, leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, rowsHeight, 256, 256);
            g.blit(texture, leftPos_, topPos_ + rowsHeight, 0.0f, 126.0f, imageWidth_, 96, 256, 256);
            break;
        }
        case RemoteMenuKind::Shulker: picture("gui/container/shulker_box.png"); break;
        case RemoteMenuKind::Horse: {  // HorseInventoryScreen: the chest's columns of slots, the frames of the saddle and body slots, the mount in its box
            picture((menu_.rows() & 64) != 0 ? "gui/container/nautilus.png" : "gui/container/horse.png");
            session().drawMountPreview(g, leftPos_ + 26, topPos_ + 18, leftPos_ + 78, topPos_ + (filling() ? 68 : 70), static_cast<float>(mouseX), static_cast<float>(mouseY),
                                       menu_.slot(0).getItem(), menu_.slot(1).getItem());
            if (const int columns = menu_.rows() & 7; columns > 0)
                g.blit(g.textures().get("gui/sprites/container/horse/chest_slots.png"), leftPos_ + 79, topPos_ + 17, 0.0f, 0.0f, columns * 18, 54, 90, 54);
            if ((menu_.rows() & 8) != 0) g.blitSprite("container/slot", leftPos_ + 7, topPos_ + 17, 18, 18);
            if ((menu_.rows() & 112) != 0) g.blitSprite("container/slot", leftPos_ + 7, topPos_ + 35, 18, 18);
            break;
        }
        case RemoteMenuKind::Dispenser: picture("gui/container/dispenser.png"); break;
        case RemoteMenuKind::Crafter: {
            picture("gui/container/crafter.png");
            if (consoleStyle) consoleSlot(g, leftPos_ + 129, topPos_ + 30, 26);
            for (int i = 0; i < 9; ++i) {
                if (menu_.data(i) != 0) g.blitSprite("container/crafter/disabled_slot", leftPos_ + views_[static_cast<std::size_t>(i)].x - 1, topPos_ + views_[static_cast<std::size_t>(i)].y - 1, 18, 18);
            }
            g.blitSprite(menu_.data(9) != 0 ? "container/crafter/powered_redstone" : "container/crafter/unpowered_redstone", leftPos_ + 97, topPos_ + 35, 16, 16);
            break;
        }
        case RemoteMenuKind::Hopper: picture("gui/container/hopper.png"); break;
        case RemoteMenuKind::Crafting: picture("gui/container/crafting_table.png"); break;
        case RemoteMenuKind::BrewingStand: {  // BrewingStandScreen: the blaze powder left, the brew's arrow and the bubbles
            picture("gui/container/brewing_stand.png");
            const int fuel = std::clamp((18 * menu_.data(1) + 20 - 1) / 20, 0, 18);
            if (fuel > 0) {
                g.pushScissor(leftPos_ + 60, topPos_ + 44, leftPos_ + 60 + fuel, topPos_ + 48);
                g.blitSprite("container/brewing_stand/fuel_length", leftPos_ + 60, topPos_ + 44, 18, 4);
                g.popScissor();
            }
            const int brew = menu_.data(0);
            if (brew > 0) {
                const int arrow = static_cast<int>(28.0f * (1.0f - static_cast<float>(brew) / 400.0f));
                if (arrow > 0) {
                    g.pushScissor(leftPos_ + 97, topPos_ + 16, leftPos_ + 106, topPos_ + 16 + arrow);
                    g.blitSprite("container/brewing_stand/brew_progress", leftPos_ + 97, topPos_ + 16, 9, 28);
                    g.popScissor();
                }
                static constexpr int kBubbles[] = {29, 24, 20, 16, 11, 6, 0};
                const int bubbles = kBubbles[brew / 2 % 7];
                if (bubbles > 0) {
                    g.pushScissor(leftPos_ + 63, topPos_ + 14 + 29 - bubbles, leftPos_ + 75, topPos_ + 14 + 29);
                    g.blitSprite("container/brewing_stand/bubbles", leftPos_ + 63, topPos_ + 14, 12, 29);
                    g.popScissor();
                }
            }
            break;
        }
        case RemoteMenuKind::Grindstone:
            picture("gui/container/grindstone.png");
            if (menu_.stationError()) g.blitSprite("container/grindstone/error", leftPos_ + 92, topPos_ + 31, 28, 21);
            break;
        case RemoteMenuKind::Smithing:
            picture("gui/container/smithing.png");
            lowHammer("gui/container/smithing.png", 6, 10);
            drawSmithing(g);
            if (menu_.stationError()) g.blitSprite("container/smithing/error", leftPos_ + 65, topPos_ + 46, 28, 21);
            break;
        case RemoteMenuKind::Stonecutter:
            if (lceStrip()) drawStripPanel(g);
            else if (filling()) drawCutGround(g);
            else picture("gui/container/stonecutter.png");
            drawCuts(g, mouseX, mouseY);
            break;
        case RemoteMenuKind::Loom:
            if (lceStrip()) drawStripPanel(g);
            else if (filling()) drawCutGround(g);
            else picture("gui/container/loom.png");
            drawLoom(g, mouseX, mouseY);
            break;
        case RemoteMenuKind::Cartography: {  // CartographyTableScreen.renderBg / renderResultingMap
            picture("gui/container/cartography_table.png");
            const ItemStack& map = menu_.slot(0).getItem();
            const std::string extra = menu_.slot(1).hasItem() ? menu_.slot(1).getItem().type().name : std::string();
            const MapData* data = session().mapDataOf(map);
            const bool locked = data != nullptr && data->locked;
            const bool paper = extra == "paper", copy = extra == "map", glass = extra == "glass_pane";
            if (data != nullptr && ((locked && (paper || glass)) || (paper && data->scale >= 4))) g.blitSprite("container/cartography_table/error", leftPos_ + 35, topPos_ + 31, 28, 21);
            const Texture2D* picture = session().mapPicture(map);
            const auto drawMap = [&](int x, int y, float scale) {
                if (picture != nullptr) g.blit(*picture, x, y, 0.0f, 0.0f, static_cast<int>(128 * scale), static_cast<int>(128 * scale), 128, 128, 128, 128);
            };
            if (data == nullptr) break;
            const int i = leftPos_, j = topPos_;
            g.pushPose();
            if (filling()) g.pose().translate(static_cast<float>(i) + 75.0f, 18.0f).scale(0.75f), g.pose().translate(static_cast<float>(-i - 67), static_cast<float>(-j - 13));
            if (paper && !locked && data->scale < 4) {
                g.blitSprite("container/cartography_table/scaled_map", i + 67, j + 13, 66, 66);
                drawMap(i + 85, j + 31, 0.226f);
            } else if (copy) {
                g.blitSprite("container/cartography_table/duplicated_map", i + 67 + 16, j + 13, 50, 66);
                drawMap(i + 86, j + 16, 0.34f);
                g.blitSprite("container/cartography_table/duplicated_map", i + 67, j + 13 + 16, 50, 66);
                drawMap(i + 70, j + 32, 0.34f);
            } else {
                g.blitSprite("container/cartography_table/map", i + 67, j + 13, 66, 66);
                drawMap(i + 71, j + 17, 0.45f);
                if (glass && !locked) g.blitSprite("container/cartography_table/locked", i + 118, j + 60, 10, 14);
            }
            g.popPose();
            break;
        }
        case RemoteMenuKind::Merchant: {
            g.blit(g.textures().get("gui/container/villager.png"), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 512, 256);
            drawTrades(g, mouseX, mouseY);
            break;
        }
        case RemoteMenuKind::Anvil: {
            picture("gui/container/anvil.png");
            lowHammer("gui/container/anvil.png", 17, 17);
            const bool hasFirst = menu_.slot(0).hasItem();
            if (consoleStyle) consoleField(g, leftPos_ + 60, topPos_ + 21, filling() ? 104 : 108, 14, rename_ != nullptr && rename_->focused);
            else g.blitSprite(hasFirst ? "container/anvil/text_field" : "container/anvil/text_field_disabled", leftPos_ + 59, topPos_ + 20, 110, 16);
            if ((hasFirst || menu_.slot(1).hasItem()) && !menu_.slot(2).hasItem()) g.blitSprite("container/anvil/error", leftPos_ + 99, topPos_ + 45, 28, 21);  // nothing can be made of these
            break;
        }
        case RemoteMenuKind::Enchanting: {
            picture("gui/container/enchanting_table.png");
            if (consoleStyle) drawEnchantBook(g);
            if (filling()) g.pushScissor(0, 0, width_, topPos_ + kSecondRows - 1);  // (the rows are a little closer than they are high)
            for (int i = 0; i < 3; ++i) {  // EnchantmentScreen: a button for each offer: its level icon and what it costs in levels
                const int cost = menu_.data(i);
                const int bx = enchantRow(i).x, by = enchantRow(i).y;
                if (cost <= 0) {
                    g.blitSprite("container/enchanting_table/enchantment_slot_disabled", bx, by, 108, 19);
                    continue;
                }
                const bool can = canEnchant(i);
                const bool over = enchantButtonAt(mouseX, mouseY) == i;
                g.blitSprite(!can ? "container/enchanting_table/enchantment_slot_disabled" : over ? "container/enchanting_table/enchantment_slot_highlighted" : "container/enchanting_table/enchantment_slot", bx, by, 108, 19);
                g.blitSprite(std::string("container/enchanting_table/level_") + std::to_string(i + 1) + (can ? "" : "_disabled"), bx + 1, by + 1, 16, 16);
                const std::string number = std::to_string(cost);
                // EnchantmentNames.getRandomName: three or four of its words (the seed is the player's enchantment seed, the three rows drawn in
                // turn from it), in the alt font, wrapped to the room left beside the cost; dark brown, pale yellow under the mouse, darker when
                // it cannot be had.
                if (const Font* alt = g.altFont()) {
                    static constexpr const char* kWords[] = {"the", "elder", "scrolls", "klaatu", "berata", "niktu", "xyzzy", "bless", "curse", "light", "darkness", "fire", "air", "earth",
                                                             "water", "hot", "dry", "cold", "wet", "ignite", "snuff", "embiggen", "twist", "shorten", "stretch", "fiddle", "destroy", "imbue",
                                                             "galvanize", "enchant", "free", "limited", "range", "of", "towards", "inside", "sphere", "cube", "self", "other", "ball", "mental",
                                                             "physical", "grow", "shrink", "demon", "elemental", "spirit", "animal", "creature", "beast", "humanoid", "undead", "fresh", "stale",
                                                             "phnglui", "mglwnafh", "cthulhu", "rlyeh", "wgahnagl", "fhtagn", "baguette"};
                    if (i == 0) galacticSeed_ = (static_cast<std::int64_t>(menu_.data(3)) ^ 0x5DEECE66DLL) & ((1LL << 48) - 1);  // (Random.setSeed)
                    const auto next = [this](int bits) {
                        galacticSeed_ = (galacticSeed_ * 0x5DEECE66DLL + 0xBLL) & ((1LL << 48) - 1);
                        return static_cast<int>(galacticSeed_ >> (48 - bits));
                    };
                    const auto nextInt = [&](int n) {
                        if ((n & -n) == n) return static_cast<int>((static_cast<std::int64_t>(n) * next(31)) >> 31);
                        int bits = 0, value = 0;
                        do {
                            bits = next(31);
                            value = bits % n;
                        } while (bits - value + (n - 1) < 0);
                        return value;
                    };
                    const int count = nextInt(2) + 3;
                    std::vector<std::string> words;
                    for (int w = 0; w < count; ++w) words.emplace_back(kWords[nextInt(static_cast<int>(std::size(kWords)))]);
                    const int room = 86 - g.textWidth(number);
                    const std::uint32_t color = !can ? 0xFF342F25u : over ? 0xFFFFFF80u : 0xFF685E4Au;
                    std::string line;
                    int row = 0;
                    for (const std::string& w : words) {  // (drawWordWrap)
                        const std::string tried = line.empty() ? w : line + " " + w;
                        if (!line.empty() && alt->width(tried) > room) {
                            if (row < 2) g.altText(line, static_cast<float>(bx + 20), static_cast<float>(by + 2 + 8 * row), color);
                            ++row;
                            line = w;
                        } else {
                            line = tried;
                        }
                    }
                    if (!line.empty() && row < 2) g.altText(line, static_cast<float>(bx + 20), static_cast<float>(by + 2 + 8 * row), color);
                }
                g.text(number, static_cast<float>(bx + 106 - g.textWidth(number)), static_cast<float>(by + (filling() ? 8 : 9)), can ? 0xFF80FF20u : 0xFF407F10u, /*shadow=*/true);
            }
            if (filling()) g.popScissor();
            break;
        }
        case RemoteMenuKind::Furnace:
        case RemoteMenuKind::BlastFurnace:
        case RemoteMenuKind::Smoker: {
            const char* texture = menu_.kind() == RemoteMenuKind::Furnace ? "gui/container/furnace.png" : menu_.kind() == RemoteMenuKind::BlastFurnace ? "gui/container/blast_furnace.png" : "gui/container/smoker.png";
            const char* sprites = menu_.kind() == RemoteMenuKind::Furnace ? "container/furnace/" : menu_.kind() == RemoteMenuKind::BlastFurnace ? "container/blast_furnace/" : "container/smoker/";
            if (!consoleStyle) picture(texture);
            // AbstractFurnaceScreen: the flame (14 x 14, shrinking from the top as the fuel runs down) and the arrow (24 x 16, filling from the left as the food cooks).
            if (menu_.data(0) > 0) {
                const int total = menu_.data(1) == 0 ? 200 : menu_.data(1);
                const float lit = std::clamp(static_cast<float>(menu_.data(0)) / static_cast<float>(total), 0.0f, 1.0f);
                const int k = static_cast<int>(std::ceil(lit * 13.0f)) + 1;
                g.pushScissor(leftPos_ + cookX() + 56, topPos_ + 36 + 14 - k, leftPos_ + cookX() + 56 + 14, topPos_ + 36 + 14);
                g.blitSprite(std::string(sprites) + "lit_progress", leftPos_ + cookX() + 56, topPos_ + 36, 14, 14);
                g.popScissor();
            }
            const int cookingTotal = menu_.data(3) == 0 ? 200 : menu_.data(3);
            const float burn = std::clamp(static_cast<float>(menu_.data(2)) / static_cast<float>(cookingTotal), 0.0f, 1.0f);
            const int width = static_cast<int>(std::ceil(burn * 24.0f));
            if (width > 0) {
                g.pushScissor(leftPos_ + cookX() + 79, topPos_ + 34, leftPos_ + cookX() + 79 + width, topPos_ + 34 + 16);
                g.blitSprite(std::string(sprites) + "burn_progress", leftPos_ + cookX() + 79, topPos_ + 34, 24, 16);
                g.popScissor();
            }
            break;
        }
    }
}

// MerchantScreen: the list of offers (the thing paid, a second one, an arrow, what is given), the scroller, the villager's level bar and the sign when the chosen offer is used up.
void RemoteContainerScreen::drawTrades(GuiGraphics& g, int mouseX, int mouseY) {
    ItemIcons& icons = session().itemIcons();
    const int total = static_cast<int>(menu_.offers.size());
    std::vector<TooltipLine> tip;
    if (lceTrades()) {
        // red when the player has not got the price (LCE; ponytail: the item alone is compared, not its components)
        const auto have = [&](const ItemStack& want) {
            int n = 0;
            for (int i = 0; i < menu_.slotCount(); ++i) {
                const ItemStack& s = menu_.slot(i).getItem();
                if (i != 2 && !s.isEmpty() && s.item == want.item) n += s.count;
            }
            return n;
        };
        const auto affordable = [&](const net::TradeOffer& offer) {
            const ItemStack a = merchantCostA(offer);
            if (offer.costB.isEmpty()) return have(a) >= a.count;
            if (offer.costB.item == a.item) return have(a) >= a.count + offer.costB.count;
            return have(a) >= a.count && have(offer.costB) >= offer.costB.count;
        };
        constexpr std::uint32_t kRed = 0xFFD23C3Cu;
        for (int i = 0; i < 10 && scrollOff_ + i < total; ++i) {
            const int index = scrollOff_ + i;
            const net::TradeOffer& offer = menu_.offers[static_cast<std::size_t>(index)];
            const int x = leftPos_ + 13 + i * 26, y = topPos_ + 20;
            drawStripCell(g, index, index == selectedTrade_, offer.outOfStock || !affordable(offer), mouseX, mouseY);
            if (tradeRowAt(mouseX, mouseY) == index) tip = itemTooltipLines(offer.result, services_.language, false);
            drawItemStack(g, icons, offer.result, x + 4, y + 4);
        }
        // the chosen offer's price and result, faint and on red, where the slots are still empty (the server fills them when it can)
        if (selectedTrade_ >= 0 && selectedTrade_ < total) {
            const net::TradeOffer& offer = menu_.offers[static_cast<std::size_t>(selectedTrade_)];
            const ItemStack wanted[3] = {merchantCostA(offer), offer.costB, offer.result};
            const std::vector<SlotView>& views = views_;
            for (int i = 0; i < 3; ++i) {
                if (wanted[i].isEmpty() || !menu_.slot(i).getItem().isEmpty()) continue;
                const int sx = leftPos_ + views[static_cast<std::size_t>(i)].x, sy = topPos_ + views[static_cast<std::size_t>(i)].y;
                if (i < 2) g.fill(sx, sy, sx + 16, sy + 16, kRed);
                drawItemStack(g, icons, wanted[i], sx, sy);
                g.fill(sx, sy, sx + 16, sy + 16, 0x70A0A0A0u);
            }
            if (offer.outOfStock) {  // out_of_stock's cross over the arrow (the picture has the panel's grey behind it as well)
                const int cx = leftPos_ + 66, cy = topPos_ + 98;
                for (const int wide : {1, 0})  // the dark edge first, then the red
                    for (int d = -6; d <= 6; ++d)
                        for (const int x : {cx + d, cx - d}) g.fill(x - wide, cy + d, x + 1 + wide, cy + d + 1, wide != 0 ? 0xFF962300u : 0xFFBA370Fu);
                for (const int y : {cy - 7, cy + 7}) g.fill(cx - 7, y, cx - 5, y + 1, 0xFF962300u), g.fill(cx + 6, y, cx + 8, y + 1, 0xFF962300u);
            }
        }
        if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
        return;
    }
    for (int i = 0; i < 7; ++i) {
        const int index = scrollOff_ + i;
        if (index >= total) break;
        const net::TradeOffer& offer = menu_.offers[static_cast<std::size_t>(index)];
        const int x = leftPos_ + 5, y = topPos_ + 18 + i * 20;
        const bool over = tradeRowAt(mouseX, mouseY) == index;
        g.fill(x, y, x + 88, y + 20, index == selectedTrade_ ? 0x60FFFFFFu : over ? 0x40FFFFFFu : 0x18FFFFFFu);
        // the price as the game works it out: the count, a share of it by the demand, and the special price of this player (TradeOffer.getCostA)
        const ItemStack cost = merchantCostA(offer);
        if (cost.count == offer.costA.count) {
            drawItemStack(g, icons, cost, x + 5, y + 2);
        } else {  // MerchantScreen.renderAndDecorateCostA: a changed price shows the old count struck through and the new one beside it
            const std::string was = std::to_string(offer.costA.count), now = std::to_string(cost.count);
            drawItem(g, icons, offer.costA, x + 5, y + 2);
            drawItemDecorations(g, offer.costA, x + 5, y + 2, &was);
            drawItemDecorations(g, cost, x + 5 + 14, y + 2, &now);
            g.blitSprite("container/villager/discount_strikethrough", x + 5 + 7, y + 2 + 12, 9, 2);
        }
        if (!offer.costB.isEmpty()) drawItemStack(g, icons, offer.costB, x + 28, y + 2);
        g.blitSprite(offer.outOfStock ? "container/villager/trade_arrow_out_of_stock" : "container/villager/trade_arrow", x + 52, y + 6, 10, 9);
        drawItemStack(g, icons, offer.result, x + 68, y + 2);
        if (over) {  // what the pointer is on, by name
            const auto named = [&](const ItemStack& s, int ix) {
                if (!s.isEmpty() && mouseX >= ix && mouseX < ix + 16 && mouseY >= y + 2 && mouseY < y + 18) tip.push_back({itemDisplayName(s, services_.language), 0xFFFFFFFFu});
            };
            named(cost, x + 5);
            named(offer.costB, x + 28);
            named(offer.result, x + 68);
        }
    }
    // the scroller: 27 high, a travel of 113 over the list (disabled when it all fits)
    const int extra = total - 6;
    if (extra > 1) {
        const int l = 139 - (27 + (extra - 1) * 139 / extra);
        const int step = 1 + l / extra + 139 / extra;
        int travel = std::min(113, scrollOff_ * step);
        if (scrollOff_ == extra - 1) travel = 113;
        g.blitSprite("container/villager/scroller", leftPos_ + 94, topPos_ + 18 + travel, 6, 27);
    } else {
        g.blitSprite("container/villager/scroller_disabled", leftPos_ + 94, topPos_ + 18, 6, 27);
    }
    // the villager's level bar: from where this level starts to where the next begins
    const int level = menu_.traderLevel;
    if (menu_.showProgress && level >= 1 && level < 5) {
        static const int kMin[] = {0, 10, 70, 150, 250}, kMax[] = {10, 70, 150, 250};
        const int low = kMin[level - 1], high = kMax[level - 1];
        g.blitSprite("container/villager/experience_bar_background", leftPos_ + 136, topPos_ + 16, 102, 5);
        if (menu_.traderXp >= low) {
            const int width = std::min(100, static_cast<int>(std::floor(100.0f / static_cast<float>(high - low) * static_cast<float>(menu_.traderXp - low)))) + 1;
            g.pushScissor(leftPos_ + 136, topPos_ + 16, leftPos_ + 136 + width, topPos_ + 21);
            g.blitSprite("container/villager/experience_bar_current", leftPos_ + 136, topPos_ + 16, 102, 5);
            g.popScissor();
        }
    }
    if (selectedTrade_ >= 0 && selectedTrade_ < total && menu_.offers[static_cast<std::size_t>(selectedTrade_)].outOfStock) g.blitSprite("container/villager/out_of_stock", leftPos_ + 186, topPos_ + 35, 28, 21);
    if (!tip.empty()) g.setItemTooltip(tip, mouseX, mouseY);
}

void RemoteContainerScreen::drawLabels(GuiGraphics& g, int mouseX, int mouseY) {
    if (chestPitch_ != 0) return;
    if (menu_.kind() == RemoteMenuKind::Beacon) {  // BeaconScreen: "Primary Power" and "Secondary Power" over their buttons (no title, no "Inventory")
        const std::string first = text("block.minecraft.beacon.primary"), second = text("block.minecraft.beacon.secondary");
        const int ax = consoleStyle ? 60 : 62, bx = consoleStyle ? 171 : 169;
        const std::uint32_t color = consoleStyle ? kLabelColor : 0xFFE0E0E0u;
        g.text(first, static_cast<float>(leftPos_ + ax - g.textWidth(first) / 2), static_cast<float>(topPos_ + 10), color, /*shadow=*/!consoleStyle);
        g.text(second, static_cast<float>(leftPos_ + bx - g.textWidth(second) / 2), static_cast<float>(topPos_ + 10), color, /*shadow=*/!consoleStyle);
        return;
    }
    if (lceStrip()) {  // the name (with its level) over the row, "Inventory" over its box, the result's name over the price
        std::string title = title_;
        if (menu_.showProgress && menu_.traderLevel >= 1 && menu_.traderLevel <= 5) title = formatText(text("merchant.title"), {title_, text("merchant.level." + std::to_string(menu_.traderLevel))});
        g.textIn(title, static_cast<float>(leftPos_ + 10), static_cast<float>(topPos_ + 7), imageWidth_ - 20, kLabelColor, mouseY < topPos_ + 20, /*shadow=*/false, /*centred=*/true);
        const std::string inventory = text("container.inventory");
        g.text(inventory, static_cast<float>(leftPos_ + 112 + (imageWidth_ - 118) / 2 - g.textWidth(inventory) / 2), static_cast<float>(topPos_ + 54), kLabelColor, /*shadow=*/false);
        const ItemStack* made = &menu_.slot(menu_.slotCount() - 37).getItem();
        if (made->isEmpty() && selectedTrade_ >= 0 && selectedTrade_ < static_cast<int>(menu_.offers.size())) made = &menu_.offers[static_cast<std::size_t>(selectedTrade_)].result;
        if (made->isEmpty()) return;
        g.textIn(itemDisplayName(*made, services_.language), static_cast<float>(leftPos_ + 9), static_cast<float>(topPos_ + 54), 96, kLabelColor, /*pointed=*/true, /*shadow=*/false, /*centred=*/true);
        return;
    }
    if (menu_.kind() == RemoteMenuKind::Merchant) {  // the villager's name (with its level) over the slots, "Trades" over the list, "Inventory" in its place
        std::string title = title_;
        if (menu_.showProgress && menu_.traderLevel >= 1 && menu_.traderLevel <= 5) title = formatText(text("merchant.title"), {title_, text("merchant.level." + std::to_string(menu_.traderLevel))});
        g.text(title, static_cast<float>(leftPos_ + 49 + imageWidth_ / 2 - g.textWidth(title) / 2), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
        const std::string trades = text("merchant.trades");
        g.text(trades, static_cast<float>(leftPos_ + 5 - g.textWidth(trades) / 2 + 48), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
        g.text(text("container.inventory"), static_cast<float>(leftPos_ + 107), static_cast<float>(topPos_ + imageHeight_ - 94), kLabelColor, /*shadow=*/false);
        return;
    }
    if (menu_.kind() == RemoteMenuKind::Anvil) {  // AnvilScreen: the cost, in green, or red when it cannot be paid or is too much
        const int cost = menu_.data(0);
        if (cost > 0) {
            std::uint32_t color = 0xFF80FF20u;
            std::string label = formatText(text("container.repair.cost"), {std::to_string(cost)});
            bool show = true;
            if (cost >= 40 && !menu_.player().infiniteMaterials) {
                label = text("container.repair.expensive");
                color = 0xFFFF6060u;
            } else if (!menu_.slot(2).hasItem()) {
                show = false;
            } else if (!menu_.slot(2).mayPickup(menu_.player())) {
                color = 0xFFFF6060u;
            }
            if (show && filling()) {
                tell(g, {{label, color}}, mouseX, mouseY);
            } else if (show) {
                const int x = imageWidth_ - 8 - g.textWidth(label) - 2;
                if (!consoleStyle) g.fill(leftPos_ + x - 2, topPos_ + 67, leftPos_ + imageWidth_ - 8, topPos_ + 79, 0x4F000000u);
                g.text(label, static_cast<float>(leftPos_ + x), static_cast<float>(topPos_ + 69), color, /*shadow=*/true);
            }
        }
    }
    if (menu_.kind() == RemoteMenuKind::Enchanting) {  // the clue of an offer, its cost in lapis and levels, when the pointer is on it
        const int which = enchantButtonAt(mouseX, mouseY);
        if (which >= 0 && menu_.data(which) > 0) {
            std::vector<TooltipLine> lines;
            const int enchantment = menu_.data(4 + which), level = menu_.data(7 + which);
            if (enchantment >= 0 && enchantmentName) {
                lines.push_back({formatText(text("container.enchant.clue"), {enchantmentName(enchantment, level)}), 0xFFFFFFFFu});
            }
            if (!menu_.player().infiniteMaterials) {
                const int cost = menu_.data(which), lapis = menu_.slot(1).getItem().isEmpty() ? 0 : menu_.slot(1).getItem().count;
                const int need = which + 1;
                lines.push_back({need == 1 ? text("container.enchant.lapis.one") : formatText(text("container.enchant.lapis.many"), {std::to_string(need)}), lapis >= need ? 0xFFAAAAAAu : 0xFFFF5555u});
                lines.push_back({need == 1 ? text("container.enchant.level.one") : formatText(text("container.enchant.level.many"), {std::to_string(need)}), 0xFFAAAAAAu});
                if (menu_.experienceLevel && menu_.experienceLevel() < cost) lines.push_back({formatText(text("container.enchant.level.requirement"), {std::to_string(cost)}), 0xFFFF5555u});
            }
            if (!lines.empty()) tell(g, lines, mouseX, mouseY);
        }
    }
    if (menu_.kind() == RemoteMenuKind::Smithing) {  // (SmithingScreen.extractOnboardingTooltips: what an empty slot takes)
        const SlotView* over = hovered();
        const int at = over != nullptr && !over->slot->hasItem() ? over->slot->index : 3;
        const std::string_view with = smithingTemplate();
        if (at == 0) {
            tell(g, {{text("container.upgrade.missing_template_tooltip"), 0xFFFFFFFFu}}, mouseX, mouseY);
        } else if (at < 3 && !with.empty()) {
            tell(g, {{text(std::string("item.minecraft.smithing_template.") + std::string(with) + (at == 1 ? ".base_slot_description" : ".additions_slot_description")), 0xFFFFFFFFu}}, mouseX, mouseY);
        }
    }
    if (menu_.kind() == RemoteMenuKind::Crafter && menu_.carried().isEmpty()) {
        const SlotView* over = hovered();
        if (over != nullptr && over->slot->index < 9 && !over->slot->hasItem() && menu_.data(over->slot->index) == 0) {
            tell(g, {{text("gui.togglable_slot"), 0xFFFFFFFFu}}, mouseX, mouseY);
        }
    }
    if (filling()) return;  // (the name is on the first screen)
    const bool centered = (!consoleStyle || (menu_.kind() != RemoteMenuKind::Furnace && menu_.kind() != RemoteMenuKind::BlastFurnace && menu_.kind() != RemoteMenuKind::Smoker)) && (menu_.kind() == RemoteMenuKind::Hopper ? consoleStyle : menu_.kind() == RemoteMenuKind::Dispenser || menu_.kind() == RemoteMenuKind::Crafter || menu_.kind() == RemoteMenuKind::BrewingStand || menu_.kind() == RemoteMenuKind::Furnace || menu_.kind() == RemoteMenuKind::BlastFurnace ||
                          menu_.kind() == RemoteMenuKind::Smoker);  // (LCE: the furnaces' at the left, the hopper's in the middle)
    const int titleX = menu_.kind() == RemoteMenuKind::Anvil ? 60 : menu_.kind() == RemoteMenuKind::Smithing ? 44 : centered ? std::max(8, (imageWidth_ - g.textWidth(title_)) / 2) : 8;  // (the anvil's title is beside its hammer)
    const int titleY = menu_.kind() == RemoteMenuKind::Stonecutter ? 5 : menu_.kind() == RemoteMenuKind::Smithing ? 15 : 6;  // (StonecutterScreen: --titleLabelY; SmithingScreen 44, 15)
    g.textIn(title_, static_cast<float>(leftPos_ + titleX), static_cast<float>(topPos_ + titleY), imageWidth_ - 8 - titleX, kLabelColor,
             mouseX >= leftPos_ && mouseX < leftPos_ + imageWidth_ && mouseY >= topPos_ && mouseY < topPos_ + titleY + 10, /*shadow=*/false);  // (a chest's own name can be long)
    const std::string inventory = text("container.inventory");
    g.text(inventory, static_cast<float>(leftPos_ + 8), static_cast<float>(topPos_ + imageHeight_ - 94), kLabelColor, /*shadow=*/false);
}

// EnchantmentScreen's book over the two slots, open while there is something to enchant. ponytail: flat from the model's picture, not the turning model.
void RemoteContainerScreen::drawEnchantBook(GuiGraphics& g) {
    const Texture2D& t = g.textures().get("entity/enchantment/enchanting_table_book.png");
    const int x = leftPos_ + 33, y = topPos_ + (filling() ? 18 : 17);  // (the spine)
    if (!menu_.slot(0).hasItem()) return g.blit(t, x - 9, y + 1, 0.0f, 0.0f, 18, 26, 6, 10, 64, 32);
    g.blit(t, x - 18, y, 0.0f, 0.0f, 18, 26, 6, 10, 64, 32);
    g.blit(t, x, y, 16.0f, 0.0f, 18, 26, 6, 10, 64, 32);
    g.blit(t, x - 15, y + 2, 1.0f, 11.0f, 15, 21, 5, 8, 64, 32);
    g.blit(t, x, y + 2, 13.0f, 11.0f, 15, 21, 5, 8, 64, 32);
}

std::string_view RemoteContainerScreen::smithingTemplate() const {
    const ItemStack& s = menu_.slot(0).getItem();
    if (s.isEmpty()) return {};
    return s.type().name == "netherite_upgrade_smithing_template" ? "netherite_upgrade" : s.type().name.ends_with("_armor_trim_smithing_template") ? "armor_trim" : "";
}

// SmithingScreen: the stand with what is made, and in the empty slots pictures of what they take, a new one every 30 ticks fading in over 4.
void RemoteContainerScreen::drawSmithing(GuiGraphics& g) {
    static const std::vector<const char*> kTemplates = {"smithing_template_armor_trim", "smithing_template_netherite_upgrade"};
    static const std::vector<const char*> kUpgraded = {"helmet", "sword", "chestplate", "pickaxe", "leggings", "axe", "boots", "hoe", "shovel", "nautilus_armor", "spear"};
    static const std::vector<const char*> kTrimmed = {"helmet", "chestplate", "leggings", "boots"};
    static const std::vector<const char*> kIngot = {"ingot"};
    static const std::vector<const char*> kTrims = {"ingot", "redstone_dust", "lapis_lazuli", "quartz", "diamond", "emerald", "amethyst_shard"};
    const std::string_view with = smithingTemplate();
    const std::vector<const char*>* lists[3] = {&kTemplates, with.empty() ? nullptr : with == "armor_trim" ? &kTrimmed : &kUpgraded, with.empty() ? nullptr : with == "armor_trim" ? &kTrims : &kIngot};
    const double age = services_.session != nullptr ? services_.session->ageTicks() : 0.0;
    if (smithingSince_ < 0.0) smithingSince_ = age;
    const double open = age - smithingSince_;
    const int turn = static_cast<int>(open / 30.0);
    for (int i = 0; i < 3; ++i) {
        SmithingIcons& icons = smithingIcons_[static_cast<std::size_t>(i)];
        if (icons.list != lists[i]) icons = {lists[i], turn};
        if (icons.list == nullptr || menu_.slot(i).hasItem()) continue;
        const int n = static_cast<int>(icons.list->size());
        const float alpha = n > 1 && turn > 0 ? std::min(static_cast<float>(std::fmod(open, 30.0)) / 4.0f, 1.0f) : 1.0f;
        const auto draw = [&](int which, float a) {
            if (a <= 0.0f) return;
            g.blitSprite(std::string("container/slot/") + (*icons.list)[static_cast<std::size_t>((which % n + n) % n)], leftPos_ + menu_.slot(i).x, topPos_ + menu_.slot(i).y, 16, 16,
                         static_cast<std::uint32_t>(std::lround(a * 255.0f)) << 24 | 0xFFFFFFu);
        };
        draw(turn - icons.from - 1, 1.0f - alpha);
        draw(turn - icons.from, alpha);
    }
    if (services_.session != nullptr) services_.session->drawSmithingStand(g, leftPos_ + 121, topPos_ + (filling() ? 8 : 20), leftPos_ + 161, topPos_ + (filling() ? 68 : 80), menu_.slot(3).getItem());
}

}  // namespace falcon
