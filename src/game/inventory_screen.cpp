#include "falcon/game/inventory_screen.hpp"

#include "falcon/ui/keyboard_screen.hpp"

#include "falcon/game/crafting_screen.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/util/text_util.hpp"

#include <string>
#include <cstdlib>
#include <GLFW/glfw3.h>

#include <algorithm>

namespace falcon {
namespace {

constexpr std::uint32_t kLabelColor = 0xFF404040u;  // -12566464


}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Survival

InventoryScreen::InventoryScreen(ScreenNavigator& navigator, ScreenServices& services) : ContainerScreen(navigator, services, 176, 166) {
    if (consoleStyle || services.session == nullptr) return;  // (LCE's inventory has no grid; LCE's crafting is its own screen)
    InventoryMenu& m = session().inventoryMenu();
    RecipeBookComponent::Setup book;
    for (int i = InventoryMenu::kCraftStart; i < InventoryMenu::kCraftEnd; ++i) book.grid.push_back(&m.slot(i));
    book.gridWidth = book.gridHeight = 2;
    book.result = &m.slot(InventoryMenu::kResult);
    book.buttonX = 104;
    book.buttonY = -22;
    addRecipeBook(std::move(book));
}

ContainerMenu& InventoryScreen::menu() { return session().inventoryMenu(); }

constexpr int kConsoleWornShift = 37;  // (LCE: with no crafting grid, the armour, the player and the other hand stand in the middle)

std::vector<SlotView> InventoryScreen::slotViews() {
    std::vector<SlotView> views;
    InventoryMenu& m = session().inventoryMenu();
    for (int i = 0; i < m.slotCount(); ++i) {
        if (consoleStyle && i < InventoryMenu::kCraftEnd) continue;  // (LCE's inventory has no crafting grid: crafting is its own screen)
        const bool worn = m.slot(i).y < 84;  // (the armour and the other hand)
        if (worn && filling()) {  // (in a row beside the player)
            const int at = i == InventoryMenu::kOffhandSlot ? 5 : i - InventoryMenu::kArmorStart;
            views.push_back({&m.slot(i), 43 + at * kSecondPitch, 23});
            continue;
        }
        views.push_back({&m.slot(i), m.slot(i).x + (consoleStyle && worn ? kConsoleWornShift : 0), m.slot(i).y});
    }
    return views;
}

// (the rows further up than in a container's window: the tabs are under them, and the player is on the first screen)
void InventoryScreen::settle(std::vector<SlotView>& views) const {
    ContainerScreen::settle(views);
    for (SlotView& v : views)
        if (v.y >= kSecondRows) v.y -= kSecondRows - 45;
}

bool InventoryScreen::drawAbove(GuiGraphics& g, int width, int top, int bottom) {
    const int half = 60;
    const float scale = static_cast<float>(bottom - top) / 2.1f;
    if (scale >= 24.0f) session().drawPlayerPreview(g, width / 2 - half, top, width / 2 + half, bottom, scale, static_cast<float>(width / 2 + 24), static_cast<float>(top + 20));
    session().drawInventoryEffects(g, width - 58, top, width - 2, bottom);
    return true;
}

void InventoryScreen::openCrafting(int category) {
    ScreenNavigator& navigator = navigator_;
    ScreenServices& services = services_;
    navigator.playButtonClick();
    onClose();
    auto screen = std::make_unique<CraftingScreen>(navigator, services, 2);
    screen->openAt(category);
    navigator.push(std::move(screen));
}

bool InventoryScreen::mouseClicked(double x, double y, int button) {
    for (int c = 0; filling() && c < CraftingScreen::kCategories; ++c)
        if (CraftingScreen::secondTab(c).contains(x, y)) return openCrafting(c), true;
    return ContainerScreen::mouseClicked(x, y, button);
}

bool InventoryScreen::keyPressed(int key, int mods) {
    if (filling() && key == GLFW_KEY_TAB) return openCrafting((mods & GLFW_MOD_SHIFT) != 0 ? CraftingScreen::kCategories - 1 : 0), true;
    return ContainerScreen::keyPressed(key, mods);
}

void InventoryScreen::addNavTargets(std::vector<NavTarget>& out) {
    ContainerScreen::addNavTargets(out);
    for (int c = 0; filling() && c < CraftingScreen::kCategories; ++c) out.push_back({CraftingScreen::secondTab(c)});
}

void InventoryScreen::drawBackground(GuiGraphics& g, int mouseX, int mouseY) {
    if (filling()) {
        consoleGround(g, width_, height_);
        for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
        return CraftingScreen::drawSecondTabs(g, session().itemIcons(), CraftingScreen::kCategories);
    }
    const int shift = consoleStyle ? kConsoleWornShift : 0;
    if (consoleStyle) {
        consolePanel(g, leftPos_, topPos_, imageWidth_, imageHeight_);
        for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
        consoleWell(g, leftPos_ + 25 + shift, topPos_ + 7, 51, 72);
        g.fill(leftPos_ + 26 + shift, topPos_ + 8, leftPos_ + 75 + shift, topPos_ + 78, 0xFF000000u);
    } else {
        g.blit(g.textures().get("gui/container/inventory.png"), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 256, 256);
    }
    session().drawPlayerPreview(g, leftPos_ + 26 + shift, topPos_ + 8, leftPos_ + 75 + shift, topPos_ + 78, 30.0f, static_cast<float>(mouseX), static_cast<float>(mouseY));  // InventoryScreen: box (26, 8)-(75, 78), scale 30
}

void InventoryScreen::drawLabels(GuiGraphics& g, int, int) {
    if (!filling()) session().drawInventoryEffects(g, leftPos_ + imageWidth_ + 2, topPos_, width_, topPos_ + imageHeight_);
    if (consoleStyle) return;  // (LCE: no crafting grid, so no "Crafting")
    g.text(text("container.crafting"), static_cast<float>(leftPos_ + 97), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
}

// ---------------------------------------------------------------------------------------------------------------
// Creative

namespace {
constexpr int kConsoleBarY = 17 - kConsoleScrollArrow, kConsoleBarHeight = 91 + 2 * kConsoleScrollArrow;  // (the groove as high as the rows of slots)
constexpr Rect kSecondBar{142, 18, 17, 68};  // (the scroll bar on a second screen, and the height of its thumb)
constexpr int kSecondThumb = 22;
constexpr int kConsoleTabs = 8;  // LCE's categories, side by side over the panel
std::string g_lastTab = "minecraft:building_blocks";  // CreativeModeInventoryScreen.selectedTab: the tab stays when the screen is closed
}

CreativeScreen::CreativeScreen(ScreenNavigator& navigator, ScreenServices& services) : ContainerScreen(navigator, services, consoleStyle ? 216 : 195, 136) {
    tabs_ = currentCreativeTabs();
    if (!tabs_) tabs_ = CreativeTabs::makeMinimal(itemRegistry());
    if (consoleStyle) tabs_ = CreativeTabs::consoleCategories(std::move(tabs_), itemRegistry());  // (made as the screen opens: no memory for it while playing)
    logic_ = std::make_unique<CreativeInventory>(session().inventoryMenu(), session().inventoryMenu().player(), *tabs_);
    logic_->savedHotbars = [this] { return session().savedHotbarItems(); };
    if (const CreativeTab* last = tabs_->find(g_lastTab); last != nullptr && shown(*last)) logic_->selectTab(*last);
}

void CreativeScreen::init() { ContainerScreen::init(); }

ContainerMenu& CreativeScreen::menu() { return logic_->activeMenu(); }

std::vector<SlotView> CreativeScreen::slotViews() { return logic_->slotViews(); }

void CreativeScreen::settle(std::vector<SlotView>& views) const {
    ContainerScreen::settle(views);
    const bool own = logic_->isInventoryTab();
    int worn = 0;
    for (std::size_t i = 0; i < views.size(); ++i) {
        SlotView& v = views[i];
        const int n = static_cast<int>(i), left = 4 - kSecondShift;
        if (!own && n < logic_->picker().paletteSlots()) v.x = left + n % logic_->picker().columns() * kSecondPitch, v.y = 18 + n / logic_->picker().columns() * kSecondPitch;
        else if (own && v.y >= kSecondRows && v.slot != &logic_->trashSlot() && v.slot->slot >= 9 && v.slot->slot < 36) v.y -= kSecondRows - 18 - kSecondPitch;
        else if (own && (v.slot == &logic_->trashSlot() || v.slot->slot >= 36)) v.x = left + (v.slot == &logic_->trashSlot() ? 8 : worn++) * kSecondPitch, v.y = 18;
    }
}

Rect CreativeScreen::tabCell(const CreativeTab& tab) const {
    return {-kSecondShift + std::clamp(tab.column, 0, kConsoleTabs - 1) * 20, tab.top ? 87 : 104, 20, tab.top ? 17 : 16};
}
Rect CreativeScreen::searchBox() const { return filling() ? Rect{49, 105, 98, 14} : Rect{28, 3, 160, 13}; }

std::string CreativeScreen::tabName(const CreativeTab& tab) const {
    if (!tab.translationKey.empty()) return services_.language.get(tab.translationKey);
    return tab.title;
}

int CreativeScreen::tabHeight() const { return consoleStyle ? std::clamp((height_ - imageHeight_) / 2, 19, 22) : 28; }
int CreativeScreen::tabX(const CreativeTab& tab) const { return consoleStyle ? imageWidth_ * std::clamp(tab.column, 0, kConsoleTabs - 1) / kConsoleTabs : tab.alignedRight() ? imageWidth_ - 27 * (7 - tab.column) + 1 : 27 * tab.column; }
int CreativeScreen::tabY(const CreativeTab& tab) const { return tab.top ? -(tabHeight() + 4) : imageHeight_; }

bool CreativeScreen::shown(const CreativeTab& tab) const { return tab.visible || (tab.id == "minecraft:op_blocks" && services_.options.operatorItemsTab); }

bool CreativeScreen::tabHit(const CreativeTab& tab, double x, double y) const {
    if (filling()) return tabCell(tab).contains(x, y);
    const int tx = tabX(tab), ty = tabY(tab);
    return x >= tx && x <= tx + 26 && y >= ty && y <= ty + tabHeight() + 4;
}

bool CreativeScreen::hasClickedOutside(double x, double y) const {
    const bool outside = ContainerScreen::hasClickedOutside(x, y);
    if (!outside) return false;
    for (const CreativeTab& tab : tabs_->tabs()) {
        if (shown(tab) && tabHit(tab, x - leftPos_, y - topPos_)) return false;
    }
    return true;
}

bool CreativeScreen::insideScrollbar(double x, double y) const {
    if (filling()) return kSecondBar.contains(x, y) && logic_->tab().canScroll();
    const int left = leftPos_ + scrollbarX() - 1, top = topPos_ + (consoleStyle ? kConsoleBarY : 18);
    return x >= left && y >= top && x < left + 14 && y < top + (consoleStyle ? kConsoleBarHeight : 112) && logic_->tab().canScroll();
}

int CreativeScreen::scrollbarX() const { return consoleStyle ? 197 : 176; }

void CreativeScreen::scrollTo(double mouseY) {
    if (filling()) return logic_->setScroll(static_cast<float>((mouseY - kSecondBar.y - kSecondThumb / 2.0) / (kSecondBar.height - kSecondThumb)));
    const int top = topPos_ + (consoleStyle ? kConsoleBarY + kConsoleScrollArrow : 18);
    const int bottom = top + (consoleStyle ? kConsoleBarHeight - 2 * kConsoleScrollArrow : 112);
    const float thumb = consoleStyle ? static_cast<float>(kConsoleScrollThumb) : 15.0f;
    const float offs = (static_cast<float>(mouseY) - static_cast<float>(top) - thumb / 2.0f) / (static_cast<float>(bottom - top) - thumb);
    logic_->setScroll(offs);
}

void CreativeScreen::drawTab(GuiGraphics& g, const CreativeTab& tab, int mouseX, int mouseY) {
    const bool selected = &tab == &logic_->tab();
    const int left = leftPos_ + tabX(tab);
    const int top = tab.top ? topPos_ - 28 : topPos_ + imageHeight_ - 4;
    const std::string sprite = std::string("container/creative_inventory/tab_") + (tab.top ? "top_" : "bottom_") + (selected ? "selected_" : "unselected_") +
                               std::to_string(std::clamp(tab.column, 0, 6) + 1);
    g.blitSprite(sprite, left, top, 26, 32);
    drawItem(g, session().itemIcons(), tab.icon, left + 5, top + 8 + (tab.top ? 1 : -1));
    // The name of the tab beside the cursor (isHovering(tabX + 3, tabY + 3, 21, 27)).
    const int hx = tabX(tab) + 3, hy = tabY(tab) + 3;
    const double px = mouseX - leftPos_, py = mouseY - topPos_;
    if (px >= hx && px < hx + 21 && py >= hy && py < hy + 27) g.setItemTooltip({{tabName(tab), kWhite}}, mouseX, mouseY);
}

void CreativeScreen::drawBackground(GuiGraphics& g, int mouseX, int mouseY) {
    const CreativeTab& selected = logic_->tab();
    // The pictures of the tabs, then of the items on screen and the next rows are made in the background, so that scrolling and
    // opening a tab do not stop the game while the files of a few dozen items are read.
    ItemIcons& icons = session().itemIcons();
    for (const CreativeTab& tab : tabs_->tabs()) icons.prefetch(tab.icon);
    if (!logic_->isInventoryTab()) {
        const std::vector<ItemStack>& items = logic_->picker().items();
        const int first = std::max(0, logic_->picker().firstRow() - 2) * logic_->picker().columns();
        const int last = std::min(static_cast<int>(items.size()), (logic_->picker().firstRow() + 5 + 5) * logic_->picker().columns());
        for (int i = first; i < last; ++i) icons.prefetch(items[static_cast<std::size_t>(i)]);
    }
    if (filling()) {
        consoleGround(g, width_, height_);
        for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
        for (const CreativeTab& tab : tabs_->tabs()) {
            if (!shown(tab)) continue;
            const Rect r = tabCell(tab);
            const int x = leftPos_ + r.x, y = topPos_ + r.y;
            const bool open = &tab == &selected;
            consoleCell(g, {x, y, r.width, r.height}, open ? 1 : 0);
            drawMenuPicture(g, icons, tab.picture, tab.icon, x + 2, y + (r.height - 16) / 2);
        }
        if (selected.type == CreativeTabType::Search) {
            const Rect r = searchBox();
            const std::string shownText = logic_->searchText() + (static_cast<long long>(nowMillis() / 500.0) % 2 == 0 ? "_" : "");
            g.fill(leftPos_ + r.x, topPos_ + r.y, leftPos_ + r.x + r.width, topPos_ + r.y + r.height, 0xFF2B2B2Bu);
            g.text(shownText, static_cast<float>(leftPos_ + r.x + 4), static_cast<float>(topPos_ + r.y + 3), kWhite);
        }
        if (selected.canScroll()) {
            const int thumb = kSecondBar.y + static_cast<int>(logic_->scrollOffs() * static_cast<float>(kSecondBar.height - kSecondThumb));
            consoleWideBar(g, kSecondBar.x, kSecondBar.y, kSecondBar.width, kSecondBar.height, logic_->canScroll() ? thumb : kSecondBar.y, logic_->canScroll() ? kSecondThumb : kSecondBar.height);
        }
        return;
    }
    if (consoleStyle) {  // LCE's look: the panel, the game's slot squares drawn, and plain icon tabs (the open one joins the panel)
        const Rect panel{leftPos_, topPos_, imageWidth_, imageHeight_};
        const auto drawConsoleTab = [&](const CreativeTab& tab) {
            const bool open = &tab == &selected;
            const int depth = tabHeight();
            Rect r = consoleTabRect(panel, kConsoleTabs, std::clamp(tab.column, 0, kConsoleTabs - 1), depth);
            if (!tab.top) r.y = panel.y + panel.height;
            consoleTab(g, r, panel, open, tab.top ? TabSide::Top : TabSide::Bottom);
            drawMenuPicture(g, icons, tab.picture, tab.icon, r.x + r.width / 2 - 8, r.y + (depth - 16) / 2 + (tab.top ? (open ? 1 : 2) : (open ? -1 : -2)));
        };
        consolePanel(g, leftPos_, topPos_, imageWidth_, imageHeight_);
        for (const CreativeTab& tab : tabs_->tabs()) {
            if (shown(tab)) drawConsoleTab(tab);
        }
        for (const SlotView& v : views_) consoleSlot(g, leftPos_ + v.x - 1, topPos_ + v.y - 1);
        if (selected.type == CreativeTabType::Search) {
            const std::string& text = logic_->searchText();
            g.fill(leftPos_ + 28, topPos_ + 3, leftPos_ + 188, topPos_ + 16, 0xFF2B2B2Bu);
            g.fill(leftPos_ + 29, topPos_ + 4, leftPos_ + 187, topPos_ + 15, 0xFF6B6B6Bu);
            g.text(static_cast<long long>(nowMillis() / 500.0) % 2 == 0 ? text + "_" : text, static_cast<float>(leftPos_ + 32), static_cast<float>(topPos_ + 6), kWhite);
        }
        if (selected.canScroll()) {
            consoleScrollbar(g, leftPos_ + scrollbarX(), topPos_ + kConsoleBarY, kConsoleBarHeight, logic_->scrollOffs(), logic_->canScroll());
        }
        if (selected.type == CreativeTabType::Inventory) {
            session().drawPlayerPreview(g, leftPos_ + 82, topPos_ + 6, leftPos_ + 114, topPos_ + 49, 20.0f, static_cast<float>(mouseX), static_cast<float>(mouseY));
        }
        return;
    }
    // The tabs that are not open go behind the window, the open one in front of it.
    for (const CreativeTab& tab : tabs_->tabs()) {
        if (shown(tab) && &tab != &selected) drawTab(g, tab, mouseX, mouseY);
    }
    const char* texture = selected.type == CreativeTabType::Search ? "tab_item_search.png" : selected.type == CreativeTabType::Inventory ? "tab_inventory.png" : "tab_items.png";
    g.blit(g.textures().get(std::string("gui/container/creative_inventory/") + texture), leftPos_, topPos_, 0.0f, 0.0f, imageWidth_, imageHeight_, 256, 256);
    if (selected.type == CreativeTabType::Search) {
        const std::string& text = logic_->searchText();
        const bool caret = static_cast<long long>(nowMillis() / 500.0) % 2 == 0;
        g.text(caret ? text + "_" : text, static_cast<float>(leftPos_ + 82), static_cast<float>(topPos_ + 6), kWhite);
    }
    if (selected.canScroll()) {
        const int y = topPos_ + 18 + static_cast<int>(77.0f * logic_->scrollOffs());
        g.blitSprite(logic_->canScroll() ? "container/creative_inventory/scroller" : "container/creative_inventory/scroller_disabled", leftPos_ + 175, y, 12, 15);
    }
    drawTab(g, selected, mouseX, mouseY);
    if (selected.type == CreativeTabType::Inventory) {
        session().drawPlayerPreview(g, leftPos_ + 73, topPos_ + 6, leftPos_ + 105, topPos_ + 49, 20.0f, static_cast<float>(mouseX), static_cast<float>(mouseY));  // the creative Survival Inventory tab: box (73, 6)-(105, 49), scale 20
        if (const SlotView* h = hovered(); h != nullptr && h->slot == &logic_->trashSlot()) {
            g.setItemTooltip({{text("inventory.binSlot"), kWhite}}, mouseX, mouseY);
        }
    }
}

void CreativeScreen::drawLabels(GuiGraphics& g, int, int) {
    if (!filling()) session().drawInventoryEffects(g, leftPos_ + imageWidth_ + 2, topPos_, width_, topPos_ + imageHeight_);
    // FALCON_TEST_INVENTORY=2: every visible tab in turn, each scrolled down a row every few frames to its end (a test aid: the icons
    // a player sees flipping through them all).
    static const bool flip = std::getenv("FALCON_TEST_INVENTORY") != nullptr && std::string(std::getenv("FALCON_TEST_INVENTORY")) == "2";
    static int frame = 0;
    static std::size_t flipTab = 0;
    if (flip && ++frame % 8 == 0) {
        if (!logic_->scrollBy(-1.0) || logic_->scrollOffs() >= 1.0f) {
            const auto& tabs = tabs_->tabs();
            for (std::size_t n = 0; n < tabs.size(); ++n) {
                flipTab = (flipTab + 1) % tabs.size();
                if (shown(tabs[flipTab])) break;
            }
            logic_->selectTab(tabs[flipTab]);
        }
    }
    const CreativeTab& tab = logic_->tab();
    if (filling()) {  // (between the small tabs; the search's box is there)
        if (tab.type == CreativeTabType::Search) return;
        const std::string name = tabName(tab);
        const float scale = std::min(1.0f, 96.0f / static_cast<float>(std::max(g.textWidth(name), 1)));  // (a long one smaller)
        g.pushPose();
        g.pose().translate(static_cast<float>(width_) / 2.0f, 112.0f).scale(scale);
        g.text(name, static_cast<float>(-g.textWidth(name) / 2), -4.0f, kLabelColor, /*shadow=*/false);
        g.popPose();
        return;
    }
    if (!tab.showTitle() || (consoleStyle && tab.type == CreativeTabType::Search)) return;
    const std::string name = tabName(tab);
    const int x = consoleStyle ? imageWidth_ / 2 - g.textWidth(name) / 2 : 8;  // (LCE: the title in the middle)
    g.text(name, static_cast<float>(leftPos_ + x), static_cast<float>(topPos_ + 6), kLabelColor, /*shadow=*/false);
}

void CreativeScreen::slotClicked(const SlotView* view, int slotId, int button, ClickType type) {
    logic_->slotClicked(view, slotId, button, type, slotId == kOutsideSlot);
}

// CreativeModeInventoryScreen.getTooltipFromContainerItem: the plain tooltip, then the names of the tabs the item is in in blue
// (not when a tab of its own lists it and the cursor is over that tab's grid), and in the search tab the item tags a "#" search found.
std::vector<TooltipLine> CreativeScreen::tooltipLines(const SlotView& view) {
    const ItemStack& stack = view.slot->getItem();
    const bool overGrid = view.slot->container == &logic_->picker().palette();
    const bool category = logic_->tab().type == CreativeTabType::Category;
    std::vector<TooltipLine> extra;
    for (std::string& line : session().mapTooltipLines(stack)) extra.push_back({std::move(line), kTooltipGray});
    if (!(category && overGrid)) {
        if (logic_->tab().type == CreativeTabType::Search && overGrid && !logic_->searchText().empty() && logic_->searchText()[0] == '#') {
            {
                for (const CreativeEntry& e : tabs_->searchEntries()) {
                    if (e.stack.item != stack.item || e.stack.components != stack.components) continue;
                    const std::string word = logic_->searchText().substr(1);
                    std::size_t at = 0;
                    while (e.tags && at < e.tags->size()) {
                        const std::size_t end = std::min(e.tags->find('\n', at), e.tags->size());
                        const std::string tag = e.tags->substr(at, end - at);
                        if (word.empty() || tag.find(word) != std::string::npos) extra.push_back({"#" + tag, kTooltipDarkPurple});
                        at = end + 1;
                    }
                    break;
                }
            }
        }
        for (const CreativeTab* tab : tabs_->tabsContaining(stack)) extra.push_back({tabName(*tab), kTooltipBlue});
    }
    return itemTooltipLines(stack, services_.language, session().advancedTooltips(), extra);
}

bool CreativeScreen::mouseClicked(double x, double y, int button) {
    if (button == 0) {
        if (consoleStyle && logic_->tab().type == CreativeTabType::Search && searchBox().contains(x - leftPos_, y - topPos_)) {
            openSearchKeyboard();
            return true;
        }
        for (const CreativeTab& tab : tabs_->tabs()) {
            if (shown(tab) && tabHit(tab, x - leftPos_, y - topPos_)) return true;  // (the tab opens when the button is released)
        }
        if (!logic_->isInventoryTab() && insideScrollbar(x, y)) {
            if (const double py = y - topPos_ - kConsoleBarY; consoleStyle && !filling() && (py < kConsoleScrollArrow || py >= kConsoleBarHeight - kConsoleScrollArrow)) {
                logic_->scrollBy(py < kConsoleScrollArrow ? 1.0 : -1.0);  // an arrow: a row
                return true;
            }
            scrolling_ = logic_->canScroll();
            if (scrolling_) scrollTo(y);
            return true;
        }
    }
    return ContainerScreen::mouseClicked(x, y, button);
}

void CreativeScreen::mouseReleased(double x, double y, int button) {
    if (button == 0) {
        scrolling_ = false;
        for (const CreativeTab& tab : tabs_->tabs()) {
            if (shown(tab) && tabHit(tab, x - leftPos_, y - topPos_)) {
                logic_->selectTab(tab);
                g_lastTab = tab.id;
                if (consoleStyle && tab.type == CreativeTabType::Search) openSearchKeyboard();
                return;
            }
        }
    }
    ContainerScreen::mouseReleased(x, y, button);
}

void CreativeScreen::openSearchKeyboard() {
    navigator_.push(std::make_unique<KeyboardScreen>(navigator_, KeyboardTarget{
        .type = [this](unsigned int c) { charTyped(c); },
        .key = [this](int k, int m) { return k == GLFW_KEY_BACKSPACE && keyPressed(k, m); },
        .text = [this] { return logic_->searchText(); },
        .title = [this] { return tabName(logic_->tab()); },
        .field = [this] {
            const Rect r = searchBox();
            return Rect{leftPos_ + r.x, topPos_ + r.y, r.width, r.height};
        }}));
}

void CreativeScreen::mouseDragged(double, double y) {
    if (scrolling_) scrollTo(y);
}

bool CreativeScreen::mouseScrolled(double, double, double dy) { return logic_->scrollBy(dy); }

void CreativeScreen::charTyped(unsigned int codePoint) {
    if (ignoreChar_) {  // the digit that was used as a hotbar key over an item is not text
        ignoreChar_ = false;
        return;
    }
    if (logic_->tab().type != CreativeTabType::Search || codePoint < 32 || codePoint == 127) return;
    std::string text = logic_->searchText();
    if (text.size() >= 50) return;
    text += encodeUtf8(static_cast<char32_t>(codePoint));
    logic_->setSearchText(text);
}

bool CreativeScreen::keyPressed(int key, int mods) {
    if (consoleStyle && key == GLFW_KEY_TAB) {  // LCE's bumpers (the Wii's Minus): the next tab, or with shift the one before
        const auto& tabs = tabs_->tabs();
        std::size_t at = static_cast<std::size_t>(&logic_->tab() - tabs.data());
        for (std::size_t n = 0; n < tabs.size(); ++n) {
            at = (at + ((mods & 1) != 0 ? tabs.size() - 1 : 1)) % tabs.size();
            if (shown(tabs[at]) && tabs[at].type != CreativeTabType::Search) break;  // (search needs typing)
        }
        logic_->selectTab(tabs[at]);
        g_lastTab = tabs[at].id;
        return true;
    }
    if (logic_->tab().type == CreativeTabType::Search) {
        // A number key over an item of the grid takes it to that hotbar slot; every other key is the search box's.
        const bool isDigit = key >= GLFW_KEY_0 && key <= GLFW_KEY_9;
        const SlotView* h = hovered();
        if (isDigit && (h == nullptr || h->slot->hasItem() || h->slot->container != &logic_->picker().palette()) && checkHotbarKeyPressed(key)) {
            ignoreChar_ = true;
            return true;
        }
        if (key == GLFW_KEY_BACKSPACE) {
            std::string text = logic_->searchText();
            while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0) == 0x80) text.pop_back();  // a whole character
            if (!text.empty()) text.pop_back();
            logic_->setSearchText(text);
            return true;
        }
        if (consoleStyle && key >= GLFW_KEY_RIGHT && key <= GLFW_KEY_UP) return ContainerScreen::keyPressed(key, mods);  // (the d-pad)
        return key != GLFW_KEY_ESCAPE;  // the text box takes the key (the inventory key types its letter instead of closing)
    }
    return ContainerScreen::keyPressed(key, mods);
}

void CreativeScreen::onClose() {
    logic_->close();
    Screen::onClose();
}

}  // namespace falcon
