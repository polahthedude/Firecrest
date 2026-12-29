// D:/Projects/Falcon/tests/items tests (the others are in D:/Projects/Falcon/tests/test_items_*.cpp).
#include "test_items_support.hpp"
#include "falcon/ui/menu_colors.hpp"
#include "falcon/game/container_screen.hpp"
#include "falcon/game/crafting_screen.hpp"
#include "falcon/platform/second_screen.hpp"

#include "falcon/world/brewing.hpp"

extern "C" unsigned char* stbi_zlib_compress(unsigned char* data, int size, int* outSize, int quality);  // (stb_image_write)

// The slot pointed at is one of the list the last click made: the 3DS's first screen is drawn before the window finds it again.
void test_slot_pointed_at() {
    struct Navigator : ScreenNavigator {
        void push(std::unique_ptr<Screen>) override {}
        void pop() override {}
        void quit() override {}
        void playButtonClick() override {}
        bool isShiftDown() const override { return false; }
        UiContext& ui() override { std::abort(); }
    } navigator;
    struct Window : ContainerScreen {
        CreativePickerMenu grid;
        Window(ScreenNavigator& n, ScreenServices& s, MenuPlayer& who) : ContainerScreen(n, s, 176, 166), grid(who, 8, 4) {}
        ContainerMenu& menu() override { return grid; }
        std::vector<SlotView> slotViews() override { return {{&grid.slot(0), 8, 8}, {&grid.slot(1), 26, 8}}; }
        void drawBackground(GuiGraphics&, int, int) override {}
        void point(int x, int y) { mouseX_ = x, mouseY_ = y; }
        [[nodiscard]] const SlotView* at() const { return hovered(); }
        [[nodiscard]] const std::vector<SlotView>& list() const { return views_; }
    };
    alignas(ScreenServices) static std::byte none[sizeof(ScreenServices)];  // (letting go of a button over a window asks them nothing)
    Inventory held;
    MenuPlayer who;
    who.inventory = &held;
    Window window(navigator, *reinterpret_cast<ScreenServices*>(none), who);
    for (int i = 0; i < 3; ++i) {
        window.point(30, 12);
        window.mouseReleased(30, 12, 0);
        CHECK(window.list().size() == 2 && window.at() == &window.list()[1]);
    }
    window.point(100, 100);
    window.mouseReleased(100, 100, 0);
    CHECK(window.at() == nullptr);
}

void test_hotbar_highlight() {
    SelectedItemHighlight h;
    CHECK(h.alpha() == 0 && h.timer() == 0);
    h.tick(S("stone"));  // a new item: 40 ticks
    CHECK(h.timer() == 40 && h.alpha() == 255);
    for (int i = 0; i < 30; ++i) h.tick(S("stone"));
    CHECK(h.timer() == 10 && h.alpha() == 255);  // fully opaque until 10 ticks are left
    h.tick(S("stone"));
    CHECK(h.timer() == 9 && h.alpha() == 230);   // 9 * 256 / 10 = 230.4
    for (int i = 0; i < 4; ++i) h.tick(S("stone"));
    CHECK(h.timer() == 5 && h.alpha() == 128);
    for (int i = 0; i < 5; ++i) h.tick(S("stone"));
    CHECK(h.timer() == 0 && h.alpha() == 0);
    h.tick(S("stone"));
    CHECK(h.timer() == 0);                      // it stays hidden while the same item is held
    h.tick(S("dirt", 3));                       // another item starts it again
    CHECK(h.timer() == 40);
    h.tick(S("dirt", 60));                      // the count does not matter
    CHECK(h.timer() == 39);
    h.tick(ItemStack());                        // an empty hand ends it
    CHECK(h.timer() == 0 && h.alpha() == 0);
    h.tick(S("dirt"), 0.5);                     // the option scales the time: 20 ticks
    CHECK(h.timer() == 20);
    ItemStack named = S("dirt");
    named.customName = "Mud";
    h.tick(named, 1.0);                         // a new name counts as another item
    CHECK(h.timer() == 40);
    const HotbarLayout l = computeHotbarLayout(427, 240, true);
    CHECK(l.left == 122 && l.top == 218 && l.slotX(0) == 125 && l.slotX(8) == 285 && l.slotY() == 221 && l.selectionX(3) == 181 && l.selectionY() == 217);
    CHECK(l.nameY == 181 && computeHotbarLayout(427, 240, false).nameY == 195);
    CHECK(l.offhandSpriteX == 93 && l.offhandSpriteY == 217 && l.offhandItemX == 96 && l.offhandItemY == 221);
    CHECK(formatTooltipNumber(7.0) == "7" && formatTooltipNumber(1.6) == "1.6" && formatTooltipNumber(1.2000000476837158) == "1.2" && formatTooltipNumber(0.0) == "0");
}

// The file the pictures of a set of resource packs are kept in: what it is called, and that a half-written one is not used.
void test_icon_cache_key() {
    const std::vector<std::string> packs = {"a.zip|10|1", "b|3|200|5"};
    const std::string name = iconCacheName(packs, 32, "0.24.0/1");
    CHECK(name.size() == 20 && name == iconCacheName(packs, 32, "0.24.0/1"));
    CHECK(name != iconCacheName({packs[1], packs[0]}, 32, "0.24.0/1"));    // the order
    CHECK(name != iconCacheName({"a.zip|11|1", packs[1]}, 32, "0.24.0/1"));  // a size
    CHECK(name != iconCacheName({"a.zip|10|2", packs[1]}, 32, "0.24.0/1"));  // a date
    CHECK(name != iconCacheName(packs, 48, "0.24.0/1") && name != iconCacheName(packs, 32, "0.25.0/1"));
    CHECK(iconCacheName({"ab", "c"}, 32, "v") != iconCacheName({"a", "bc"}, 32, "v"));
}

// ---------------------------------------------------------------------------------------------------------------
// The creative inventory

struct CreativeRig {
    Rig survival;  // the player's inventory and survival menu (made with infinite materials)
    std::shared_ptr<const CreativeTabs> tabs;
    std::unique_ptr<CreativeInventory> creative;
    CreativeRig() : survival(true) {
        tabs = CreativeTabs::makeMinimal(itemRegistry());
        creative = std::make_unique<CreativeInventory>(*survival.menu, survival.menu->player(), *tabs);
    }
    // A click on slot number \`slot\` of the open tab's slots.
    void click(int slot, int button = 0, ClickType type = ClickType::Pickup, bool outside = false) {
        const auto views = creative->slotViews();
        for (const SlotView& v : views) {
            if (v.slot->index == slot) {
                creative->slotClicked(&v, v.slot->index, button, type, false);
                return;
            }
        }
        creative->slotClicked(nullptr, slot, button, type, outside);
    }
    [[nodiscard]] std::string carried() { return describe(creative->activeMenu().carried()); }
    [[nodiscard]] std::string palette(int slot) { return describe(creative->picker().palette().item(slot)); }
    [[nodiscard]] std::string hotbar(int slot) { return describe(survival.inventory.item(slot)); }
};

void test_creative_logic() {
    CreativeRig r;
    CHECK(r.creative->tab().id == "minecraft:building_blocks" && !r.creative->isInventoryTab());
    CHECK(r.palette(0) == "stonex1" && r.palette(1) == "dirtx1" && r.palette(7) == "sandstonex1" && r.palette(8) == "-");
    // Left click takes one item, shift a full stack; the middle button a full stack too.
    r.click(0);
    CHECK(r.carried() == "stonex1");
    r.click(0);  // the cursor holds the same item: one more per click
    CHECK(r.carried() == "stonex2");
    r.click(0, 1);  // the right button puts one back
    CHECK(r.carried() == "stonex1");
    r.click(0, 0, ClickType::QuickMove);  // shift: a full stack
    CHECK(r.carried() == "stonex64");
    r.click(1);  // another item of the grid: the cursor stack is put away (deleted)
    CHECK(r.carried() == "-");
    r.click(2, 0, ClickType::QuickMove);
    CHECK(r.carried() == "cobblestonex64");
    r.click(1, 1);  // the right button on another item takes one off the cursor stack
    CHECK(r.carried() == "cobblestonex63");
    r.click(CreativePickerMenu::kPaletteSlots + 8);  // an empty hotbar slot (picker slot 45 + 8): the cursor stack goes into it
    CHECK(r.carried() == "-" && r.hotbar(8) == "cobblestonex63");
    r.click(CreativePickerMenu::kHotbarStart + 8);
    CHECK(r.carried() == "cobblestonex63" && r.hotbar(8) == "-");  // and back
    r.click(8);  // an empty grid slot: put it away
    CHECK(r.carried() == "-");
    // Middle button: a full stack.
    r.click(3, 2, ClickType::Clone);
    CHECK(r.carried() == "oak_planksx64");
    r.click(3, 2, ClickType::Clone);  // not while the cursor holds something
    CHECK(r.carried() == "oak_planksx64");
    r.click(0, 0, ClickType::Pickup);  // another item: deleted
    CHECK(r.carried() == "-");
    // A number key over an item: a full stack into that hotbar slot.
    r.click(4, 4, ClickType::Swap);
    CHECK(r.hotbar(4) == "oak_logx64");
    // Q over an item throws one (or a stack) out of thin air.
    int before = static_cast<int>(r.survival.dropped.size());
    r.click(0, 0, ClickType::Throw);
    CHECK(static_cast<int>(r.survival.dropped.size()) == before + 1 && r.survival.dropped.back().count == 1);
    r.click(0, 1, ClickType::Throw);
    CHECK(r.survival.dropped.back().count == 64);
    // A click beside the window throws the cursor stack, the right button one of it.
    r.click(0, 0, ClickType::QuickMove);
    before = static_cast<int>(r.survival.dropped.size());
    r.creative->slotClicked(nullptr, kOutsideSlot, 1, ClickType::Pickup, true);
    CHECK(r.carried() == "stonex63" && static_cast<int>(r.survival.dropped.size()) == before + 1);
    r.creative->slotClicked(nullptr, kOutsideSlot, 0, ClickType::Pickup, true);
    CHECK(r.carried() == "-" && r.survival.dropped.back().count == 63);
    // Shift-click on a hotbar slot destroys what is in it (in the grid tabs).
    r.click(CreativePickerMenu::kHotbarStart + 4, 0, ClickType::QuickMove);
    CHECK(r.hotbar(4) == "-");
    // The survival tab: the plain menu rules, and the destroy slot.
    r.creative->selectTab(*r.tabs->find("minecraft:inventory"));
    CHECK(r.creative->isInventoryTab() && r.creative->slotViews().size() == 42);  // 4 armor, the offhand, 27 + 9, and the destroy slot
    r.survival.put(InventoryMenu::kHotbarStart, S("stone", 20));
    r.click(InventoryMenu::kHotbarStart);
    CHECK(r.carried() == "stonex20");
    r.click(99);  // the destroy slot: the cursor stack is gone
    CHECK(r.carried() == "-");
    r.survival.put(InventoryMenu::kHotbarStart + 1, S("dirt", 5));
    r.survival.put(10, S("stone", 2));
    r.click(99, 0, ClickType::QuickMove);  // shift: the whole inventory is emptied
    CHECK(r.hotbar(1) == "-" && describe(r.survival.inventory.item(1)) == "-");
    r.survival.put(10, S("stone", 4));
    r.click(10, 0, ClickType::Throw);
    CHECK(r.survival.at(10).count == 3);
    // Positions of the survival tab's slots.
    bool found = false;
    for (const SlotView& v : r.creative->slotViews()) {
        if (v.slot->index == 5) found = v.x == 54 && v.y == 6;
    }
    CHECK(found);
    for (const SlotView& v : r.creative->slotViews()) {
        if (v.slot->index == 8) CHECK(v.x == 108 && v.y == 33);
        if (v.slot->index == InventoryMenu::kOffhandSlot) CHECK(v.x == 35 && v.y == 20);
        if (v.slot->index == 36) CHECK(v.x == 9 && v.y == 112);
        if (v.slot->index == 9) CHECK(v.x == 9 && v.y == 54);
        if (v.slot->index == 99) CHECK(v.x == 173 && v.y == 112);
    }
    // The carried stack of the grid goes with the tab.
    r.creative->selectTab(*r.tabs->find("minecraft:building_blocks"));
    r.click(0, 0, ClickType::QuickMove);
    CHECK(r.carried() == "stonex64");
    r.creative->selectTab(*r.tabs->find("minecraft:inventory"));
    CHECK(r.carried() == "stonex64");
    r.creative->close();  // closing in the survival tab puts the stack back into the inventory
    CHECK(r.survival.inventory.countOf(itemNamed("stone")) >= 64);
    // Search: by name.
    r.creative->selectTab(*r.tabs->find("minecraft:search"));
    CHECK(r.palette(0) == "stonex1" && r.creative->picker().items().size() == 11);
    r.creative->setSearchText("stone");
    CHECK(r.creative->picker().items().size() == 4);  // stone, cobblestone, stone_bricks... and sandstone matches too
    r.creative->setSearchText("STICK");
    CHECK(r.creative->picker().items().size() == 1 && r.palette(0) == "stickx1");
    r.creative->setSearchText("nothing like this");
    CHECK(r.creative->picker().items().empty() && r.palette(0) == "-");
}

static void test_crafting_on_second_screen() {  // everything a finger can hit is on the 160 x 120 units, none of it over another
    using S = CraftingScreen;
    std::vector<Rect> all{S::kSecondBar, S::kSecondFilter, S::kSecondCraft, S::kSecondBack, S::kSecondNext};
    for (int i = 0; i < S::kSecondCols * S::kSecondRows; ++i) all.push_back(S::secondCell(i));
    for (int i = 0; i <= S::kCategories; ++i) all.push_back(S::secondTab(i));  // (the last: the inventory's)
    for (int i = 0; i < S::kTypes; ++i) all.push_back(S::secondType(i));
    for (std::size_t i = 0; i < all.size(); ++i) {
        const Rect& a = all[i];
        CHECK(a.x >= 0 && a.y >= 0 && a.x + a.width <= 160 && a.y + a.height <= 120);
        for (std::size_t j = 0; j < i; ++j) {
            const Rect& b = all[j];
            CHECK(a.x >= b.x + b.width || b.x >= a.x + a.width || a.y >= b.y + b.height || b.y >= a.y + a.height);
        }
    }
}

static void test_crafting_keeps_place() {  // what is pointed at stays where it was when the list is made again
    std::vector<int> list{1, 2, 3, 4};
    CraftingScreen::moveTo(list, 3, 1);
    CHECK((list == std::vector<int>{1, 4, 2, 3}));
    CraftingScreen::moveTo(list, 0, 2);
    CHECK((list == std::vector<int>{4, 2, 1, 3}));
    CraftingScreen::moveTo(list, 0, 99);
    CHECK((list == std::vector<int>{2, 1, 3, 4}));
}

static void test_menu_colors() {  // the console look's colours come from a pack's container
    Image chest{512, 512, std::vector<unsigned char>(512 * 512 * 4, 0)};  // (twice the game's size)
    CHECK(!menuColorsOf(chest, 17).pack && menuColorsOf(chest, 17).panel == 0xFFC6C6C6u);  // (nothing on it)
    const auto fill = [&chest](int x0, int y0, int x1, int y1, std::uint32_t c) {
        for (int y = 2 * y0; y < 2 * y1; ++y) {
            for (int x = 2 * x0; x < 2 * x1; ++x) {
                unsigned char* p = &chest.rgba[static_cast<std::size_t>(y * 512 + x) * 4];
                p[0] = static_cast<unsigned char>(c >> 16), p[1] = static_cast<unsigned char>(c >> 8), p[2] = static_cast<unsigned char>(c), p[3] = 255;
            }
        }
    };
    fill(0, 0, 176, 222, 0x000000), fill(1, 1, 175, 221, 0x222222), fill(1, 1, 173, 219, 0x666666), fill(3, 3, 173, 219, 0x4F4F4F);
    fill(7, 17, 25, 35, 0x161616), fill(8, 18, 25, 35, 0x666666), fill(8, 18, 24, 34, 0x383838);
    const MenuColors c = menuColorsOf(chest, 17);
    CHECK(c.pack && c.panel == 0xFF4F4F4Fu && c.light == 0xFF666666u && c.dark == 0xFF222222u && c.edge == 0xFF000000u);
    CHECK(c.slot == 0xFF383838u && c.slotDark == 0xFF161616u && c.slotLight == 0xFF666666u);
    CHECK(c.ink == 0xFFAAAAAAu);  // (light words on a dark panel)
    Image empty{20, 20, std::vector<unsigned char>(1600, 255)}, ticked = empty;
    for (std::size_t i = 0; i < 1600; ++i) empty.rgba[i] = i % 4 == 3 ? 255 : 0x19;
    ticked = empty;
    for (std::size_t i = 840; i < 880; ++i) ticked.rgba[i] = 255;
    MenuColors t = c;
    tickColorsOf(t, empty, ticked);
    CHECK(t.tickBox == 0xFF191919u && t.tick == 0xFFFFFFFFu);
}

void test_creative_scrolling() {
    // 100 items in 12 rows: 7 rows of overflow.
    CreativeRig r;
    std::vector<ItemStack> items;
    for (int i = 0; i < 100; ++i) items.push_back(S(i % 2 == 0 ? "stone" : "dirt"));
    items[9 * 5] = S("apple");   // the first item of row 5
    items[9 * 7] = S("stick");   // the first item of row 7
    r.creative->picker().setItems(items);
    CHECK(r.creative->canScroll() && r.creative->rowCount() == 12);
    CHECK(r.palette(0) == "stonex1");
    r.creative->setScroll(1.0f);
    CHECK(r.creative->picker().firstRow() == 7 && r.palette(0) == "stickx1");
    r.creative->setScroll(0.0f);
    CHECK(r.creative->picker().firstRow() == 0);
    r.creative->setScroll(0.5f);  // (int)(0.5 * 7 + 0.5) = 4
    CHECK(r.creative->picker().firstRow() == 4);
    r.creative->setScroll(0.0f);
    CHECK(r.creative->scrollBy(-1.0));  // a notch down: one row = 1/7 of the bar
    CHECK(std::abs(r.creative->scrollOffs() - 1.0f / 7.0f) < 1e-5f && r.creative->picker().firstRow() == 1);
    for (int i = 0; i < 20; ++i) (void)r.creative->scrollBy(-1.0);
    CHECK(r.creative->scrollOffs() == 1.0f && r.creative->picker().firstRow() == 7);
    (void)r.creative->scrollBy(3.0);
    CHECK(r.creative->scrollOffs() < 1.0f);
    // Not enough items to scroll: the wheel does nothing.
    r.creative->picker().setItems({S("stone"), S("dirt")});
    CHECK(!r.creative->canScroll() && !r.creative->scrollBy(-1.0));
}

void test_creative_tab_parsing() {
    const auto stack = parseStackText("{count:1,id:\"minecraft:oak_log\"}", itemRegistry());
    CHECK(stack && stack->type().name == "oak_log" && stack->count == 1 && stack->components.empty());
    const auto potion = parseStackText("{components:{\"minecraft:potion_contents\":{potion:\"minecraft:weaving\"}},count:3,id:\"minecraft:apple\"}", itemRegistry());
    CHECK(potion && potion->type().name == "apple" && potion->count == 3 && potion->components == "{\"minecraft:potion_contents\":{potion:\"minecraft:weaving\"}}");
    const auto stew = parseStackText("{components:{\"minecraft:suspicious_stew_effects\":[{duration:7,id:\"minecraft:saturation\"}]},count:1,id:\"minecraft:stone\"}", itemRegistry());
    CHECK(stew && stew->type().name == "stone");  // the id inside the components is not the item's
    CHECK(!parseStackText("{count:1,id:\"minecraft:not_an_item\"}", itemRegistry()) && !parseStackText("nonsense", itemRegistry()));
}

int countJsonItems(const nlohmann::json& tab) { return tab.contains("items") && tab["items"].is_array() ? static_cast<int>(tab["items"].size()) : 0; }

void test_creative_tabs_real(const std::filesystem::path& dataDir, const ItemRegistry& items) {
    std::string error;
    const auto tabs = CreativeTabs::loadFromGameData(dataDir, items, error);
    CHECK(tabs != nullptr);
    if (!tabs) {
        std::printf("  creative tabs failed: %s\n", error.c_str());
        return;
    }
    std::ifstream in(dataDir / "creative-inventory.json");
    const nlohmann::json doc = nlohmann::json::parse(in);
    CHECK(doc["tabs"].size() == tabs->tabs().size() && tabs->tabs().size() == 14);
    int total = 0;
    for (std::size_t i = 0; i < doc["tabs"].size(); ++i) {
        const nlohmann::json& jt = doc["tabs"][i];
        const CreativeTab& t = tabs->tabs()[i];
        CHECK(t.id == jt["id"].get<std::string>() && static_cast<int>(t.entries.size()) == countJsonItems(jt));
        CHECK(!t.icon.isEmpty() && !t.translationKey.empty());
        total += static_cast<int>(t.entries.size());
        if (static_cast<int>(t.entries.size()) != countJsonItems(jt)) std::printf("  tab %s: %zu entries, file has %d\n", t.id.c_str(), t.entries.size(), countJsonItems(jt));
    }
    CHECK(tabs->defaultTab().id == "minecraft:building_blocks" && tabs->find("minecraft:search")->entries.size() == 2069);
    CHECK(tabs->find("minecraft:building_blocks")->entries.size() == 500 && tabs->find("minecraft:natural_blocks")->entries.size() == 257);
    CHECK(tabs->find("minecraft:search")->alignedRight() && tabs->find("minecraft:inventory")->alignedRight() && !tabs->find("minecraft:combat")->alignedRight());
    CHECK(tabs->find("minecraft:search")->type == CreativeTabType::Search && !tabs->find("minecraft:op_blocks")->visible && tabs->find("minecraft:combat")->visible);
    CHECK(tabs->find("minecraft:combat")->top == false && tabs->find("minecraft:building_blocks")->top && tabs->find("minecraft:hotbar")->column == 5);
    std::printf("  %zu creative tabs, %d items in them (search tab %zu)\n", tabs->tabs().size(), total, tabs->find("minecraft:search")->entries.size());

    // The console look's categories: every item but the operator's, once, with the same search behind them.
    const auto console = CreativeTabs::consoleCategories(tabs, items);
    std::vector<std::string> placed;
    for (const CreativeTab& t : console->tabs()) {
        if (!t.top) continue;
        CHECK(!t.entries.empty() && !t.icon.isEmpty());
        for (const CreativeEntry& e : t.entries) placed.push_back(e.stack.type().name + e.stack.components);
    }
    CHECK(placed.size() == 2035);
    std::sort(placed.begin(), placed.end());
    CHECK(std::adjacent_find(placed.begin(), placed.end()) == placed.end());
    {  // a second screen's item windows: every slot on it, whole, none over another, and four rows of eight items in the grid
        secondScreen.drawOn = [](bool) {};
        const auto small = CreativeTabs::consoleCategories(tabs, items);
        secondScreen.drawOn = nullptr;
        CHECK(small->columns() == 8 && small->rows() == 4);
        Inventory held;
        MenuPlayer who;
        who.inventory = &held;
        CreativePickerMenu grid(who, 8, 4);
        CHECK(grid.paletteSlots() == 32 && grid.slotCount() == 41);
        for (int i = 0; i < 36; ++i) {
            const Rect a = ContainerScreen::secondSlot(i);
            CHECK(a.x >= 1 && a.y >= 1 && a.x + a.width < 160 && a.y + a.height < 120);
            CHECK(a.y + a.height <= 17 || a.y >= ContainerScreen::kSecondRows);  // (what is the window's own is between them)
            for (int j = 0; j < i; ++j) CHECK(!ContainerScreen::secondSlot(j).contains(a.x, a.y));
        }
    }
    CHECK(console->columns() == 10 && console->tabs().size() == 11 && console->search("oak planks").size() == tabs->search("oak planks").size());
    for (const auto& [name, id] : {std::pair<const char*, const char*>{"stone", "building"}, {"oak_stairs", "building"}, {"iron_bars", "building"}, {"sea_lantern", "building"}, {"red_wool", "decorations"},
                                   {"poppy", "decorations"}, {"oak_door", "redstone"}, {"oak_boat", "redstone"}, {"minecart", "redstone"}, {"red_dye", "materials"}, {"iron_ingot", "materials"},
                                   {"cake", "food"}, {"golden_carrot", "food"}, {"iron_axe", "tools"}, {"iron_helmet", "tools"}, {"nether_wart", "brewing"}, {"chest", "misc"}, {"milk_bucket", "misc"},
                                   {"cow_spawn_egg", "misc"}, {"icicle", "building"}, {"ice_crystal", "building"}, {"calcite_wall", "building"}, {"ice_ball", "misc"}, {"music_disc_flurry", "misc"}}) {
        const auto in = console->tabsContaining(S(name));
        CHECK(in.size() == 1 && in[0]->id == std::string("console:") + id);
        if (in.size() != 1 || in[0]->id != std::string("console:") + id) std::printf("  %s is in %s\n", name, in.empty() ? "none" : in[0]->id.c_str());
    }

    const auto again = CreativeTabs::consoleCategories(tabs, items);  // (from the places kept the first time: the same)
    for (std::size_t t = 0; t < console->tabs().size(); ++t) {
        const auto &a = console->tabs()[t].entries, &b = again->tabs()[t].entries;
        CHECK(std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const CreativeEntry& x, const CreativeEntry& y) { return x.stack.item == y.stack.item && x.stack.components == y.stack.components; }));
    }

    // Searching: the tooltip text, the id, the item tags.
    const auto oak = tabs->search("oak planks");
    bool hasPlanks = false;
    for (const CreativeEntry* e : oak) hasPlanks = hasPlanks || e->stack.type().name == "oak_planks";
    CHECK(hasPlanks && oak.size() < 40 && !oak.empty());
    CHECK(tabs->search("").size() == 2069);
    CHECK(tabs->search("ZZZZ").empty());
    const auto logs = tabs->search("#logs");
    bool hasSpruceLog = false;
    for (const CreativeEntry* e : logs) hasSpruceLog = hasSpruceLog || e->stack.type().name == "spruce_log";
    CHECK(hasSpruceLog && logs.size() > 40);
    CHECK(tabs->search("minecraft:stone").size() > 3);
    // An item with components has the name of the search tab's first tooltip line.
    bool potionNamed = false;
    for (const CreativeEntry& e : tabs->find("minecraft:search")->entries) {
        if (!e.stack.components.empty() && e.stack.type().name == "potion" && e.stack.variantName == "Potion of Healing") potionNamed = true;
    }
    CHECK(potionNamed);
    CHECK(!tabs->tabsContaining(S("oak_planks")).empty() && tabs->tabsContaining(S("oak_planks"))[0]->id == "minecraft:building_blocks");
}

void test_item_names_real(const std::filesystem::path& assetsRoot) {
    const ResourceManager resources(assetsRoot);
    const Language language = Language::load(resources, "en_us");
    CHECK(itemDisplayName(S("stone"), language) == "Stone" && itemDisplayName(S("diamond_pickaxe"), language) == "Diamond Pickaxe" &&
          itemDisplayName(S("oak_planks"), language) == "Oak Planks");
    ItemStack named = S("stone");
    named.customName = "Rock";
    CHECK(itemDisplayName(named, language) == "Rock");
    const auto sword = itemTooltipLines(S("diamond_sword"), language, false);
    CHECK(sword.size() == 5 && sword[0].text == "Diamond Sword" && sword[0].argb == 0xFFFFFFFFu && sword[2].text == "When in Main Hand:" &&
          sword[3].text == " 7 Attack Damage" && sword[4].text == " 1.6 Attack Speed" && sword[3].argb == kTooltipDarkGreen);
    const auto armor = itemTooltipLines(S("iron_chestplate"), language, false);
    CHECK(armor.size() == 4 && armor[2].text == "When on Chest:" && armor[3].text == "+6 Armor" && armor[3].argb == kTooltipBlue);
    const auto apple = itemTooltipLines(S("enchanted_golden_apple"), language, false);
    CHECK(apple.size() == 1 && apple[0].argb == 0xFF55FFFFu);  // rare: aqua
    ItemStack worn = S("diamond_pickaxe");
    worn.damage = 100;
    const auto advanced = itemTooltipLines(worn, language, true);
    CHECK(advanced.back().text == "minecraft:diamond_pickaxe" && advanced.back().argb == kTooltipDarkGray && advanced[advanced.size() - 2].text == "Durability: 1461 / 1561");
    const auto withExtra = itemTooltipLines(S("stone"), language, false, {{"Building Blocks", kTooltipBlue}});
    CHECK(withExtra.size() == 2 && withExtra[1].text == "Building Blocks");
    CHECK(language.get("container.crafting") == "Crafting" && language.get("inventory.binSlot") == "Destroy Item");
}

void test_item_icons_real(const std::filesystem::path& assetsRoot, const std::shared_ptr<const BlockRegistry>& blocks) {
    ResourceManager resources(assetsRoot);
    BlockModels models(resources, *blocks);
    ItemIcons icons(models);
    // 26.3's crossed plants say "shade_direction_override": "up": their quads get the brightness of an up face (full), not the
    // darker one their diagonal planes would give. A plain block's quads have none.
    {
        const auto shadeFaces = [&](const char* name) {
            std::vector<int> faces;
            const StateRender& r = models.render(*blocks->find(name));
            for (const ModelPart& part : r.parts) {
                for (const ModelVariant& v : part.variants) {
                    for (const ModelQuad& q : *v.quads) faces.push_back(q.shadeFace);
                }
            }
            return faces;
        };
        for (const char* plant : {"short_grass", "poppy", "fern", "oak_sapling"}) {
            const std::vector<int> faces = shadeFaces(plant);
            CHECK(!faces.empty());
            for (const int f : faces) CHECK(f == kUp);
        }
        for (const int f : shadeFaces("oak_stairs")) CHECK(f == -1);
    }
    // Heads' skins: when there are as many as may be, the one unused for longest that no block wears gives its layers to the next.
    {
        const auto skin = [](unsigned char red) {
            Image s;
            s.width = 64, s.height = 16;
            s.rgba.assign(64 * 16 * 4, 255);
            for (std::size_t i = 0; i < s.rgba.size(); i += 4) s.rgba[i] = red;
            return s;
        };
        std::string gone;
        const auto wears = [](const std::string& name) { return name != "skin/b" && name != "skin/c"; };
        CHECK(models.addPicture("skin/a", skin(1), wears, gone) && models.addPicture("skin/b", skin(2), wears, gone) && models.addPicture("skin/c", skin(3), wears, gone));
        const std::uint16_t a = models.layerFor("skin/a@0,0,16,16"), b = models.layerFor("skin/b@0,0,16,16");
        for (int i = 0; gone.empty() && i < 1000; ++i) CHECK(models.addPicture("skin/n" + std::to_string(i), skin(9), wears, gone));
        CHECK(gone == "skin/b" && !models.hasPicture("skin/b") && models.hasPicture("skin/a") && models.hasPicture("skin/c"));
        CHECK(models.layerImage(a).rgba[0] == 1 && models.layerImage(b).rgba[0] == 9);
        gone.clear();
        CHECK(models.addPicture("skin/x", skin(4), wears, gone) && gone == "skin/c");
        CHECK(!models.addPicture("skin/y", skin(5), wears, gone));  // (all in use)
    }
    // A trimmed piece of armour's icon is not the plain one's, and each material's is its own.
    {
        ItemStack plain(*itemRegistry().find("iron_chestplate"), 1), gold = plain, iron = plain;
        gold.components = "[trim={material:\"minecraft:gold\",pattern:\"minecraft:coast\"}]";
        iron.components = "[trim={material:\"minecraft:iron\",pattern:\"minecraft:coast\"}]";
        CHECK(icons.render(gold, 32).rgba != icons.render(plain, 32).rgba);
        CHECK(icons.render(iron, 32).rgba != icons.render(gold, 32).rgba);
        CHECK(ItemIcons::iconKey(gold) != ItemIcons::iconKey(iron));
    }
    // The resolver on small definitions.
    const auto parse = [](const char* text) { return nlohmann::json::parse(text); };
    {
        const auto r = resolveItemModel(parse(R"({"model":{"type":"minecraft:model","model":"minecraft:block/stone"}})"), &models);
        CHECK(r.parts.size() == 1 && r.parts[0].model == "block/stone" && !r.empty && !r.missing);
        const auto cond = resolveItemModel(parse(R"({"model":{"type":"minecraft:condition","property":"minecraft:using_item","on_false":{"type":"minecraft:model","model":"minecraft:item/bow"},"on_true":{"type":"minecraft:model","model":"minecraft:item/bow_pulling_0"}}})"), &models);
        CHECK(cond.parts.size() == 1 && cond.parts[0].model == "item/bow");
        const auto sel = resolveItemModel(parse(R"({"model":{"type":"minecraft:select","property":"minecraft:display_context","cases":[{"when":["gui","ground"],"model":{"type":"minecraft:model","model":"minecraft:item/a"}}],"fallback":{"type":"minecraft:model","model":"minecraft:item/b"}}})"), &models);
        CHECK(sel.parts.size() == 1 && sel.parts[0].model == "item/a");
        const auto sel2 = resolveItemModel(parse(R"({"model":{"type":"minecraft:select","property":"minecraft:trim_material","cases":[{"when":"minecraft:iron","model":{"type":"minecraft:model","model":"minecraft:item/c"}}],"fallback":{"type":"minecraft:model","model":"minecraft:item/b"}}})"), &models);
        CHECK(sel2.parts.size() == 1 && sel2.parts[0].model == "item/b");
        const auto range = resolveItemModel(parse(R"({"model":{"type":"minecraft:range_dispatch","property":"minecraft:time","entries":[{"threshold":3.5,"model":{"type":"minecraft:model","model":"minecraft:item/c3"}},{"threshold":0.0,"model":{"type":"minecraft:model","model":"minecraft:item/c0"}}]}})"), &models);
        CHECK(range.parts.size() == 1 && range.parts[0].model == "item/c0");
        const auto comp = resolveItemModel(parse(R"({"model":{"type":"minecraft:composite","models":[{"type":"minecraft:model","model":"minecraft:item/x"},{"type":"minecraft:model","model":"minecraft:item/y","tints":[{"type":"minecraft:constant","value":-16711936},{"type":"minecraft:dye","default":-6265536}]}]}})"), &models);
        CHECK(comp.parts.size() == 2 && comp.parts[1].tints.size() == 2 && comp.parts[1].tints[0] == 0x00FF00 && comp.parts[1].tints[1] == 0xA06540);
        const auto special = resolveItemModel(parse(R"({"model":{"type":"minecraft:special","base":"minecraft:item/template_banner","model":{"type":"minecraft:banner","color":"red"}}})"), &models);
        CHECK(special.parts.size() == 1 && special.parts[0].special == "banner" && special.parts[0].specialDetail == "red" && special.parts[0].model == "item/template_banner");
        const auto empty = resolveItemModel(parse(R"({"model":{"type":"minecraft:empty"}})"), &models);
        CHECK(empty.empty && empty.parts.empty());
        CHECK(resolveItemModel(parse("{}"), &models).missing);
    }
    // Display transforms are merged child over parent.
    const auto stone = models.itemModelInfo("block/stone");
    CHECK(stone && !stone->generated && stone->quads && stone->quads->size() == 6 && stone->guiLight == "side");
    const DisplayTransform gui = stone->transform("gui");
    CHECK(gui.present && gui.rotation[0] == 30.0f && gui.rotation[1] == 225.0f && gui.scale[0] == 0.625f);
    CHECK(stone->transform("firstperson_righthand").present && stone->transform("firstperson_lefthand").rotation[1] == 225.0f && stone->transform("ground").scale[0] == 0.25f);
    CHECK(stone->transform("thirdperson_righthand").present && stone->transform("fixed").present);
    const auto pick = models.itemModelInfo("item/diamond_pickaxe");
    CHECK(pick && pick->generated && pick->layers.size() == 1 && pick->layers[0] == "item/diamond_pickaxe" && pick->guiLight == "front");
    CHECK(pick->transform("thirdperson_righthand").rotation[2] == 55.0f);  // handheld overrides generated
    CHECK(pick->transform("ground").scale[0] == 0.5f);                      // and inherits what it does not
    CHECK(!models.itemModelInfo("item/does_not_exist"));
    const auto potion = models.itemModelInfo("item/potion");
    CHECK(potion && potion->layers.size() == 2 && potion->layers[0] == "item/potion_overlay" && potion->layers[1] == "item/potion");

    // Every item: a model is found, and a picture comes out of it.
    const ItemRegistry& items = itemRegistry();
    int flat = 0, block = 0, standIn = 0, missing = 0, emptyModel = 0, blank = 0;
    std::vector<std::string> standIns, missingNames, blankNames;
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = 1; i < items.size(); ++i) {
        const ItemStack stack(static_cast<Item>(i), 1);
        const std::string kind = icons.kindOf(stack);
        if (kind == "flat") ++flat;
        else if (kind == "block") ++block;
        else if (kind == "stand-in") { ++standIn; standIns.push_back(stack.type().name); }
        else if (kind == "missing") { ++missing; missingNames.push_back(stack.type().name); }
        else ++emptyModel;
        const Image image = icons.render(stack, ItemIcons::kMaxSize);
        bool any = false;
        for (std::size_t p = 3; p < image.rgba.size(); p += 4) any = any || image.rgba[p] > 0;
        if (!any && kind != "empty") { ++blank; blankNames.push_back(stack.type().name); }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    std::printf("  item pictures: %d flat, %d block models, %d stand-ins, %d missing, %d empty; %d blank pictures; all in %.0f ms\n", flat, block, standIn, missing, emptyModel, blank, ms);
    std::printf("  stand-ins:");
    for (const std::string& n : standIns) std::printf(" %s", n.c_str());
    std::printf("\n");
    for (const std::string& n : missingNames) std::printf("  MISSING model: %s\n", n.c_str());
    for (const std::string& n : blankNames) std::printf("  BLANK picture: %s\n", n.c_str());
    CHECK(missing == 0 && blank == 0);
    CHECK(flat + block + standIn + emptyModel == static_cast<int>(items.size()) - 1);
    CHECK(standIn == 0);  // (every model the game draws with code is known: conduits, copper golem statues, shields ...)
    // A bed is two models, the second one block further along (its definition's "transformation"), in one picture.
    const ResolvedItemModel& bed = icons.resolved("white_bed");
    CHECK(bed.parts.size() == 2 && bed.parts[0].at[11] == 0.0 && bed.parts[1].at[11] == 1.0 && bed.parts[1].at[0] == 1.0);
    const ResolvedItemModel& statue = icons.resolved("copper_golem_statue");
    CHECK(statue.parts.size() == 1 && statue.parts[0].special == "copper_golem_statue" && statue.parts[0].at[7] == 1.5 && statue.parts[0].at[5] == -1.0);
    CHECK(icons.kindOf(S("diamond_pickaxe")) == "flat" && icons.kindOf(S("stone")) == "block" && icons.kindOf(S("white_banner")) == "entity" && icons.kindOf(S("oak_stairs")) == "block");
    // On a console a picture first wanted mid-game is a layer with nothing to be seen until its thread has read it; then the same as read at once.
    {
#ifdef _WIN32
        _putenv_s("FALCON_LOW_MEM", "1");
#else
        setenv("FALCON_LOW_MEM", "1", 1);
#endif
        BlockModels console(resources, *blocks);
#ifdef _WIN32
        _putenv_s("FALCON_LOW_MEM", "");
#else
        unsetenv("FALCON_LOW_MEM");
#endif
        CHECK(console.cardReader() != nullptr && models.cardReader() == nullptr);
        std::vector<std::uint16_t> layers;
        const char* names[] = {"particle/flame", "particle/heart", "block/fire_0", "entity/experience/experience_orb#3/4"};
        for (const char* n : names) layers.push_back(console.layerSoon(n));
        for (std::size_t i = 0; i < layers.size(); ++i) CHECK(console.layerSoon(names[i]) == layers[i]);
        CHECK(console.layerFor(names[1]) == layers[1] && console.layerImage(layers[1]).rgba == models.layerImage(models.layerFor(names[1])).rgba);  // (needed now: read now)
        console.cardReader()->waitIdle();
        for (std::size_t i = 0; i < layers.size(); ++i) {
            const std::uint16_t whole = models.layerFor(names[i]);
            CHECK(console.layerImage(layers[i]).rgba == models.layerImage(whole).rgba && console.layerType(layers[i]) == models.layerType(whole));
        }
    }
    // Pictures made in the background are the same as the ones made at once.
    {
        ResourceManager again(assetsRoot);
        BlockModels models2(again, *blocks);
        ItemIcons background(models2);
        const char* names[] = {"stone", "diamond_pickaxe", "oak_stairs", "white_banner", "potion", "grass_block"};
        for (const char* n : names) background.prefetch(S(n));
        background.prefetch(S("stone"));  // twice is once
        background.waitForPrefetch();
        CHECK(background.readyCount() == 6);
        bool same = true;
        for (const char* n : names) same = same && background.render(S(n), ItemIcons::kMaxSize).rgba == icons.render(S(n), ItemIcons::kMaxSize).rgba;
        CHECK(same);
    }
    // A potion's colour comes from its component alone, as a creative tab or a /give writes it; water and leather keep the item's own.
    {
        ItemStack healing = S("potion"), water = S("potion"), own = S("splash_potion");
        healing.components = "{\"minecraft:potion_contents\":{potion:\"minecraft:healing\"}}";
        water.components = "{\"minecraft:potion_contents\":{potion:\"minecraft:water\"}}";
        own.components = "{\"minecraft:potion_contents\":{custom_color:255}}";
        CHECK(stackTint(healing) == 0xF82423 && stackTint(water) == -1 && stackTint(own) == 255 && stackTint(S("leather_helmet")) == -1);
        CHECK(ItemIcons::iconKey(healing) != ItemIcons::iconKey(water) && icons.render(healing, 32).rgba != icons.render(water, 32).rgba);
    }
    // On the Wii every picture comes from the background thread (ItemIcons::inBackground): out of the file of baked ones, or made; asked for each frame until there.
    {
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "falcon_baked_icons_test.bin";
        std::string pixels(32 * 32 * 4, 'x');
        for (const int p : {0, 1, 32, 33}) pixels[static_cast<std::size_t>(p) * 4 + 3] = p == 0 ? '\xff' : '\0';  // (one pixel of the first four can be seen)
        pixels[0] = '\x09';
        {
            std::ofstream out(file, std::ios::binary);
            const std::string key = "lce:test";
            int length = 0;
            unsigned char* const packed = stbi_zlib_compress(reinterpret_cast<unsigned char*>(pixels.data()), static_cast<int>(pixels.size()), &length, 8);
            const char tail[6] = {0, 0, 0, 0, static_cast<char>(length), static_cast<char>(length >> 8)};
            out.write("FIC2\x20\0\0\0\x01\0\0\0\x08\0", 14).write(key.data(), 8).write(tail, 6).write(reinterpret_cast<const char*>(packed), length);
            std::free(packed);
        }
#ifdef _WIN32
        _putenv_s("FALCON_BAKED_ICONS", file.string().c_str());
#else
        setenv("FALCON_BAKED_ICONS", file.string().c_str(), 1);
#endif
        {
            ItemIcons later(models);
            later.inBackground = true;
            later.setScale(2);
            CHECK(later.hasPicture("lce:test") && !later.hasPicture("stone"));
            CHECK(!later.takeReady("stone"));
            later.prefetch(S("stone"));  // (ahead, then on screen: made once)
            for (int frame = 0; frame < 1000 && later.readyCount() < 2; ++frame) {
                CHECK(later.ask("lce:test", ItemStack()) && later.ask("stone", S("stone")));
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            later.waitForPrefetch();
            CHECK(later.readyCount() == 2);
            const auto file32 = later.takeReady("lce:test"), made = later.takeReady("stone");
            CHECK(file32 && file32->width == 32 && std::equal(file32->rgba.begin(), file32->rgba.end(), pixels.begin(), pixels.end(), [](unsigned char a, char b) { return a == static_cast<unsigned char>(b); }));
            CHECK(made && made->rgba == icons.render(S("stone"), 32).rgba);
            CHECK(!later.takeReady("stone") && later.readyCount() == 0);
            later.setScale(1);  // (a 3DS's: the same file, its pictures halved)
            CHECK(later.hasPicture("lce:test") && later.ask("lce:test", ItemStack()));
            later.waitForPrefetch();
            const auto file16 = later.takeReady("lce:test");
            CHECK(file16 && file16->width == 16 && file16->rgba.size() == 16 * 16 * 4);
            CHECK(file16 && file16->rgba[0] == 9 && file16->rgba[1] == 'x' && file16->rgba[3] == 64 && file16->rgba[4] == 'x' && file16->rgba[7] == 'x');
            later.setScale(3);
            CHECK(!later.hasPicture("lce:test"));
        }
#ifdef _WIN32
        _putenv_s("FALCON_BAKED_ICONS", "");
#else
        unsetenv("FALCON_BAKED_ICONS");
#endif
        std::filesystem::remove(file);
    }
    // The file a set of packs gets: what is read back is what was drawn; cut off anywhere, or cancelled half way, it is not used.
    {
        const std::filesystem::path folder = std::filesystem::temp_directory_path() / "falcon_icon_cache_test";
        std::filesystem::remove_all(folder);
        const std::filesystem::path file = folder / "set.bin";
        const std::vector<ItemStack> stacks = {S("stone"), S("leather_helmet"), S("stone"), S("diamond_pickaxe")};
        std::atomic<int> done{0}, total{0};
        std::atomic<bool> cancel{false};
        const auto drawer = [&](int) -> ItemIcons& { return icons; };
        CHECK(writeIconFile(file, 32, stacks, drawer, done, total, cancel).empty());
        CHECK(done == 3 && total == 3);  // (the same item twice is one picture)
        auto whole = IconFile::open(file);
        CHECK(whole && whole->size() == 32 && whole->count() == 3 && whole->has("stone"));
        Image read;
        CHECK(whole && whole->read("leather_helmet", read) && read.rgba == icons.render(S("leather_helmet"), 32).rgba);
        const auto bytes = std::filesystem::file_size(file);
        for (const std::uintmax_t keep : {bytes - 1, bytes / 2, std::uintmax_t{20}, std::uintmax_t{0}}) {
            const std::filesystem::path cut = folder / "cut.bin";
            std::filesystem::copy_file(file, cut, std::filesystem::copy_options::overwrite_existing);
            std::filesystem::resize_file(cut, keep);
            CHECK(!IconFile::open(cut));
        }
        {  // packs' files over one another, as a console reads them: the upper one's picture, then the lower one's, then the game's
            const std::filesystem::path low = folder / "low.bin", high = folder / "high.bin";
            CHECK(writeIconFile(low, 32, {S("stone"), S("diamond_pickaxe")}, drawer, done, total, cancel).empty());
            CHECK(writeIconFile(high, 32, {S("stone")}, drawer, done, total, cancel).empty());
            const PackPictures both{{IconFile::open(high), IconFile::open(low)}, true};
            CHECK(both.file("stone") == both.files[0] && both.file("diamond_pickaxe") == both.files[1] && both.file("leather_helmet") == nullptr);
            CHECK(packIconFile("a|1|2") == packIconFile("a|1|2") && packIconFile("a|1|2") != packIconFile("a|1|3"));
        }
        std::filesystem::remove(folder / "low.bin"), std::filesystem::remove(folder / "high.bin");
        cancel = true;
        CHECK(writeIconFile(folder / "other.bin", 32, stacks, drawer, done, total, cancel) == "cancelled");
        CHECK(!std::filesystem::exists(folder / "other.bin"));
        // A game that was stopped half way leaves only a .tmp, which goes; past the limit the oldest goes.
        std::ofstream(folder / "left.bin.0.tmp") << "half";
        std::filesystem::copy_file(file, folder / "older.bin");
        std::filesystem::last_write_time(folder / "older.bin", std::filesystem::last_write_time(file) - std::chrono::hours(1));
        std::filesystem::remove(folder / "cut.bin");
        trimIconCache(folder, 1);
        CHECK(std::filesystem::exists(file) && !std::filesystem::exists(folder / "older.bin") && !std::filesystem::exists(folder / "left.bin.0.tmp"));
        whole.reset();  // (Windows removes no file that is open)
        std::filesystem::remove_all(folder);
    }

    // A picture of stone is a cube: opaque in the middle, transparent in a corner; a pickaxe is flat.
    const Image cube = icons.render(S("stone"), 48);
    const auto alphaAt = [&](const Image& img, int x, int y) { return img.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(img.width) + static_cast<std::size_t>(x)) * 4 + 3]; };
    CHECK(alphaAt(cube, 24, 24) == 255 && alphaAt(cube, 1, 1) == 0 && alphaAt(cube, 46, 46) == 0);
    // A tinted flat item: the leather helmet's default brown shows in the picture.
    const Image helmet = icons.render(S("leather_helmet"), 48);
    bool brown = false;
    for (std::size_t p = 0; p + 3 < helmet.rgba.size(); p += 4) {
        if (helmet.rgba[p + 3] == 255 && helmet.rgba[p] > helmet.rgba[p + 2] + 40 && helmet.rgba[p] > 100) brown = true;
    }
    CHECK(brown);
    // An item whose model is not there shows the missing texture (magenta and black) on a cube, not a crash.
    CHECK(icons.kindOfModel("no_such_item_model") == "missing" && icons.kindOfModel("stone") == "block");
    const Image gone = icons.renderModel("no_such_item_model", 48);
    bool magenta = false, black = false;
    for (std::size_t p = 0; p + 3 < gone.rgba.size(); p += 4) {
        if (gone.rgba[p + 3] == 255 && gone.rgba[p] > 0xC0 && gone.rgba[p + 1] < 0x20 && gone.rgba[p + 2] > 0xC0) magenta = true;
        if (gone.rgba[p + 3] == 255 && gone.rgba[p] < 0x10 && gone.rgba[p + 1] < 0x10 && gone.rgba[p + 2] < 0x10) black = true;
    }
    CHECK(magenta && black);
    CHECK(icons.render(ItemStack(), 8).rgba[3] == 0);
}

void run_all(const std::filesystem::path* dataDir) {
    // The built-in sets first: they need no files.
    installBlockRegistry(BlockRegistry::makeMinimal());
    installItemRegistry(ItemRegistry::makeMinimal(&blockRegistry()));
    installRecipeManager(RecipeManager::makeMinimal(itemRegistry()));
    {
        const auto minimal = ItemRegistry::makeMinimal(&blockRegistry());
        CHECK(!minimal->isFromGameData() && minimal->find("stone") && minimal->find("minecraft:stone") == minimal->find("stone"));
        CHECK(minimal->item(minimal->find("diamond_pickaxe").value()).maxDamage == 1561);
        CHECK(minimal->blockOf(minimal->find("stone").value()) == blockRegistry().findBlock("stone"));
        CHECK(minimal->itemOfBlock(blockRegistry().findBlock("oak_log").value()) == minimal->find("oak_log").value());
    }
    test_item_stack_rules();
    test_bundle_rules();
    test_inventory_add();
    test_menu_pickup_and_place();
    test_menu_armor_and_offhand();
    test_menu_quick_move();
    test_compass_clock_lodestone();
    test_menu_swap_and_throw();
    test_menu_drag();
    test_menu_double_click();
    test_menu_crafting();
    test_menu_misc();
test_menu_click_hook();
    test_attribute_bonuses();
    test_crafted_count();
    test_remote_menu();
    test_local_containers();
    test_boat_items();
    test_recipes_minimal();
    test_recipe_unlocks();
    test_recipe_book_place();
    test_pot_and_cauldron_rules();
    test_hotbar_highlight();
    test_slot_pointed_at();
    test_creative_logic();
    test_creative_scrolling();
    test_crafting_on_second_screen();
    test_crafting_keeps_place();
    test_menu_colors();
    test_creative_tab_parsing();
    test_icon_cache_key();
    if (dataDir != nullptr) test_item_registry_and_recipes_real(*dataDir);
}


int main() {
    const auto assets = falcon::locateAssets(std::nullopt);
    std::optional<std::filesystem::path> data;
    if (assets.location) data = assets.location->root.parent_path();
    run_all(data ? &*data : nullptr);
    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All item tests passed\n";
    return 0;
}
