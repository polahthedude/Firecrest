#include "falcon/game/recipe_book_component.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/item_registry.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cctype>

namespace falcon {
namespace {

constexpr int kWidth = 147, kHeight = 166, kNarrow = 379, kPerPage = 20;
constexpr double kSwapMillis = 1500.0;  // TICKS_TO_SWAP_SLOT: 30 ticks

bool hit(const Rect& r, double x, double y) { return x >= r.x && y >= r.y && x < r.x + r.width && y < r.y + r.height; }

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

ItemStack named(const char* id) { return ItemStack(itemRegistry().find(id).value_or(Item::Air), 1); }

std::vector<ItemStack> stacksOf(const Ingredient& ingredient) {
    std::vector<ItemStack> out;
    for (const std::uint16_t id : ingredient.items) out.emplace_back(static_cast<Item>(id), 1);
    return out;
}

}  // namespace

RecipeBookComponent::RecipeBookComponent(ScreenServices& services, ScreenNavigator& navigator, Setup setup)
    : services_(services), navigator_(navigator), setup_(std::move(setup)) {
    if (services_.session != nullptr) services_.session->unlockRecipes();
    refresh();
}

bool RecipeBookComponent::open() const { return services_.session != nullptr && services_.session->recipeBookOpen(static_cast<int>(setup_.type)); }

int RecipeBookComponent::windowLeft(int width, int imageWidth) const {
    return open() && width >= kNarrow ? 177 + (width - imageWidth - 200) / 2 : (width - imageWidth) / 2;
}

void RecipeBookComponent::place(int width, int height, int leftPos, int topPos) {
    narrow_ = width < kNarrow;
    xo_ = (width - kWidth) / 2 - (narrow_ ? 0 : 86);
    yo_ = (height - kHeight) / 2;
    leftPos_ = leftPos;
    topPos_ = topPos;
    toggle_ = {leftPos + setup_.buttonX, height / 2 + setup_.buttonY, 20, 18};
    overlayCollection_ = -1;
}

bool RecipeBookComponent::fits(const BookRecipe& r) const {
    const std::vector<int> cells = recipeGridCells(r, setup_.gridWidth, setup_.gridHeight);
    for (std::size_t i = 0; i < cells.size(); ++i) {
        if (cells[i] < 0 && !r.ingredients[i].empty()) return false;
    }
    return true;
}

ItemCounts RecipeBookComponent::stock() const {
    if (services_.session == nullptr) return {};
    std::vector<const ItemStack*> extra;
    for (const Slot* s : setup_.grid) extra.push_back(&s->getItem());
    return craftingStock(services_.session->inventory(), extra);
}

void RecipeBookComponent::refresh() {
    const auto recipes = currentRecipeManager();
    collections_.clear();
    craftable_.clear();
    if (services_.session != nullptr && services_.session->isRemote()) {
        collections_ = services_.session->serverRecipeCollections(setup_.type);
    } else if (recipes && services_.session != nullptr) {
        GameSession& session = *services_.session;
        collections_ = recipeBookCollections(*recipes, setup_.type, [&](const std::string& id) { return session.recipeUnlocked(id); });
    }
    stock_ = stock();
    fits_.clear();
    for (const RecipeCollection& c : collections_) {
        std::vector<bool> can, fit;
        for (const BookRecipe& r : c.recipes) {
            fit.push_back(fits(r));
            can.push_back(fit.back() && canCraft(r, stock_, 1));
        }
        craftable_.push_back(std::move(can));
        fits_.push_back(std::move(fit));
    }
    rebuildView();
}

std::vector<int> RecipeBookComponent::visibleTabs() const {
    const auto& tabs = recipeBookTabs(setup_.type);
    std::vector<int> out;
    for (std::size_t t = 0; t < tabs.size(); ++t) {
        bool any = tabs[t].search;
        for (std::size_t c = 0; c < collections_.size() && !any; ++c) {
            if (collections_[c].category != tabs[t].category) continue;
            for (const bool f : fits_[c]) any = any || f;
        }
        if (any) out.push_back(static_cast<int>(t));
    }
    return out;
}

void RecipeBookComponent::rebuildView() {
    const auto& tabs = recipeBookTabs(setup_.type);
    const std::vector<int> visible = visibleTabs();
    if (std::find(visible.begin(), visible.end(), tab_) == visible.end()) tab_ = 0;  // (a tab with nothing left: back to search)
    const RecipeBookTab& tab = tabs[static_cast<std::size_t>(std::clamp(tab_, 0, static_cast<int>(tabs.size()) - 1))];
    const bool filtering = services_.session != nullptr && services_.session->recipeBookFiltering(static_cast<int>(setup_.type));
    const std::string words = lower(search_);
    view_.clear();
    // The search tab lists the book's categories in their tabs' order.
    for (const RecipeBookTab& t : tabs) {
        if (t.search || (!tab.search && t.category != tab.category)) continue;
        for (std::size_t c = 0; c < collections_.size(); ++c) {
            if (collections_[c].category != t.category) continue;
            Button b{static_cast<int>(c), {}, false};
            for (std::size_t r = 0; r < collections_[c].recipes.size(); ++r) {
                if (!fits_[c][r] || (filtering && !craftable_[c][r])) continue;
                b.recipes.push_back(static_cast<int>(r));
                b.craftable = b.craftable || craftable_[c][r];
            }
            if (b.recipes.empty()) continue;
            if (tab.search && !words.empty()) {
                bool found = false;
                for (const int r : b.recipes) {
                    const ItemStack& result = collections_[c].recipes[static_cast<std::size_t>(r)].result;
                    found = found || lower(itemDisplayName(result, services_.language)).find(words) != std::string::npos || result.type().name.find(words) != std::string::npos;
                }
                if (!found) continue;
            }
            view_.push_back(std::move(b));
        }
    }
    const int pages = std::max(1, (static_cast<int>(view_.size()) + kPerPage - 1) / kPerPage);
    page_ = std::clamp(page_, 0, pages - 1);
}

void RecipeBookComponent::toggle() {
    if (services_.session == nullptr) return;
    const int book = static_cast<int>(setup_.type);
    services_.session->setRecipeBookOpen(book, !open());
    searchFocused_ = false;
    if (open()) refresh();
    if (onToggle) onToggle();
}

void RecipeBookComponent::setTab(int tab) {
    tab_ = tab;
    page_ = 0;
    overlayCollection_ = -1;
    rebuildView();
}

Rect RecipeBookComponent::tabRect(int visibleIndex) const { return {xo_ - 30, yo_ + 3 + 27 * visibleIndex, 35, 27}; }
Rect RecipeBookComponent::buttonRect(int i) const { return {xo_ + 11 + 25 * (i % 5), yo_ + 31 + 25 * (i / 5), 25, 25}; }

int RecipeBookComponent::shownRecipe(const Button& b) const {
    return b.recipes[static_cast<std::size_t>(static_cast<long long>(millis_ / kSwapMillis) % static_cast<long long>(b.recipes.size()))];
}

Rect RecipeBookComponent::overlayEntry(int i) const {
    const int maxRow = overlayRecipes_.size() <= 16 ? 4 : 5;
    return {overlayX_ + 4 + 25 * (i % maxRow), overlayY_ + 5 + 25 * (i / maxRow), 24, 24};
}

bool RecipeBookComponent::inside(double x, double y) const {
    if (hit(toggle_, x, y)) return true;
    if (!open()) return false;
    return hit({xo_, yo_, kWidth, kHeight}, x, y) || hit({xo_ - 32, yo_, 32, 3 + 27 * static_cast<int>(recipeBookTabs(setup_.type).size())}, x, y);
}

// ---------------------------------------------------------------------------------------------------------------
// Drawing

void RecipeBookComponent::render(GuiGraphics& g, int mouseX, int mouseY, double millis) {
    millis_ = millis;
    if (!covers()) g.blitSprite(hit(toggle_, mouseX, mouseY) ? "recipe_book/button_highlighted" : "recipe_book/button", toggle_.x, toggle_.y, 20, 18);
    if (!open() || services_.session == nullptr) return;
    if (services_.session->isRemote()) {
        if (const std::size_t known = services_.session->serverRecipeCount(); known != shownKnown_) shownKnown_ = known, refresh();
        if (const auto ghost = services_.session->takeGhostRecipe(setup_.container)) {
            BookRecipe r{{}, ghost->result, ghost->kind == 2 ? 1 : ghost->width, ghost->kind == 2 ? 1 : ghost->height, {}};
            for (const auto& cell : ghost->cells) r.ingredients.push_back(services_.session->serverIngredient(cell));
            showGhost(r);
        }
    }
    if (stock() != stock_) refresh();  // the inventory changed: what can be made is worked out again (the page stays)
    ItemIcons& icons = services_.session->itemIcons();
    g.blit(g.textures().get("gui/recipe_book.png"), xo_, yo_, 1.0f, 1.0f, kWidth, kHeight, 256, 256);
    // The search box (EditBox 81 x 14): its text, or the grey hint.
    g.blitSprite(searchFocused_ ? "widget/text_field_highlighted" : "widget/text_field", xo_ + 25, yo_ + 13, 81, 14);
    if (search_.empty() && !searchFocused_) {
        g.text(services_.language.get("gui.recipebook.search_hint"), static_cast<float>(xo_ + 29), static_cast<float>(yo_ + 16), 0xFFAAAAAAu);
    } else {
        std::string shown = search_;
        while (!shown.empty() && g.textWidth(shown) > 73) shown.erase(shown.begin());
        const bool caret = searchFocused_ && static_cast<long long>(millis / 300.0) % 2 == 0;
        g.text(caret ? shown + "_" : shown, static_cast<float>(xo_ + 29), static_cast<float>(yo_ + 16), 0xFFFFFFFFu);
    }
    // The tabs.
    const auto& tabs = recipeBookTabs(setup_.type);
    const std::vector<int> visible = visibleTabs();
    for (std::size_t n = 0; n < visible.size(); ++n) {
        const RecipeBookTab& t = tabs[static_cast<std::size_t>(visible[n])];
        const bool selected = visible[n] == tab_;
        const Rect r = tabRect(static_cast<int>(n));
        const int left = selected ? -2 : 0;
        g.blitSprite(selected ? "recipe_book/tab_selected" : "recipe_book/tab", r.x + left, r.y, 35, 27);
        if (t.icon2 != nullptr) {
            drawItem(g, icons, named(t.icon), r.x + 3 + left, r.y + 5);
            drawItem(g, icons, named(t.icon2), r.x + 14 + left, r.y + 5);
        } else {
            drawItem(g, icons, named(t.icon), r.x + 9 + left, r.y + 5);
        }
    }
    // The filter.
    const bool filtering = services_.session->recipeBookFiltering(static_cast<int>(setup_.type));
    const Rect filter{xo_ + 110, yo_ + 12, 26, 16};
    const bool overFilter = overlayCollection_ < 0 && hit(filter, mouseX, mouseY);
    g.blitSprite(std::string(setup_.type == RecipeBookType::Crafting ? "recipe_book/" : "recipe_book/furnace_") + (filtering ? "filter_enabled" : "filter_disabled") +
                     (overFilter ? "_highlighted" : ""),
                 filter.x, filter.y, filter.width, filter.height);
    if (overFilter) {
        static const char* const kOn[4] = {"craftable", "smeltable", "blastable", "smokable"};
        const std::string key = filtering ? std::string("gui.recipebook.toggleRecipes.") + kOn[static_cast<int>(setup_.type)] : "gui.recipebook.toggleRecipes.all";
        g.setTooltip(services_.language.get(key), mouseX, mouseY, filter.x, filter.y, filter.width, filter.height);
    }
    // The page: its buttons, the page number and the arrows.
    const int pages = (static_cast<int>(view_.size()) + kPerPage - 1) / kPerPage;
    if (pages > 1) {
        const std::string text = formatLanguageString(services_.language.get("gui.recipebook.page"), {std::to_string(page_ + 1), std::to_string(pages)});
        g.text(text, static_cast<float>(xo_ - g.textWidth(text) / 2 + 73), static_cast<float>(yo_ + 141), 0xFFFFFFFFu);
    }
    const Button* over = nullptr;
    for (int i = 0; i < kPerPage && page_ * kPerPage + i < static_cast<int>(view_.size()); ++i) {
        const Button& b = view_[static_cast<std::size_t>(page_ * kPerPage + i)];
        const Rect r = buttonRect(i);
        const bool many = b.recipes.size() > 1;
        const auto& recipes = collections_[static_cast<std::size_t>(b.collection)].recipes;
        const ItemStack& shown = recipes[static_cast<std::size_t>(shownRecipe(b))].result;
        for (const int k : b.recipes) {
            const std::string& id = recipes[static_cast<std::size_t>(k)].id;
            if (services_.session->recipeSeen(id)) bounce_[id] = millis;
        }
        // (RecipeButton: one it has not shown before swells by a tenth and back, in 15 ticks)
        double swell = 0.0;
        for (const int k : b.recipes) {
            if (const auto it = bounce_.find(recipes[static_cast<std::size_t>(k)].id); it != bounce_.end()) swell = std::max(swell, std::sin(std::min(1.0, (millis - it->second) / 750.0) * 3.14159265358979));
        }
        const float size = 1.0f + 0.1f * static_cast<float>(swell);
        if (swell > 0.0) {
            g.pushPose();
            g.pose().translate(static_cast<float>(r.x + 8), static_cast<float>(r.y + 12)).scale(size).translate(static_cast<float>(-r.x - 8), static_cast<float>(-r.y - 12));
        }
        g.blitSprite(std::string("recipe_book/slot_") + (many ? "many_" : "") + (b.craftable ? "craftable" : "uncraftable"), r.x, r.y, 25, 25);
        int offset = 4;
        const bool same = std::all_of(b.recipes.begin(), b.recipes.end(), [&](int r) { return isSameItemSameComponents(recipes[static_cast<std::size_t>(r)].result.copyWithCount(1), shown.copyWithCount(1)); });
        if (many && same) {  // (the same item behind: a pile)
            drawItem(g, icons, shown, r.x + offset + 1, r.y + offset + 1);
            --offset;
        }
        drawItem(g, icons, shown, r.x + offset, r.y + offset);
        if (swell > 0.0) g.popPose();
        if (hit(r, mouseX, mouseY)) over = &b;
    }
    const struct {
        bool shown;
        int x;
        const char* sprite;
        const char* key;
    } arrows[2] = {{page_ + 1 < pages, xo_ + 93, "recipe_book/page_forward", "gui.recipebook.next_page"}, {page_ > 0, xo_ + 38, "recipe_book/page_backward", "gui.recipebook.previous_page"}};
    for (const auto& a : arrows) {
        if (!a.shown) continue;
        const Rect r{a.x, yo_ + 137, 12, 17};
        const bool h = hit(r, mouseX, mouseY);
        g.blitSprite(std::string(a.sprite) + (h ? "_highlighted" : ""), r.x, r.y, r.width, r.height);
        if (h) g.setTooltip(services_.language.get(a.key), mouseX, mouseY, r.x, r.y, r.width, r.height);
    }
    if (overlayCollection_ >= 0) {
        drawOverlay(g, mouseX, mouseY);
    } else if (over != nullptr) {  // the button's item tooltip, and "Right Click for More" for several recipes
        const ItemStack& shown = collections_[static_cast<std::size_t>(over->collection)].recipes[static_cast<std::size_t>(shownRecipe(*over))].result;
        std::vector<TooltipLine> lines = itemTooltipLines(shown, services_.language, services_.session->advancedTooltips(), {});
        if (over->recipes.size() > 1) lines.push_back({services_.language.get("gui.recipebook.moreRecipes"), kWhite});
        g.setItemTooltip(std::move(lines), mouseX, mouseY);
    }
}

void RecipeBookComponent::drawOverlay(GuiGraphics& g, int mouseX, int mouseY) {
    ItemIcons& icons = services_.session->itemIcons();
    const int total = static_cast<int>(overlayRecipes_.size());
    const int maxRow = total <= 16 ? 4 : 5;
    g.blitSprite("recipe_book/overlay_recipe", overlayX_, overlayY_, std::min(total, maxRow) * 25 + 8, (total + maxRow - 1) / maxRow * 25 + 8);
    const auto& c = collections_[static_cast<std::size_t>(overlayCollection_)];
    const bool crafting = setup_.type == RecipeBookType::Crafting;
    const std::size_t swap = static_cast<std::size_t>(millis_ / kSwapMillis);
    for (int i = 0; i < total; ++i) {
        const int index = overlayRecipes_[static_cast<std::size_t>(i)];
        const BookRecipe& r = c.recipes[static_cast<std::size_t>(index)];
        const Rect e = overlayEntry(i);
        const bool can = craftable_[static_cast<std::size_t>(overlayCollection_)][static_cast<std::size_t>(index)];
        g.blitSprite(std::string("recipe_book/") + (crafting ? "crafting_overlay" : "furnace_overlay") + (can ? "" : "_disabled") + (hit(e, mouseX, mouseY) ? "_highlighted" : ""), e.x, e.y,
                     24, 24);
        // The ingredients small on a 3 x 3 (a furnace's one in the middle), 7 pixels apart.
        const std::vector<int> cells = crafting ? recipeGridCells(r, 3, 3) : std::vector<int>{4};
        for (std::size_t k = 0; k < cells.size(); ++k) {
            if (cells[k] < 0 || r.ingredients[k].empty()) continue;
            const auto& items = r.ingredients[k].items;
            g.pushPose();
            g.pose().translate(static_cast<float>(e.x + 2 + 3 + cells[k] % 3 * 7), static_cast<float>(e.y + 2 + 3 + cells[k] / 3 * 7)).scale(0.375f).translate(-8.0f, -8.0f);
            drawItem(g, icons, ItemStack(static_cast<Item>(items[swap % items.size()]), 1), 0, 0);
            g.popPose();
        }
    }
}

void RecipeBookComponent::renderGhost(GuiGraphics& g, int mouseX, int mouseY) {
    if (!open() || ghost_.empty() || services_.session == nullptr) return;
    const bool big = setup_.type != RecipeBookType::Crafting || setup_.gridWidth == 3;
    const std::size_t swap = static_cast<std::size_t>(millis_ / kSwapMillis);
    for (const Ghost& gh : ghost_) {
        const int x = leftPos_ + gh.slot->x, y = topPos_ + gh.slot->y;
        if (gh.result && big) g.fill(x - 4, y - 4, x + 20, y + 20, 0x30FF0000u);
        else g.fill(x, y, x + 16, y + 16, 0x30FF0000u);
        const ItemStack& stack = gh.items[swap % gh.items.size()];
        drawItem(g, services_.session->itemIcons(), stack, x, y);
        g.fill(x, y, x + 16, y + 16, 0x30FFFFFFu);
        if (gh.result) drawItemDecorations(g, stack, x, y);
        if (mouseX >= x && mouseY >= y && mouseX < x + 16 && mouseY < y + 16 && !gh.slot->hasItem()) {
            g.setItemTooltip(itemTooltipLines(stack, services_.language, services_.session->advancedTooltips(), {}), mouseX, mouseY);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Input

void RecipeBookComponent::tryPlace(int collection, int recipe) {
    GameSession* session = services_.session;
    if (session == nullptr) return;
    last_ = {collection, recipe};
    const BookRecipe& r = collections_[static_cast<std::size_t>(collection)].recipes[static_cast<std::size_t>(recipe)];
    if (session->isRemote()) {  // (what comes of it the server says, in the slots or as a ghost)
        ghost_.clear();
        session->placeServerRecipe(setup_.container, r.id, navigator_.isShiftDown());
        return;
    }
    std::vector<Slot*> toClear = setup_.grid;
    if (setup_.type != RecipeBookType::Crafting && setup_.result != nullptr) toClear.push_back(setup_.result);  // (a furnace's output goes back too)
    const MenuPlayer& player = session->inventoryMenu().player();
    const PlaceResult result = placeRecipe(r, setup_.grid, setup_.gridWidth, setup_.gridHeight, toClear, session->inventory(), navigator_.isShiftDown(), session->creative(),
                                           [&](const ItemStack& s) { player.drop(s); });
    ghost_.clear();
    if (result == PlaceResult::Ghost) showGhost(BookRecipe(r));  // (a copy: refresh makes the lists again)
    refresh();
}

// ClientboundPlaceGhostRecipePacket: what it takes, shown in the grid
void RecipeBookComponent::showGhost(const BookRecipe& r) {
    ghost_.clear();
    {
        const std::vector<int> cells = recipeGridCells(r, setup_.gridWidth, setup_.gridHeight);
        for (std::size_t i = 0; i < cells.size(); ++i) {
            if (cells[i] >= 0 && !r.ingredients[i].empty()) ghost_.push_back({setup_.grid[static_cast<std::size_t>(cells[i])], stacksOf(r.ingredients[i]), false});
        }
        if (setup_.result != nullptr) ghost_.push_back({setup_.result, {r.result}, true});
        if (setup_.fuel != nullptr && !setup_.fuel->hasItem()) {  // (FurnaceRecipeBookComponent: every fuel, in an empty fuel slot)
            std::vector<ItemStack> fuels;
            for (std::size_t id = 1; id < itemRegistry().size(); ++id) {
                if (itemRegistry().item(static_cast<Item>(id)).fuelBurnTicks > 0) fuels.emplace_back(static_cast<Item>(id), 1);
            }
            if (!fuels.empty()) ghost_.push_back({setup_.fuel, std::move(fuels), false});
        }
    }
}

bool RecipeBookComponent::mouseClicked(double x, double y, int button) {
    if (!covers() && hit(toggle_, x, y) && button == 0) {
        navigator_.playButtonClick();
        toggle();
        return true;
    }
    if (!open()) return false;
    if (overlayCollection_ >= 0) {  // a click on one of the alternatives places it; anywhere else closes them
        for (int i = 0; i < static_cast<int>(overlayRecipes_.size()); ++i) {
            if (button == 0 && hit(overlayEntry(i), x, y)) {
                navigator_.playButtonClick();
                const int collection = overlayCollection_, recipe = overlayRecipes_[static_cast<std::size_t>(i)];
                overlayCollection_ = -1;
                tryPlace(collection, recipe);
                return true;
            }
        }
        overlayCollection_ = -1;
        if (hit({xo_, yo_, kWidth, kHeight}, x, y)) return true;
    }
    searchFocused_ = hit({xo_ + 25, yo_ + 13, 81, 14}, x, y);
    if (searchFocused_ && consoleStyle) {  // (no keyboard of its own: the one on the screen)
        navigator_.push(std::make_unique<KeyboardScreen>(navigator_, KeyboardTarget{
            .type = [this](unsigned int c) { searchFocused_ = true, (void)charTyped(c); }, .key = [this](int k, int m) { return searchFocused_ = true, keyPressed(k, m); }, .text = [this] { return search_; },
            .done = [this] { searchFocused_ = false; }, .title = [this] { return services_.language.get("gui.recipebook.search_hint"); }, .field = [this] { return Rect{xo_ + 25, yo_ + 13, 81, 14}; }}));
    }
    if (searchFocused_) return true;
    const std::vector<int> visible = visibleTabs();
    for (std::size_t n = 0; n < visible.size(); ++n) {
        if (button == 0 && hit(tabRect(static_cast<int>(n)), x, y)) {
            if (visible[n] != tab_) {
                navigator_.playButtonClick();
                setTab(visible[n]);
            }
            return true;
        }
    }
    if (button == 0 && hit({xo_ + 110, yo_ + 12, 26, 16}, x, y)) {
        navigator_.playButtonClick();
        const int book = static_cast<int>(setup_.type);
        services_.session->setRecipeBookFiltering(book, !services_.session->recipeBookFiltering(book));
        rebuildView();
        return true;
    }
    const int pages = (static_cast<int>(view_.size()) + kPerPage - 1) / kPerPage;
    if (button == 0 && page_ + 1 < pages && hit({xo_ + 93, yo_ + 137, 12, 17}, x, y)) {
        navigator_.playButtonClick();
        ++page_;
        return true;
    }
    if (button == 0 && page_ > 0 && hit({xo_ + 38, yo_ + 137, 12, 17}, x, y)) {
        navigator_.playButtonClick();
        --page_;
        return true;
    }
    for (int i = 0; i < kPerPage && page_ * kPerPage + i < static_cast<int>(view_.size()); ++i) {
        const Rect r = buttonRect(i);
        if (!hit(r, x, y)) continue;
        const Button& b = view_[static_cast<std::size_t>(page_ * kPerPage + i)];
        if (button == 1 && b.recipes.size() > 1) {  // the alternatives: what can be made first (OverlayRecipeComponent.init)
            overlayCollection_ = b.collection;
            overlayRecipes_.clear();
            for (const bool can : {true, false}) {
                for (const int k : b.recipes) {
                    if (craftable_[static_cast<std::size_t>(b.collection)][static_cast<std::size_t>(k)] == can) overlayRecipes_.push_back(k);
                }
            }
            // Where it goes: over the button, kept inside the book's middle (OverlayRecipeComponent.init).
            const int total = static_cast<int>(overlayRecipes_.size()), maxRow = total <= 16 ? 4 : 5, rows = (total + maxRow - 1) / maxRow;
            const int centerX = xo_ + kWidth / 2, centerY = yo_ + 13 + kHeight / 2;
            overlayX_ = r.x;
            overlayY_ = r.y;
            const int right = overlayX_ + std::min(total, maxRow) * 25;
            if (right > centerX + 50) overlayX_ -= 25 * ((right - centerX - 50) / 25);
            const int bottom = overlayY_ + rows * 25;
            if (bottom > centerY + 50) overlayY_ -= 25 * ((bottom - centerY - 50 + 24) / 25);
            if (overlayY_ < centerY - 100) overlayY_ -= 25 * ((overlayY_ - centerY + 100) / 25);
            return true;
        }
        if (button == 0) {
            navigator_.playButtonClick();
            tryPlace(b.collection, shownRecipe(b));
        }
        return true;
    }
    return hit({xo_, yo_, kWidth, kHeight}, x, y);
}

void RecipeBookComponent::repeatLast() {
    if (last_.first < 0 || last_.first >= static_cast<int>(collections_.size()) || last_.second >= static_cast<int>(collections_[static_cast<std::size_t>(last_.first)].recipes.size())) return;
    navigator_.playButtonClick();
    tryPlace(last_.first, last_.second);
}

bool RecipeBookComponent::keyPressed(int key, int mods) {
    (void)mods;
    if (!open()) return false;
    if (key == GLFW_KEY_ESCAPE && narrow_) {  // (the book over the window: Escape closes the book only)
        toggle();
        return true;
    }
    if (searchFocused_) {
        if (key == GLFW_KEY_ESCAPE) return false;
        if (key == GLFW_KEY_BACKSPACE && !search_.empty()) {
            while (!search_.empty() && (static_cast<unsigned char>(search_.back()) & 0xC0) == 0x80) search_.pop_back();
            if (!search_.empty()) search_.pop_back();
            page_ = 0;
            rebuildView();
        }
        return true;  // (every key types in the box: E does not close the window)
    }
    if (services_.session != nullptr && services_.session->keyIs("key.repeatRecipeOrTrade", key)) {
        repeatLast();
        return true;
    }
    if (!consoleStyle && services_.session != nullptr && services_.session->keyIs("key.chat", key)) {  // the chat key goes to the search box
        searchFocused_ = true;
        ignoreChar_ = true;  // (the key's own letter is not typed)
        return true;
    }
    return false;
}

bool RecipeBookComponent::charTyped(unsigned int codePoint) {
    if (ignoreChar_) {
        ignoreChar_ = false;
        return true;
    }
    if (!open() || !searchFocused_ || codePoint < 32 || codePoint == 127 || search_.size() >= 50) return false;
    search_ += encodeUtf8(static_cast<char32_t>(codePoint));
    // Typing in the box opens the search tab (updateCollections with the box's text).
    tab_ = 0;
    page_ = 0;
    overlayCollection_ = -1;
    rebuildView();
    return true;
}

void RecipeBookComponent::slotClicked(const Slot* slot) {
    if (slot == nullptr) return;
    if (std::find(setup_.grid.begin(), setup_.grid.end(), slot) != setup_.grid.end() || slot == setup_.result || slot == setup_.fuel) ghost_.clear();
}

void RecipeBookComponent::addNavTargets(std::vector<NavTarget>& out) const {
    if (!covers()) out.push_back({toggle_});
    if (!open()) return;
    if (overlayCollection_ >= 0) {
        for (int i = 0; i < static_cast<int>(overlayRecipes_.size()); ++i) out.push_back({overlayEntry(i)});
        return;
    }
    const std::vector<int> visible = visibleTabs();
    for (std::size_t n = 0; n < visible.size(); ++n) out.push_back({tabRect(static_cast<int>(n))});
    out.push_back({{xo_ + 25, yo_ + 13, 81, 14}});
    out.push_back({{xo_ + 110, yo_ + 12, 26, 16}});
    for (int i = 0; i < kPerPage && page_ * kPerPage + i < static_cast<int>(view_.size()); ++i) out.push_back({buttonRect(i)});
    const int pages = (static_cast<int>(view_.size()) + kPerPage - 1) / kPerPage;
    if (page_ > 0) out.push_back({{xo_ + 38, yo_ + 137, 12, 17}});
    if (page_ + 1 < pages) out.push_back({{xo_ + 93, yo_ + 137, 12, 17}});
}

}  // namespace falcon
