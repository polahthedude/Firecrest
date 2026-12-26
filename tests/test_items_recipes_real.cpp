// D:/Projects/Falcon/tests/items tests: recipes real.
#include "test_items_support.hpp"
#include "falcon/world/brewing.hpp"
#include "falcon/world/effects.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/recipe_book.hpp"

#include <map>
#include <array>
#include <fstream>
#include <nlohmann/json.hpp>
#include <set>

std::string craft(const RecipeManager& recipes, int w, int h, const std::vector<ItemStack>& grid) {
    const auto match = recipes.find(CraftingInput::fromGrid(w, h, grid));
    return match ? describe(match->result) : "-";
}

void test_recipes_minimal() {
    const auto recipes = RecipeManager::makeMinimal(itemRegistry());
    std::vector<ItemStack> g(4);
    setOne(g, 0, "oak_log");
    CHECK(craft(*recipes, 2, 2, g) == "oak_planksx4");
    g = std::vector<ItemStack>(4);
    setOne(g, 1, "blue_dye");
    setOne(g, 2, "red_dye");
    setOne(g, 3, "pink_dye");
    CHECK(craft(*recipes, 2, 2, g) == "magenta_dyex3");
    g[1] = ItemStack();  // missing one dye: no match
    CHECK(craft(*recipes, 2, 2, g) == "-");
    g = std::vector<ItemStack>(4);
    setOne(g, 3, "bone_meal");
    CHECK(craft(*recipes, 2, 2, g) == "white_dyex1");
    // the grid cut to its box
    const CraftingInput in = CraftingInput::fromGrid(2, 2, std::vector<ItemStack>{ItemStack(), S("stone"), ItemStack(), S("stone")});
    CHECK(in.width == 1 && in.height == 2 && in.left == 1 && in.top == 0 && in.ingredientCount == 2);
    CHECK(CraftingInput::fromGrid(2, 2, std::vector<ItemStack>(4)).ingredientCount == 0);
}

// A recipe unlocks on holding one of its ingredients: oak logs open the planks and nothing else; the planks then open the stick and the table.
void test_recipe_unlocks() {
    const auto recipes = RecipeManager::makeMinimal(itemRegistry());
    std::set<std::string> unlocked;
    std::vector<Item> fresh;  // the results of the recipes this call unlocked (the recipe toast's list)
    unlockByIngredients(*recipes, {itemNamed("oak_log")}, unlocked, &fresh);
    CHECK(unlocked == std::set<std::string>{"oak_planks"});
    CHECK(fresh == std::vector<Item>{itemNamed("oak_planks")});
    fresh.clear();
    unlockByIngredients(*recipes, {itemNamed("oak_log")}, unlocked, &fresh);  // again: nothing is new
    CHECK(fresh.empty());
    unlockByIngredients(*recipes, {itemNamed("oak_planks")}, unlocked);
    CHECK(unlocked.count("stick") == 1 && unlocked.count("crafting_table") == 1);
}

// The recipe book's click (ServerPlaceRecipe) on the inventory's 2x2 grid: one of the recipe, shift as many as there are, a ghost when lacking.
void test_recipe_book_place() {
    const auto recipes = RecipeManager::makeMinimal(itemRegistry());
    std::vector<RecipeCollection> book = recipeBookCollections(*recipes, RecipeBookType::Crafting, [](const std::string&) { return true; });
    const auto find = [&](const char* id) -> const BookRecipe& {
        for (const RecipeCollection& c : book) {
            for (const BookRecipe& r : c.recipes) {
                if (r.id == id) return r;
            }
        }
        return book.front().recipes.front();
    };
    const BookRecipe& planks = find("oak_planks");
    CHECK(planks.id == "oak_planks");
    CHECK(recipeGridCells(BookRecipe{"x", S("stone"), 1, 1, {planks.ingredients[0]}}, 3, 3) == std::vector<int>{4});  // (a 1x1 in the middle of a 3x3)
    const auto grid = [](Rig& r) { return std::vector<Slot*>{&r.menu->slot(1), &r.menu->slot(2), &r.menu->slot(3), &r.menu->slot(4)}; };
    {
        Rig r;
        r.inventory.item(5) = S("oak_log", 3);
        CHECK(placeRecipe(planks, grid(r), 2, 2, grid(r), r.inventory, false, false, nullptr) == PlaceResult::Placed);
        CHECK_SLOT(r, 1, "oak_logx1");
        CHECK_SLOT(r, kRes, "oak_planksx4");
        CHECK(placeRecipe(planks, grid(r), 2, 2, grid(r), r.inventory, false, false, nullptr) == PlaceResult::Placed);  // the same again: one more
        CHECK_SLOT(r, 1, "oak_logx2");
        CHECK(placeRecipe(planks, grid(r), 2, 2, grid(r), r.inventory, true, false, nullptr) == PlaceResult::Placed);  // shift: all of them
        CHECK_SLOT(r, 1, "oak_logx3");
        CHECK(r.inventory.countOf(itemNamed("oak_log")) == 0);
    }
    {  // nothing to make it from: the grid is emptied and the ghost shown
        Rig r;
        r.put(2, S("stone", 2));
        CHECK(placeRecipe(planks, grid(r), 2, 2, grid(r), r.inventory, false, false, nullptr) == PlaceResult::Ghost);
        CHECK_SLOT(r, 2, "-");
        CHECK(r.inventory.countOf(itemNamed("stone")) == 2);
    }
}

std::uint64_t countOccurrences(const std::filesystem::path& dir, const std::string& needle) {
    std::uint64_t n = 0;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::ifstream in(it->path());
        std::stringstream ss;
        ss << in.rdbuf();
        if (ss.str().find(needle) != std::string::npos) ++n;
    }
    return n;
}

void test_creative_tabs_real(const std::filesystem::path& dataDir, const ItemRegistry& items);
void test_item_names_real(const std::filesystem::path& assetsRoot);
void test_item_icons_real(const std::filesystem::path& assetsRoot, const std::shared_ptr<const BlockRegistry>& blocks);

// Plants and two-block blocks: what keeps them standing (BlockSupport), from the game's own class and tag files.
void test_block_support_real(const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto support = BlockSupport::loadFromGameData(dataDir, blocks, error);
    CHECK(support != nullptr);
    if (!support) {
        std::printf("  block support failed: %s\n", error.c_str());
        return;
    }
    const auto b = [&](const char* text) {
        const auto s = blocks.parse(text);
        CHECK(s.has_value());
        return s.value_or(Block::Air);
    };
    std::map<std::array<int, 3>, Block> world;
    const BlockSupport::Reader at = [&](int x, int y, int z) {
        const auto it = world.find({x, y, z});
        return it == world.end() ? Block::Air : it->second;
    };
    const Block air = Block::Air;
    const Block lower = b("tall_grass[half=lower]"), upper = b("tall_grass[half=upper]");
    CHECK(support->isDoubleHalf(lower) && support->isLowerHalf(lower) && !support->isLowerHalf(upper) && support->upperHalf(lower) == upper);
    CHECK(!support->isDoubleHalf(b("oak_stairs[half=top]")) && !support->isDoubleHalf(b("stone")) && support->isDoubleHalf(b("oak_door[half=upper]")));
    CHECK(support->isDoubleHalf(b("sunflower[half=lower]")) && support->isDoubleHalf(b("rose_bush[half=upper]")));

    // A fence gate sinks between walls, along its own line only.
    world[{1, 5, 0}] = b("cobblestone_wall");
    CHECK(support->withConnections(b("oak_fence_gate[facing=north]"), 0, 5, 0, at) == b("oak_fence_gate[facing=north,in_wall=true]"));
    CHECK(support->withConnections(b("oak_fence_gate[facing=east,in_wall=true]"), 0, 5, 0, at) == b("oak_fence_gate[facing=east]"));
    world.erase({1, 5, 0});

    // Soil: grass, dirt and farmland carry flowers; stone and sand do not; crops want farmland; dead bushes like sand.
    world[{0, 0, 0}] = b("grass_block");
    world[{5, 0, 0}] = b("stone");
    world[{6, 0, 0}] = b("sand");
    world[{7, 0, 0}] = b("farmland");
    CHECK(support->canSurvive(b("poppy"), 0, 1, 0, at) && !support->canSurvive(b("poppy"), 5, 1, 0, at) && !support->canSurvive(b("poppy"), 6, 1, 0, at));
    CHECK(support->canSurvive(b("short_grass"), 0, 1, 0, at) && support->canSurvive(b("oak_sapling"), 0, 1, 0, at) && support->canSurvive(lower, 0, 1, 0, at));
    CHECK(!support->canSurvive(lower, 5, 1, 0, at) && !support->canSurvive(b("wheat"), 0, 1, 0, at) && support->canSurvive(b("wheat"), 7, 1, 0, at));
    CHECK(support->canSurvive(b("dead_bush"), 6, 1, 0, at) && !support->canSurvive(b("dead_bush"), 5, 1, 0, at));
    CHECK(support->canSurvive(b("stone"), 5, 1, 0, at) && support->canSurvive(b("torch"), 5, 1, 0, at));  // not a plant: left alone

    // A tall plant on the grass: both halves stay while both are there.
    world[{0, 1, 0}] = lower;
    world[{0, 2, 0}] = upper;
    CHECK(support->afterNeighborChange(lower, 0, 1, 0, at) == lower && support->afterNeighborChange(upper, 0, 2, 0, at) == upper);
    // The bottom half is broken: the top half goes (this was the bug: it stayed floating in the air).
    world[{0, 1, 0}] = air;
    CHECK(support->afterNeighborChange(upper, 0, 2, 0, at) == air);
    // The top half is broken: the bottom half goes.
    world[{0, 1, 0}] = lower;
    world[{0, 2, 0}] = air;
    CHECK(support->afterNeighborChange(lower, 0, 1, 0, at) == air);
    // The ground under a tall plant is broken: its lower half goes, then (on that change) its upper half.
    world[{0, 2, 0}] = upper;
    world[{0, 0, 0}] = air;
    CHECK(support->afterNeighborChange(lower, 0, 1, 0, at) == air);
    world[{0, 1, 0}] = air;
    CHECK(support->afterNeighborChange(upper, 0, 2, 0, at) == air);
    {  // A bell between two walls hangs on both, on the one that is left, then on none.
        const Block one = b("bell[attachment=single_wall,facing=east]"), both = b("bell[attachment=double_wall,facing=east]");
        world[{21, 1, 0}] = b("stone");
        CHECK(support->afterNeighborChange(one, 20, 1, 0, at) == one);
        world[{19, 1, 0}] = b("stone");
        CHECK(support->afterNeighborChange(one, 20, 1, 0, at) == both);
        world[{21, 1, 0}] = air;
        CHECK(support->afterNeighborChange(both, 20, 1, 0, at) == b("bell[attachment=single_wall,facing=west]"));
        world[{19, 1, 0}] = air;
        CHECK(support->afterNeighborChange(both, 20, 1, 0, at) == air);
    }
    // A flower whose soil goes pops off; a stone block never does; air stays air.
    world[{0, 1, 0}] = b("poppy");
    CHECK(support->afterNeighborChange(b("poppy"), 0, 1, 0, at) == air);
    CHECK(support->afterNeighborChange(b("stone"), 0, 1, 0, at) == b("stone") && support->afterNeighborChange(air, 0, 1, 0, at) == air);
    // A door is two blocks as well, on any floor.
    const Block doorLower = b("oak_door[half=lower]"), doorUpper = b("oak_door[half=upper]");
    world.clear();
    world[{0, 0, 0}] = b("stone");
    world[{0, 1, 0}] = doorLower;
    CHECK(support->afterNeighborChange(doorLower, 0, 1, 0, at) == air);  // its upper half is missing
    world[{0, 2, 0}] = doorUpper;
    CHECK(support->afterNeighborChange(doorLower, 0, 1, 0, at) == doorLower && support->afterNeighborChange(doorUpper, 0, 2, 0, at) == doorUpper);

    // Panes and fences join what is beside them (Ty's Wii run: a placed pane stood alone): a pane joins stone, another pane and a wall, not leaves.
    world.clear();
    world[{1, 0, 0}] = b("stone");
    world[{-1, 0, 0}] = b("iron_bars");
    world[{0, 0, -1}] = b("oak_leaves");
    world[{0, 0, 1}] = b("cobblestone_wall");
    CHECK(support->withConnections(b("glass_pane"), 0, 0, 0, at) == b("glass_pane[east=true,west=true,north=false,south=true]"));
    // An oak fence joins a birch fence and a gate side on, not a nether brick fence, a gate end on or a pane.
    world[{1, 0, 0}] = b("birch_fence");
    world[{-1, 0, 0}] = b("nether_brick_fence");
    world[{0, 0, -1}] = b("oak_fence_gate[facing=east]");
    world[{0, 0, 1}] = b("glass_pane");
    CHECK(support->withConnections(b("oak_fence"), 0, 0, 0, at) == b("oak_fence[east=true,west=false,north=true,south=false]"));
    world[{0, 0, -1}] = b("oak_fence_gate[facing=north]");
    CHECK(support->withConnections(b("oak_fence"), 0, 0, 0, at) == b("oak_fence[east=true]"));
    // A wall joins a wall, a full block and a gate side on, not a fence; its arms are low, tall under a full block above, and its post stays up
    // at an end, corner or T, but not on a straight run or a cross unless a torch (#wall_post_override) is on it; never on a tall straight run.
    world.clear();
    world[{1, 0, 0}] = b("stone");
    world[{0, 0, 1}] = b("cobblestone_wall");
    world[{-1, 0, 0}] = b("oak_fence");
    world[{0, 0, -1}] = b("oak_fence_gate[facing=east]");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[north=low,east=low,south=low]"));
    world[{0, 1, 0}] = b("stone");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[north=tall,east=tall,south=tall]"));
    world.clear();
    world[{0, 0, -1}] = b("cobblestone_wall");
    world[{0, 0, 1}] = b("cobblestone_wall");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[north=low,south=low,up=false]"));
    // StructureTemplate.updateShapeAtEdge: a fence placed beside one that stood there joins it, and is joined; a carpet takes an arm up a new trunk,
    // podzol under snow turns snowy.
    {
        std::map<std::array<int, 3>, Block> put = {{{0, 0, 0}, b("oak_fence")}, {{1, 0, 0}, b("oak_fence")}, {{0, 0, 5}, b("pale_moss_carpet")}, {{1, 0, 5}, b("pale_oak_log")},
                                                   {{0, -1, 5}, b("dirt")}, {{0, 0, 9}, b("podzol")}, {{0, 1, 9}, b("snow")}};
        const auto there = [&](int x, int y, int z) { const auto i = put.find({x, y, z}); return i == put.end() ? b("air") : i->second; };
        support->updateShapeAtEdge({{1, 0, 0}, {1, 0, 5}, {0, 0, 9}}, there, [&](int x, int y, int z, Block now) { put[{x, y, z}] = now; });
        CHECK((put[{0, 0, 0}] == b("oak_fence[east=true]") && put[{1, 0, 0}] == b("oak_fence[west=true]")));
        CHECK((put[{0, 0, 5}] == b("pale_moss_carpet[east=low]")));
        CHECK((put[{0, 0, 9}] == b("podzol[snowy=true]")));
    }
    world[{0, 1, 0}] = b("torch");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[north=low,south=low]"));
    world[{0, 1, 0}] = b("stone");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[north=tall,south=tall,up=false]"));
    world.erase({0, 1, 0});
    world[{1, 0, 0}] = b("cobblestone_wall");
    world[{-1, 0, 0}] = b("cobblestone_wall");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[north=low,east=low,south=low,west=low,up=false]"));
    // A wall joins iron bars and a pane beside it, as Horizon's wall_connects_to does (its vanilla rule takes IronBars).
    world.clear();
    world[{1, 0, 0}] = b("glass_pane");
    world[{-1, 0, 0}] = b("iron_bars");
    CHECK(support->withConnections(b("cobblestone_wall"), 0, 0, 0, at) == b("cobblestone_wall[east=low,west=low,up=false]"));
    // Stairs turn a corner with the stairs behind (an outer one) or in front (an inner one), of the same half only, and not where the next stairs
    // carry the row straight on.
    const Block east = b("oak_stairs[facing=east]");
    world.clear();
    world[{1, 0, 0}] = b("stone_stairs[facing=north]");
    CHECK(support->withConnections(east, 0, 0, 0, at) == b("oak_stairs[facing=east,shape=outer_left]"));
    world[{0, 0, 1}] = east;
    CHECK(support->withConnections(east, 0, 0, 0, at) == east);
    world.clear();
    world[{1, 0, 0}] = b("stone_stairs[facing=north,half=top]");
    CHECK(support->withConnections(east, 0, 0, 0, at) == east);
    world[{-1, 0, 0}] = b("stone_stairs[facing=south]");
    CHECK(support->afterNeighborChange(east, 0, 0, 0, at) == b("oak_stairs[facing=east,shape=inner_right]"));
    // A neighbour going takes the side away again (afterNeighborChange); other blocks are left as they are.
    world.clear();
    CHECK(support->afterNeighborChange(b("glass_pane[east=true]"), 0, 0, 0, at) == b("glass_pane"));
    CHECK(support->withConnections(b("stone"), 0, 0, 0, at) == b("stone"));
}

void test_item_registry_and_recipes_real(const std::filesystem::path& dataDir) {
    std::string error;
    const auto start = std::chrono::steady_clock::now();
    const auto blocks = BlockRegistry::loadFromGameData(dataDir, std::filesystem::temp_directory_path() / "falcon_items_test_cache", error);
    if (!blocks) {
        std::printf("  (item tests with the game data skipped: %s)\n", error.c_str());
        return;
    }
    const std::filesystem::path itemCache = std::filesystem::temp_directory_path() / "falcon_items_test_cache";
    std::error_code ignored;
    std::filesystem::remove(itemCache / "items.cache", ignored);
    std::filesystem::remove(itemCache / "recipes.cache", ignored);
    const auto itemsStart = std::chrono::steady_clock::now();
    const auto items = ItemRegistry::loadFromGameData(dataDir, itemCache, blocks.get(), error);
    std::printf("  item registry from items.json: %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - itemsStart).count());
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    CHECK(items != nullptr);
    if (!items) {
        std::printf("  item registry failed: %s\n", error.c_str());
        return;
    }
    std::printf("  item registry + block registry (cached) loaded in %.0f ms\n", loadMs);
    const auto itemStart = std::chrono::steady_clock::now();
    std::string error2;
    const auto again = ItemRegistry::loadFromGameData(dataDir, itemCache, blocks.get(), error2);
    std::printf("  item registry from items.cache: %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - itemStart).count());
    CHECK(again != nullptr && again->size() == items->size());
    if (again) {
        bool same = true;
        for (std::size_t i = 0; i < items->size(); ++i) {
            const ItemType& a = items->items()[i];
            const ItemType& b = again->items()[i];
            if (a.name != b.name || a.maxStack != b.maxStack || a.maxDamage != b.maxDamage || a.translationKey != b.translationKey || a.itemModel != b.itemModel ||
                a.rarity != b.rarity || a.food.has_value() != b.food.has_value() || a.toolRules.size() != b.toolRules.size() || a.armor != b.armor ||
                a.equipSlot != b.equipSlot || a.fuelBurnTicks != b.fuelBurnTicks || a.blockIndex != b.blockIndex || a.attackDamageBonus != b.attackDamageBonus) {
                same = false;
            }
        }
        CHECK(same);
    }

    CHECK(items->isFromGameData() && items->size() == 1686);
    const auto get = [&](const char* name) -> const ItemType& { return items->item(items->find(name).value()); };
    CHECK(get("air").protocolId == 0 && get("stone").protocolId == 1 && get("diamond_pickaxe").protocolId == 1075 && get("apple").protocolId == 1030);
    CHECK(get("stone").maxStack == 64 && get("stone").maxDamage == 0 && get("stone").translationKey == "block.minecraft.stone");
    CHECK(get("diamond_pickaxe").maxDamage == 1561 && get("diamond_pickaxe").maxStack == 1 && get("diamond_pickaxe").isTool);
    CHECK(std::abs(get("diamond_pickaxe").attackDamage() - 5.0f) < 1e-5f && std::abs(get("diamond_pickaxe").attackSpeed() - 1.2f) < 1e-3f);
    CHECK(get("diamond_pickaxe").toolRules.size() == 2 && get("diamond_pickaxe").toolRules[1].blocks == "#minecraft:mineable/pickaxe" &&
          get("diamond_pickaxe").toolRules[1].hasSpeed && std::abs(get("diamond_pickaxe").toolRules[1].speed - 8.0f) < 1e-5f);
    CHECK(get("diamond_sword").toolDamagePerBlock == 2 && get("diamond_sword").maxDamage == 1561);
    for (const char* weapon : {"wooden_sword", "copper_sword", "netherite_sword", "mace", "trident"}) CHECK(!get(weapon).breaksInCreative());
    for (const char* other : {"diamond_axe", "diamond_pickaxe", "iron_spear", "bow", "stick", "shears", "stone"}) CHECK(get(other).breaksInCreative());
    CHECK(get("apple").food && get("apple").food->nutrition == 4 && std::abs(get("apple").food->saturation - 2.4f) < 1e-5f && !get("apple").food->canAlwaysEat);
    {  // what the foods and drinks do is built in: the same as the game's data says, for every item
        std::ifstream in(dataDir / "items.json");
        const auto doc = nlohmann::json::parse(in, nullptr, false);
        const auto plain = [](std::string s) { return s.starts_with("minecraft:") ? s.substr(10) : s; };
        int some = 0;
        for (const ItemType& t : items->items()) {
            ConsumeEffects want;
            const auto entry = doc.find("minecraft:" + t.name);
            if (entry != doc.end() && entry->contains("minecraft:consumable")) {
                for (const auto& c : (*entry)["minecraft:consumable"].value("on_consume_effects", nlohmann::json::array())) {
                    const std::string type = plain(c.at("type"));
                    ++some;
                    if (type == "clear_all_effects") want.clearAll = true;
                    else if (type == "remove_effects") want.cure = plain(c.at("effects"));
                    else if (type == "teleport_randomly") want.teleport = !c.contains("diameter");
                    else if (type == "apply_effects") {
                        want.chance = c.value("probability", 1.0f);
                        for (const auto& e : c.at("effects")) want.give.push_back({plain(e.at("id")), e.value("amplifier", 0), e.value("duration", 0), e.value("show_icon", true)});
                    } else CHECK(type == "play_sound" && t.name == "ominous_bottle");  // (completeUsingItem's own)
                }
            }
            const ConsumeEffects have = consumeEffects(t.name);
            CHECK(have.clearAll == want.clearAll && have.cure == want.cure && have.teleport == want.teleport && have.chance == want.chance && have.give.size() == want.give.size());
            for (std::size_t i = 0; i < std::min(have.give.size(), want.give.size()); ++i) {
                const StatusEffect &a = have.give[i], &b = want.give[i];
                CHECK(a.id == b.id && a.amplifier == b.amplifier && a.duration == b.duration && a.showIcon == b.showIcon);
            }
        }
        CHECK(some == 11);
    }
    CHECK(get("golden_apple").food && get("golden_apple").food->canAlwaysEat && get("stone").food == std::nullopt);
    CHECK(std::abs(get("iron_chestplate").armor - 6.0f) < 1e-5f && get("iron_chestplate").armorSlot == EquipSlot::Chest &&
          get("iron_chestplate").equipSlot == EquipSlot::Chest && get("iron_chestplate").maxDamage == 240);
    CHECK(get("iron_helmet").equipSlot == EquipSlot::Head && get("iron_boots").equipSlot == EquipSlot::Feet && get("iron_leggings").equipSlot == EquipSlot::Legs);
    CHECK(get("shield").equipSlot == EquipSlot::OffHand && get("shield").maxDamage == 336);
    CHECK(get("ender_pearl").maxStack == 16 && get("bucket").maxStack == 16 && get("water_bucket").maxStack == 1 && get("oak_sign").maxStack == 16);
    CHECK(get("enchanted_golden_apple").rarity == Rarity::Rare && get("elytra").rarity == Rarity::Epic && get("stone").rarity == Rarity::Common);
    CHECK(get("coal").fuelBurnTicks == 1600 && get("oak_planks").fuelBurnTicks == 300 && get("stick").fuelBurnTicks == 100 &&
          get("lava_bucket").fuelBurnTicks == 20000 && get("oak_boat").fuelBurnTicks == 1200 && get("stone").fuelBurnTicks == 0);
    CHECK(get("stick").translationKey == "item.minecraft.stick" && get("stick").itemModel == "stick");
    // Block items know their block, and the other way round.
    CHECK(get("stone").blockIndex == blocks->findBlock("stone").value() && get("oak_stairs").blockIndex == blocks->findBlock("oak_stairs").value());
    CHECK(get("diamond_pickaxe").blockIndex == -1 && get("torch").blockIndex == blocks->findBlock("torch").value());
    CHECK(items->itemOfBlock(blocks->findBlock("wall_torch").value()) == items->find("torch").value());
    CHECK(items->itemOfBlock(blocks->findBlock("stone").value()) == items->find("stone").value() && items->itemOfBlock(blocks->findBlock("air").value()) == Item::Air);
    CHECK(items->blockOf(items->find("grass_block").value()) == blocks->findBlock("grass_block"));
    CHECK(!items->find("not_an_item") && items->find("minecraft:apple") == items->find("apple"));

    installBlockRegistry(blocks);
    installItemRegistry(items);
    {  // 26.4.1: a jukebox under a chest takes its discs in turn, round to the first, over what is no disc
        SimpleContainer discs(27);
        CHECK(nextPlaylistDisc(discs, -1) == -1);
        discs.item(2) = S("music_disc_cat");
        discs.item(3) = S("stone");
        discs.item(20) = S("music_disc_13");
        CHECK(nextPlaylistDisc(discs, -1) == 2 && nextPlaylistDisc(discs, 2) == 20 && nextPlaylistDisc(discs, 20) == 2);
        discs.item(20) = ItemStack();
        CHECK(nextPlaylistDisc(discs, 2) == 2);
        RemoteMenuKind kind;
        int rows = 0;
        CHECK(remoteMenuKindOf("jukebox", kind, rows) && kind == RemoteMenuKind::Chest && rows == 3);
    }
    // 26.4.1: an awkward potion with an ice ball gives Freezing, longer with redstone; plain water nothing of use
    const ItemStack cold = brewingMix(S("ice_ball"), makePotionStack("potion", "awkward"));
    CHECK(potionNameOf(cold) == "freezing" && potionNameOf(brewingMix(S("redstone"), cold)) == "long_freezing" && potionNameOf(brewingMix(S("ice_ball"), makePotionStack("potion", "water"))) == "mundane");

    // Recipes from the game's own files.
    const auto recipeStart = std::chrono::steady_clock::now();
    std::string recipeError;
    const auto recipes = RecipeManager::loadFromGameData(dataDir, itemCache, *items, recipeError);
    const double recipeMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - recipeStart).count();
    CHECK(recipes != nullptr);
    if (!recipes) {
        std::printf("  recipes failed: %s\n", recipeError.c_str());
        return;
    }
    std::printf("  %zu crafting recipes + %zu item tags loaded in %.0f ms\n", recipes->recipeCount(), recipes->tags().size(), recipeMs);
    const std::filesystem::path recipeDir = dataDir / "data" / "minecraft" / "recipe";
    CHECK(recipes->shaped().size() == countOccurrences(recipeDir, "\"minecraft:crafting_shaped\""));
    CHECK(recipes->shapeless().size() == countOccurrences(recipeDir, "\"minecraft:crafting_shapeless\""));
    CHECK(recipes->transmute().size() == countOccurrences(recipeDir, "\"minecraft:crafting_transmute\""));
    {  // map cloning: a filled map and one to eight empty ones, that many copies more of the same map
        ItemStack chart(itemNamed("filled_map"), 1);
        chart.components = "[map_id=7]";
        const ItemStack blank(itemNamed("map"), 1);
        const auto made = recipes->find(CraftingInput::fromGrid(3, 1, {blank, chart, blank}));
        CHECK(made && made->result.item == chart.item && made->result.count == 3 && made->result.components == chart.components);
        CHECK(!recipes->find(CraftingInput::fromGrid(3, 1, {chart, chart, blank})));
    }
    CHECK(recipes->tags().contains("planks") && recipes->tags().items("minecraft:planks").size() >= 12);
    CHECK(recipes->tags().items("logs").size() > 40);  // nested tags are resolved

    const auto c2 = [&](std::vector<ItemStack> g) { return craft(*recipes, 2, 2, g); };
    std::vector<ItemStack> g(4);
    setOne(g, 0, "oak_log");
    CHECK(c2(g) == "oak_planksx4");
    g = std::vector<ItemStack>(4);
    setOne(g, 3, "spruce_log");
    CHECK(c2(g) == "spruce_planksx4");
    g = std::vector<ItemStack>(4);
    setOne(g, 2, "stripped_birch_wood");
    CHECK(c2(g) == "birch_planksx4");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "oak_planks");
    setOne(g, 2, "oak_planks");
    CHECK(c2(g) == "stickx4");
    g = std::vector<ItemStack>(4);
    setOne(g, 1, "birch_planks");
    setOne(g, 3, "spruce_planks");  // any planks make sticks
    CHECK(c2(g) == "stickx4");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "oak_planks");
    setOne(g, 1, "birch_planks");
    setOne(g, 2, "spruce_planks");
    setOne(g, 3, "oak_planks");
    CHECK(c2(g) == "crafting_tablex1");
    g[3] = ItemStack();
    CHECK(c2(g) == "-");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "oak_planks");
    setOne(g, 3, "oak_planks");  // a diagonal pair: nothing
    CHECK(c2(g) == "-");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "oak_planks");
    setOne(g, 1, "oak_planks");  // a row of two: a pressure plate
    CHECK(c2(g) == "oak_pressure_platex1");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "blue_dye");
    setOne(g, 1, "red_dye");
    setOne(g, 3, "pink_dye");
    CHECK(c2(g) == "magenta_dyex3");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "bone_meal");
    CHECK(c2(g) == "white_dyex1");
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "red_dye");
    setOne(g, 1, "red_dye");
    CHECK(c2(g) == "-");  // two red dyes: no recipe uses them
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "gold_ingot");
    setOne(g, 1, "gold_ingot");
    setOne(g, 2, "gold_ingot");
    setOne(g, 3, "gold_ingot");
    CHECK(c2(g) == "-");

    // 3x3 recipes (for the crafting table to come): shapes and mirroring.
    std::vector<ItemStack> g3(9);
    for (int i : {0, 1, 2, 3, 5, 6, 7, 8}) setOne(g3, i, "oak_planks");
    CHECK(craft(*recipes, 3, 3, g3) == "chestx1");
    g3 = std::vector<ItemStack>(9);
    for (int i : {0, 1, 2}) setOne(g3, i, "cobblestone");
    setOne(g3, 4, "stick");
    setOne(g3, 7, "stick");
    CHECK(craft(*recipes, 3, 3, g3) == "stone_pickaxex1");
    g3 = std::vector<ItemStack>(9);
    for (int i : {0, 3, 4, 6, 7, 8}) setOne(g3, i, "oak_planks");  // stairs, one way
    CHECK(craft(*recipes, 3, 3, g3).rfind("oak_stairsx4", 0) == 0);
    g3 = std::vector<ItemStack>(9);
    for (int i : {2, 4, 5, 6, 7, 8}) setOne(g3, i, "oak_planks");  // the mirrored way
    CHECK(craft(*recipes, 3, 3, g3).rfind("oak_stairsx4", 0) == 0);
    g3 = std::vector<ItemStack>(9);
    for (int i : {0, 1, 2, 3, 5, 6, 7, 8}) setOne(g3, i, "cobblestone");
    CHECK(craft(*recipes, 3, 3, g3) == "furnacex1");
    g3 = std::vector<ItemStack>(9);  // a chest ring with a hole in it: no
    for (int i : {0, 1, 2, 3, 5, 6, 7}) setOne(g3, i, "oak_planks");
    CHECK(craft(*recipes, 3, 3, g3) == "-");
    // transmute: a dye and a bundle
    g = std::vector<ItemStack>(4);
    setOne(g, 0, "white_bundle");
    setOne(g, 1, "red_dye");
    CHECK(c2(g) == "red_bundlex1");

    // The cached copy has the same recipes and finds the same results.
    {
        const auto cacheStart = std::chrono::steady_clock::now();
        std::string cacheError;
        const auto cached = RecipeManager::loadFromGameData(dataDir, itemCache, *items, cacheError);
        std::printf("  recipes from recipes.cache: %.1f ms\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cacheStart).count());
        CHECK(cached && cached->isFromCache() && cached->recipeCount() == recipes->recipeCount() && cached->shaped().size() == recipes->shaped().size());
        if (cached) {
            std::vector<ItemStack> cg(4);
            setOne(cg, 0, "oak_planks");
            setOne(cg, 2, "oak_planks");
            CHECK(craft(*cached, 2, 2, cg) == "stickx4");
            std::vector<ItemStack> tg(9);
            for (int i : {0, 1, 2, 3, 5, 6, 7, 8}) setOne(tg, i, "oak_planks");
            CHECK(craft(*cached, 3, 3, tg) == "chestx1");
            // The recipe book's categories and groups come through the cache: bricks are building blocks; the furnace's iron ingots are one button.
            const auto all = [](const std::string&) { return true; };
            bool bricks = false;
            for (const RecipeCollection& c : recipeBookCollections(*cached, RecipeBookType::Crafting, all)) bricks = bricks || (c.recipes.front().id == "bricks" && c.category == RecipeCategory::Building);
            CHECK(bricks);
            std::size_t ingots = 0;
            for (const RecipeCollection& c : recipeBookCollections(*cached, RecipeBookType::Furnace, all)) {
                if (c.recipes.front().result.type().name == "iron_ingot") ingots = std::max(ingots, c.recipes.size());
            }
            CHECK(ingots >= 3);
            // The transmute recipes (dyed shulker boxes, bundles) are listed as one button per dye group of sixteen.
            std::size_t shulkers = 0, bundles = 0;
            for (const RecipeCollection& c : recipeBookCollections(*cached, RecipeBookType::Crafting, all)) {
                const std::string name = c.recipes.front().result.type().name;
                if (name.find("shulker_box") != std::string::npos) shulkers = std::max(shulkers, c.recipes.size());
                if (name.find("bundle") != std::string::npos) bundles = std::max(bundles, c.recipes.size());
            }
            CHECK(shulkers == 16 && bundles == 16);
            // Inventory.isUsableForCrafting: a filled shulker box counts for the book (its contents are components).
            Inventory inv;
            ItemStack filled(*itemRegistry().find("black_shulker_box"), 1);
            filled.components = "{\"minecraft:container\":[]}";
            inv.item(0) = filled;
            CHECK(craftingStock(inv, {})[itemId(filled.item)] == 1);
            // (placeRecipe: the book's recipe puts the stack the inventory holds into the grid, with its contents)
            const auto gridSlots = [](Rig& r) { return std::vector<Slot*>{&r.menu->slot(1), &r.menu->slot(2), &r.menu->slot(3), &r.menu->slot(4)}; };
            {  // a filled shulker box (components: its contents) goes into the grid as it is, not rebuilt from its name
                Rig r;
                ItemStack box = S("black_shulker_box");
                box.components = "{\"minecraft:container\":[]}";
                r.inventory.item(5) = box;
                r.inventory.item(6) = S("red_dye");
                BookRecipe dye{"red_shulker_box", S("red_shulker_box"), 0, 0, {}};
                dye.ingredients.resize(2);
                dye.ingredients[0].items = {itemId(itemNamed("black_shulker_box"))};
                dye.ingredients[1].items = {itemId(itemNamed("red_dye"))};
                CHECK(placeRecipe(dye, gridSlots(r), 2, 2, gridSlots(r), r.inventory, false, false, nullptr) == PlaceResult::Placed);
                CHECK(gridSlots(r)[0]->getItem().components == box.components);
                CHECK(r.inventory.countOf(itemNamed("black_shulker_box")) == 0);
            }
            bool same = true;
            for (std::size_t i = 0; i < recipes->shaped().size(); ++i) {
                const ShapedRecipe& a = recipes->shaped()[i];
                const ShapedRecipe& b = cached->shaped()[i];
                if (a.id != b.id || a.width != b.width || a.height != b.height || a.symmetrical != b.symmetrical || a.result.item != b.result.item || a.result.count != b.result.count) same = false;
                for (std::size_t c = 0; c < a.cells.size() && same; ++c) same = a.cells[c].items == b.cells[c].items;
            }
            CHECK(same);
        }
    }

    {  // the special recipes: a firework star and rocket, dyed leather, a repair, a banner copied, the bucket left after milk
        const ItemStack E;
        const auto find = [&](int w, int h, const std::vector<ItemStack>& grid) { return recipes->find(CraftingInput::fromGrid(w, h, grid)); };
        const auto star = find(2, 2, {S("gunpowder"), S("red_dye"), S("fire_charge"), S("diamond")});
        CHECK(star && star->result.type().name == "firework_star" && componentValue(star->result.components, "firework_explosion").find("large_ball") != std::string::npos &&
              star->result.components.find("11743532") != std::string::npos && star->result.components.find("has_trail") != std::string::npos);
        const auto rocket = find(2, 2, {S("paper"), S("gunpowder"), S("gunpowder"), star ? star->result : E});
        CHECK(rocket && rocket->result.count == 3 && rocket->result.components.find("flight_duration:2") != std::string::npos && rocket->result.components.find("large_ball") != std::string::npos);
        CHECK(!find(2, 2, {S("paper"), S("gunpowder"), S("stone"), E}));
        const auto dyed = find(2, 2, {S("leather_helmet"), S("red_dye"), E, E});
        CHECK(dyed && dyed->result.tintColor == 0xB02E26 && dyed->result.components.find("dyed_color") != std::string::npos);
        ItemStack worn = S("diamond_pickaxe"), worn2 = S("diamond_pickaxe");
        worn.damage = 1000;
        worn2.damage = 1200;
        const auto repaired = find(2, 2, {worn, worn2, E, E});
        CHECK(repaired && repaired->result.damage == 561);
        setEnchantments(worn, {{"sharpness", 3}, {"vanishing_curse", 1}});
        const auto cursed = find(2, 2, {worn, worn2, E, E});
        CHECK(cursed && enchantmentLevel(cursed->result, "vanishing_curse") == 1 && enchantmentLevel(cursed->result, "sharpness") == 0);
        ItemStack flag = S("white_banner");
        setBannerPatterns(flag, {{"cross", "red"}});
        const auto copied = find(2, 2, {flag, S("white_banner"), E, E});
        CHECK(copied && !bannerPatterns(copied->result).empty() && copied->remainders.size() == 2 && !bannerPatterns(copied->remainders[0]).empty() && copied->remainders[1].isEmpty());
        const auto cake = find(3, 3, {S("milk_bucket"), S("milk_bucket"), S("milk_bucket"), S("sugar"), S("egg"), S("sugar"), S("wheat"), S("wheat"), S("wheat")});
        // What a hopper may put in the fuel slot: what burns, and one empty bucket (not beside another).
        CHECK(furnaceTakesFuel(ItemStack(), S("coal")) && furnaceTakesFuel(ItemStack(), S("bucket")) && !furnaceTakesFuel(S("bucket"), S("bucket")) && !furnaceTakesFuel(ItemStack(), S("cobblestone")));
        CHECK(cake && cake->result.type().name == "cake" && cake->remainders[0].type().name == "bucket" && cake->remainders[3].isEmpty());
    }

    {  // furnaces: raw iron smelts (200 ticks, 0.7 experience) and blasts, food smokes, and the cache has them too
        const CookingRecipe* iron = recipes->findCooking(CookingKind::Smelting, S("raw_iron"));
        CHECK(iron != nullptr && iron->result.item == itemNamed("iron_ingot") && iron->cookingTime == 200 && std::abs(iron->experience - 0.7f) < 1e-4f);
        CHECK(recipes->findCooking(CookingKind::Blasting, S("raw_iron")) != nullptr && recipes->findCooking(CookingKind::Smoking, S("beef")) != nullptr);
        CHECK(recipes->findCooking(CookingKind::Smoking, S("raw_iron")) == nullptr && recipes->cooking().size() > 50);
        CHECK(fuelBurnTicks(S("coal"), StorageKind::Furnace) == 1600 && fuelBurnTicks(S("coal"), StorageKind::BlastFurnace) == 800 && fuelBurnTicks(S("lava_bucket"), StorageKind::Furnace) == 20000 &&
              fuelBurnTicks(S("stone"), StorageKind::Furnace) == 0);
    }
    {  // what can be eaten or drunk: the time, the animation, the sound and the bottle that is left
        const ItemType& apple = itemRegistry().item(itemNamed("apple"));
        CHECK(apple.consumable && std::abs(apple.consumeSeconds - 1.6f) < 1e-6f && apple.consumeAnimation == "eat" && apple.consumeSound == "entity.generic.eat" && apple.consumeParticles);
        const ItemType& potion = itemRegistry().item(itemNamed("potion"));
        CHECK(potion.consumable && potion.consumeAnimation == "drink" && potion.consumeSound == "entity.generic.drink" && !potion.consumeParticles && potion.useRemainder == "glass_bottle");
        const ItemType& honey = itemRegistry().item(itemNamed("honey_bottle"));
        CHECK(honey.consumable && std::abs(honey.consumeSeconds - 2.0f) < 1e-6f && honey.consumeSound == "item.honey_bottle.drink" && honey.food && honey.food->canAlwaysEat);
        CHECK(std::abs(itemRegistry().item(itemNamed("dried_kelp")).consumeSeconds - 0.8f) < 1e-6f && !itemRegistry().item(itemNamed("stone")).consumable);
    }
    // The inventory menu crafts from the real recipes too.
    installRecipeManager(recipes);
    {
        Rig r;
        r.put(1, S("birch_log", 2));
        CHECK_SLOT(r, kRes, "birch_planksx4");
        r.click(kRes, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 1, "-");
        CHECK(r.inventory.countOf(itemNamed("birch_planks")) == 8);
    }
    // The creative tabs, the names and the pictures from the game's files.
    test_creative_tabs_real(dataDir, *items);
    test_block_support_real(dataDir, *blocks);
    test_item_names_real(dataDir / "assets");
    test_item_icons_real(dataDir / "assets", blocks);
}

// ---------------------------------------------------------------------------------------------------------------

// ---------------------------------------------------------------------------------------------------------------
// The hotbar's fading item name

// FlowerPotBlock's potting names (azalea's block is its own) and the cauldron table the session's pot and cauldron uses are built on (no game data needed).
void test_pot_and_cauldron_rules() {
    CHECK(pottedBlockName("poppy") == "potted_poppy");
    CHECK(pottedBlockName("oak_sapling") == "potted_oak_sapling");
    CHECK(pottedBlockName("azalea") == "potted_azalea_bush");
    CHECK(pottedPlantItem("potted_azalea_bush") == "azalea");
    CHECK(pottedPlantItem("potted_flowering_azalea_bush") == "flowering_azalea");
    CHECK(pottedPlantItem(pottedBlockName("cactus")) == "cactus");
    CHECK(pottedPlantItem("flower_pot").empty());
    CHECK(cauldronAction("cauldron", "water_bucket") == "fill");
    CHECK(cauldronAction("water_cauldron", "leather_boots") == "wash" && cauldronAction("water_cauldron", "red_banner") == "wash" && cauldronAction("water_cauldron", "blue_shulker_box") == "wash");
    CHECK(cauldronAction("water_cauldron", "shulker_box").empty() && cauldronAction("cauldron", "leather_boots").empty());
    CHECK(cauldronAction("water_cauldron", "bucket") == "empty");
    CHECK(cauldronAction("water_cauldron", "glass_bottle") == "take");
    CHECK(cauldronAction("cauldron", "potion") == "put");
    CHECK(cauldronAction("cauldron", "bucket").empty());  // an empty bucket finds no water in an empty cauldron
    CHECK(cauldronAction("lava_cauldron", "bucket") == "empty" && cauldronAction("powder_snow_cauldron", "bucket") == "empty");
    CHECK(cauldronAction("cauldron", "lava_bucket") == "fill" && cauldronAction("water_cauldron", "powder_snow_bucket") == "fill" && cauldronAction("lava_cauldron", "water_bucket") == "fill");
    CHECK(cauldronAction("lava_cauldron", "glass_bottle").empty() && cauldronAction("powder_snow_cauldron", "potion").empty());
    CHECK(cauldronAction("cauldron", "glass_bottle").empty());
}
