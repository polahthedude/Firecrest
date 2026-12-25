// The creative menu's categories in the console look: LCE's eight, every item in exactly one of them.
#include "falcon/game/creative_tabs.hpp"

#include "falcon/platform/second_screen.hpp"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <string_view>

namespace falcon {
namespace {

enum Category { kBuilding, kDecorations, kRedstone, kMaterials, kFood, kTools, kBrewing, kMisc, kCategories };

struct Place {
    Category category;
    int group;  // items of a lower group come first; in a group they keep the game's order
};

bool is(std::string_view n, std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), n) != names.end(); }
bool ends(std::string_view n, std::initializer_list<std::string_view> tails) {
    return std::any_of(tails.begin(), tails.end(), [&](std::string_view t) { return n.ends_with(t); });
}

bool redstone(std::string_view n, int& group) {
    if (is(n, {"redstone", "redstone_torch", "repeater", "comparator", "lever", "tripwire_hook", "daylight_detector", "target"})) group = 0;
    else if (is(n, {"redstone_block", "sculk_sensor", "calibrated_sculk_sensor", "sculk_shrieker", "piston", "sticky_piston", "slime_block", "honey_block", "dispenser", "dropper", "crafter", "hopper", "observer", "trapped_chest", "note_block", "redstone_lamp", "tnt"}) ||
             n.ends_with("copper_bulb")) group = 1;
    else if (ends(n, {"_button", "_pressure_plate"})) group = 2;
    else if (n.ends_with("_door")) group = 3;
    else if (n.ends_with("_trapdoor")) group = 4;
    else if (n.ends_with("_fence_gate")) group = 5;
    else if (n == "rail" || n.ends_with("_rail")) group = 6;
    else if (n == "minecart" || n.ends_with("_minecart")) group = 7;
    else if (ends(n, {"_boat", "_raft"})) group = 8;
    else if (n == "saddle" || ends(n, {"_harness", "_on_a_stick"})) group = 9;
    else return false;
    return true;
}

bool tool(std::string_view n, int& group) {
    if (ends(n, {"_shovel", "_pickaxe", "_axe", "_hoe"})) group = 0;
    else if (is(n, {"fishing_rod", "flint_and_steel", "shears", "brush", "compass", "recovery_compass", "clock", "spyglass", "map"})) group = 1;
    else if (ends(n, {"_sword", "_spear"}) || is(n, {"trident", "mace", "bow", "crossbow"})) group = 2;
    else if (is(n, {"arrow", "spectral_arrow"})) group = 3;
    else if (ends(n, {"_helmet", "_chestplate", "_leggings", "_boots"}) || is(n, {"shield", "elytra", "totem_of_undying"})) group = 4;
    else if (ends(n, {"_horse_armor", "_nautilus_armor"}) || n == "wolf_armor") group = 5;
    else if (n == "tipped_arrow") group = 6;
    else if (n == "enchanted_book") group = 7;
    else return false;
    return true;
}

bool brewing(std::string_view n, int& group) {
    if (is(n, {"glass_bottle", "nether_wart", "blaze_powder", "ghast_tear", "magma_cream", "fermented_spider_eye", "glistering_melon_slice", "rabbit_foot", "phantom_membrane", "dragon_breath"})) group = 0;
    else if (n == "potion") group = 1;
    else if (n == "splash_potion") group = 2;
    else if (n == "lingering_potion") group = 3;
    else if (n == "ominous_bottle") group = 4;
    else return false;
    return true;
}

bool decoration(std::string_view n, int& group) {
    if (is(n, {"sea_lantern", "jack_o_lantern"})) return false;  // (blocks of light, not lanterns)
    if (n.ends_with("_sapling") || is(n, {"mangrove_propagule", "azalea", "flowering_azalea"})) group = 4;
    else if (n.ends_with("_leaves")) group = 5;
    else if (n.ends_with("_wool")) group = 9;
    else if (n.ends_with("_carpet")) group = 10;
    else if (n.ends_with("_bed") || n.ends_with("_cushion")) group = 11;
    else if (n == "candle" || n.ends_with("_candle")) group = 12;
    else if (n.ends_with("_banner")) group = 13;
    else if (n.ends_with("_glazed_terracotta")) group = 14;
    else if (n == "painting") group = 15;
    else if (n == "torch" || is(n, {"soul_torch", "copper_torch", "end_rod", "ladder", "scaffolding"}) || n == "lantern" || n.ends_with("_lantern")) group = 0;
    else if (is(n, {"item_frame", "glow_item_frame", "flower_pot", "decorated_pot", "armor_stand", "bookshelf", "chiseled_bookshelf"}) || n.ends_with("_chain")) group = 1;
    else if (n.ends_with("_shelf")) group = 2;
    else if (n.ends_with("_sign")) group = 3;
    else if (ends(n, {"_head", "_skull", "_golem_statue"})) group = 8;
    else if (ends(n, {"_coral", "_coral_fan"})) group = 7;
    else if (is(n, {"cobweb", "snow", "sculk_vein", "turtle_egg", "sniffer_egg", "frogspawn", "dried_ghast", "dragon_egg", "pale_hanging_moss", "brown_mushroom", "red_mushroom", "shelf_mushroom",
                    "crimson_fungus", "warped_fungus", "short_grass", "fern", "short_dry_grass", "bush", "red_shrub", "dead_bush", "dandelion", "poppy", "blue_orchid", "allium", "azure_bluet",
                    "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy", "cornflower", "lily_of_the_valley", "torchflower", "cactus_flower", "closed_eyeblossom", "open_eyeblossom",
                    "wither_rose", "pink_petals", "wildflowers", "leaf_litter", "spore_blossom", "firefly_bush", "bamboo", "sugar_cane", "cactus", "vine", "glow_lichen", "hanging_roots", "tall_grass",
                    "large_fern", "tall_dry_grass", "sunflower", "lilac", "rose_bush", "peony", "pitcher_plant", "big_dripleaf", "small_dripleaf", "crimson_roots", "warped_roots", "nether_sprouts",
                    "weeping_vines", "twisting_vines", "chorus_plant", "chorus_flower", "lily_pad", "seagrass", "sea_pickle", "kelp"})) group = 6;
    else return false;
    return true;
}

bool material(std::string_view n, bool ingredient, int& group) {
    if (is(n, {"experience_bottle", "trial_key", "ominous_trial_key", "firework_star"})) return false;
    if (n.ends_with("_dye") || is(n, {"cocoa_beans", "ink_sac", "glow_ink_sac", "bone_meal"})) group = 2;
    else if (ends(n, {"_seeds", "_pod"})) group = 1;
    else if (n.ends_with("_banner_pattern")) group = 3;
    else if (n.ends_with("_smithing_template")) group = 4;
    else if (n.ends_with("_pottery_sherd")) group = 5;
    else if (ingredient || n == "string") group = 0;
    else return false;
    return true;
}

// The blocks: the ground, then stone and what is built of it, ores, metals, wood, glass and colours; then the shapes made of them all.
int buildingGroup(std::string_view n, bool natural, bool coloured) {
    if (n.starts_with("infested_") || is(n, {"bedrock", "reinforced_deepslate"})) return 17;
    if (n.ends_with("_stairs")) return 12;
    if (n.ends_with("_slab")) return 13;
    if (n.ends_with("_wall")) return 14;
    if (n.ends_with("_fence")) return 15;
    if (n.ends_with("_bars")) return 16;
    if (is(n, {"stone", "cobblestone", "deepslate", "grass_block", "dirt"})) return 0;
    if (n.ends_with("_ore") || n == "ancient_debris") return 3;
    if (is(n, {"coal_block", "iron_block", "gold_block", "emerald_block", "lapis_block", "diamond_block", "netherite_block", "raw_iron_block", "raw_copper_block", "raw_gold_block"})) return 4;
    if (n.find("copper") != std::string_view::npos) return 5;
    if (n.ends_with("_planks") || n == "bamboo_mosaic") return 6;
    if (ends(n, {"_log", "_wood", "_stem", "_hyphae"}) || is(n, {"bamboo_block", "stripped_bamboo_block"})) return 7;
    if (n.find("glass") != std::string_view::npos) return 8;
    if (coloured) return n.ends_with("terracotta") ? 9 : n.ends_with("_powder") ? 11 : 10;
    return natural ? 1 : 2;
}

Place placeOf(std::string_view n, std::string_view gameTab) {
    int g = 0;
    if (redstone(n, g)) return {kRedstone, g};
    if (tool(n, g)) return {kTools, g};
    if (brewing(n, g)) return {kBrewing, g};
    if (gameTab == "minecraft:food_and_drinks" && n != "milk_bucket") return {kFood, 0};
    if (decoration(n, g)) return {kDecorations, g};
    if (material(n, gameTab == "minecraft:ingredients", g)) return {kMaterials, g};
    if (is(n, {"chest", "ender_chest", "barrel", "crafting_table", "furnace"})) return {kMisc, -1};
    if (n == "goat_horn") return {kMisc, 1};
    if (n.ends_with("shulker_box")) return {kMisc, 2};
    if (n == "bucket" || n.ends_with("_bucket")) return {kMisc, 3};
    if (n == "bundle" || n.ends_with("_bundle")) return {kMisc, 5};
    if (n.starts_with("music_disc")) return {kMisc, 6};
    if (gameTab == "minecraft:spawn_eggs") return {kMisc, 7};
    const bool natural = gameTab == "minecraft:natural_blocks", coloured = gameTab == "minecraft:colored_blocks";
    if (is(n, {"egg", "brown_egg", "blue_egg", "ender_eye"})) return {kMisc, 4};
    if (is(n, {"bee_nest", "beehive"})) return {kMisc, 1};
    if ((natural || coloured || gameTab == "minecraft:building_blocks" || n.starts_with("infested_") || is(n, {"tinted_glass", "suspicious_sand", "suspicious_gravel"})))
        return {kBuilding, buildingGroup(n, natural, coloured)};
    // What stands in a base (chests, furnaces, work tables) first, then what is thrown, written in or tied on.
    return {kMisc, gameTab == "minecraft:functional_blocks" ? 0 : 4};
}

}  // namespace

std::shared_ptr<const CreativeTabs> CreativeTabs::consoleCategories(std::shared_ptr<const CreativeTabs> game, const ItemRegistry& items) {
    struct Kind {
        const char* id;
        const char* title;
        const char* icon;     // the item shown when the player's files had no LCE picture
        const char* picture;  // LCE's own
    };
    static constexpr std::array<Kind, kCategories> kKinds = {{{"console:building", "Building Blocks", "oak_planks", "lce:icon_structures"},
                                                               {"console:decorations", "Decorations", "item_frame", "lce:icon_decoration"},
                                                               {"console:redstone", "Redstone & Transportation", "powered_rail", "lce:icon_Redstone_and_Transport"},
                                                               {"console:materials", "Materials", "stick", "lce:icon_Materials"},
                                                               {"console:food", "Food", "apple", "lce:icon_food"},
                                                               {"console:tools", "Tools, Weapons & Armor", "iron_pickaxe", "lce:icon_tools"},
                                                               {"console:brewing", "Brewing", "potion", "lce:icon_brewing"},
                                                               {"console:misc", "Miscellaneous", "lava_bucket", "lce:icon_misc"}}};
    // Which of the game's tabs has an item, for what its name alone does not tell. (An item is in several: a real category goes before the redstone tab's extras.)
    std::vector<const CreativeTab*> homes(items.size());
    for (const CreativeTab& t : game->tabs_) {
        if (t.type != CreativeTabType::Category || t.id == "minecraft:op_blocks") continue;
        const bool food = t.id == "minecraft:food_and_drinks";
        for (const CreativeEntry& e : t.entries) {
            const CreativeTab*& home = homes[static_cast<std::size_t>(e.stack.item)];
            if (home == nullptr || food || home->id == "minecraft:redstone_blocks") home = &t;
        }
    }
    // Where each item goes is kept, a few KB: working it out from the names is most of the time (25 ms in Dolphin, at each opening of the menu). Main thread only.
    static std::weak_ptr<const CreativeTabs> placedFrom;
    static std::vector<Place> places;
    if (placedFrom.lock() != game || places.size() != items.size()) {
        places.assign(items.size(), Place{kCategories, 0});
        placedFrom = game;
    }
    const CreativeTab* op = game->find("minecraft:op_blocks");
    std::array<std::vector<std::pair<int, const CreativeEntry*>>, kCategories> lists;
    for (const CreativeEntry& e : game->searchEntries()) {
        if (op != nullptr && op->contains(e.stack)) continue;
        const CreativeTab* home = homes[static_cast<std::size_t>(e.stack.item)];
        Place& p = places[static_cast<std::size_t>(e.stack.item)];
        if (p.category == kCategories) p = placeOf(e.stack.type().name, home != nullptr ? std::string_view(home->id) : std::string_view());
        lists[static_cast<std::size_t>(p.category)].emplace_back(p.group, &e);
    }
    auto out = std::make_shared<CreativeTabs>();
    out->columns_ = secondScreen.there() ? 8 : 10, out->rows_ = secondScreen.there() ? 4 : 5;
    out->tabs_.reserve(kCategories + 3);
    for (std::size_t c = 0; c < kCategories; ++c) {
        CreativeTab tab;
        tab.id = kKinds[c].id;
        tab.title = kKinds[c].title;
        tab.column = static_cast<int>(c);
        tab.icon = ItemStack(items.find(kKinds[c].icon).value_or(Item::Air), 1);
        tab.picture = kKinds[c].picture;
        std::stable_sort(lists[c].begin(), lists[c].end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        tab.entries.reserve(lists[c].size());
        for (const auto& [group, e] : lists[c]) tab.entries.push_back({e->stack, {}, {}});
        out->tabs_.push_back(std::move(tab));
    }
    // LCE has none of these; armour, the search and the operator's blocks must stay in reach: small tabs under the panel.
    for (const auto& [id, column] : {std::pair<const char*, int>{"minecraft:inventory", 0}, {"minecraft:op_blocks", 1}, {"minecraft:search", 7}}) {
        const CreativeTab* t = game->find(id);
        if (t == nullptr) continue;
        CreativeTab tab;
        tab.id = t->id, tab.type = t->type, tab.title = t->title, tab.translationKey = t->translationKey, tab.icon = t->icon;
        tab.visible = t->visible, tab.permissionsOnly = t->permissionsOnly;
        tab.top = false, tab.column = column;
        if (t == op) tab.entries = t->entries;
        out->tabs_.push_back(std::move(tab));
    }
    out->game_ = std::move(game);
    return out;
}

}  // namespace falcon
