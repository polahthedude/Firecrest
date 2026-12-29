// The blocks, items and biomes that went by numbers (falcon/world/old_worlds.hpp).

#include "falcon/world/old_worlds.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>

namespace falcon {
namespace {

constexpr const char* kColors[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
constexpr const char* kWoods[6] = {"oak", "spruce", "birch", "jungle", "acacia", "dark_oak"};
constexpr const char* kSix[6] = {"down", "up", "north", "south", "west", "east"};
constexpr const char* kFour[4] = {"south", "west", "north", "east"};  // (beds, repeaters, gates ...)

std::string props(std::initializer_list<std::pair<const char*, std::string>> list) {
    std::string out;
    for (const auto& [k, v] : list) out += (out.empty() ? "[" : ",") + std::string(k) + "=" + v;
    return out + "]";
}
std::string yes(int v) { return v != 0 ? "true" : "false"; }
template <std::size_t N>
std::string pick(const char* const (&list)[N], int i, int otherwise = 0) {
    return list[static_cast<std::size_t>(i >= 0 && i < static_cast<int>(N) ? i : otherwise)];
}
// (2 to 5: a chest, a furnace, a ladder; what is no side of these is north)
std::string side(int d) { return (d & 7) >= 2 && (d & 7) <= 5 ? kSix[d & 7] : "north"; }
std::string six(int d) { return (d & 7) < 6 ? kSix[d & 7] : "down"; }

std::string stairs(const std::string& name, int d) {
    static constexpr const char* kTo[4] = {"east", "west", "south", "north"};
    return name + "_stairs" + props({{"facing", kTo[d & 3]}, {"half", (d & 4) != 0 ? "top" : "bottom"}});
}
std::string slab(const std::string& name, int d, bool both) { return name + "_slab[type=" + (both ? "double" : (d & 8) != 0 ? "top" : "bottom") + "]"; }
std::string rail(const char* name, int d, bool powers) {
    static constexpr const char* kShapes[10] = {"north_south", "east_west", "ascending_east", "ascending_west", "ascending_north", "ascending_south", "south_east", "south_west", "north_west", "north_east"};
    if (!powers) return std::string(name) + "[shape=" + pick(kShapes, d) + "]";
    return std::string(name) + props({{"shape", (d & 7) < 6 ? kShapes[d & 7] : "north_south"}, {"powered", yes(d & 8)}});
}
// (a door is told by both its halves: each has what it knows, GameChunks puts them together)
std::string door(const std::string& wood, int d) {
    static constexpr const char* kTo[4] = {"east", "south", "west", "north"};
    if ((d & 8) != 0) return wood + "_door" + props({{"half", "upper"}, {"hinge", (d & 1) != 0 ? "right" : "left"}, {"powered", yes(d & 2)}});
    return wood + "_door" + props({{"half", "lower"}, {"facing", kTo[d & 3]}, {"open", yes(d & 4)}});
}
std::string trapdoor(const char* name, int d) {
    static constexpr const char* kTo[4] = {"north", "south", "west", "east"};
    return std::string(name) + "_trapdoor" + props({{"facing", kTo[d & 3]}, {"open", yes(d & 4)}, {"half", (d & 8) != 0 ? "top" : "bottom"}});
}
std::string button(const char* name, int d) {
    const int on = d & 7;
    static constexpr const char* kTo[5] = {"north", "east", "west", "south", "north"};
    return std::string(name) + "_button" + props({{"face", on == 0 ? "ceiling" : on >= 1 && on <= 4 ? "wall" : "floor"}, {"facing", pick(kTo, on)}, {"powered", yes(d & 8)}});
}
std::string lever(int d) {
    static constexpr const char* kFaces[8] = {"ceiling", "wall", "wall", "wall", "wall", "floor", "floor", "ceiling"};
    static constexpr const char* kTo[8] = {"west", "east", "west", "south", "north", "north", "west", "north"};
    return "lever" + props({{"face", kFaces[d & 7]}, {"facing", kTo[d & 7]}, {"powered", yes(d & 8)}});
}
std::string torch(const std::string& standing, const std::string& wall, int d, const std::string& lit) {
    static constexpr const char* kTo[5] = {"", "east", "west", "south", "north"};
    if (d >= 1 && d <= 4) return wall + "[facing=" + kTo[d] + (lit.empty() ? "" : ",lit=" + lit) + "]";
    return standing + (lit.empty() ? "" : "[lit=" + lit + "]");
}
std::string log(const std::string& wood, int d) {
    static constexpr const char* kAxes[3] = {"y", "x", "z"};
    return d >> 2 == 3 ? wood + "_wood" : wood + "_log[axis=" + kAxes[d >> 2] + "]";
}
std::string pillar(const std::string& name, int d) { return name + "[axis=" + (d >> 2 == 1 ? "x" : d >> 2 == 2 ? "z" : "y") + "]"; }
std::string gate(const std::string& wood, int d) { return wood + "_fence_gate" + props({{"facing", kFour[d & 3]}, {"open", yes(d & 4)}, {"powered", yes(d & 8)}}); }
std::string mushroom(const std::string& color, int d) {
    if (d == 10 || d == 15) return d == 10 ? "mushroom_stem[up=false,down=false]" : "mushroom_stem";
    const bool all = d == 14, none = d == 0 || (d > 10 && d < 14);
    const int column = (d - 1) % 3, row = (d - 1) / 3;  // (1 to 9: the cap's nine places, from the north west)
    const auto on = [&](bool here) { return yes(all || (!none && here)); };
    return color + "_mushroom_block" + props({{"up", yes(!none)}, {"down", yes(all)}, {"north", on(row == 0)}, {"south", on(row == 2)}, {"west", on(column == 0)}, {"east", on(column == 2)}});
}
constexpr const char* kStoneSlabs[8] = {"smooth_stone", "sandstone", "petrified_oak", "cobblestone", "brick", "stone_brick", "nether_brick", "quartz"};
constexpr const char* kFlowers[9] = {"poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy"};
constexpr const char* kTall[6] = {"sunflower", "lilac", "tall_grass", "large_fern", "rose_bush", "peony"};
constexpr const char* kStones[7] = {"stone", "granite", "polished_granite", "diorite", "polished_diorite", "andesite", "polished_andesite"};
constexpr const char* kInfested[6] = {"stone", "cobblestone", "stone_bricks", "mossy_stone_bricks", "cracked_stone_bricks", "chiseled_stone_bricks"};
constexpr const char* kStoneBricks[4] = {"stone_bricks", "mossy_stone_bricks", "cracked_stone_bricks", "chiseled_stone_bricks"};

// Those without anything in their data.
constexpr std::pair<int, const char*> kPlain[] = {
    {2, "grass_block"}, {4, "cobblestone"}, {7, "bedrock"}, {13, "gravel"}, {14, "gold_ore"}, {15, "iron_ore"}, {16, "coal_ore"}, {20, "glass"}, {21, "lapis_ore"}, {22, "lapis_block"},
    {25, "note_block"}, {30, "cobweb"}, {32, "dead_bush"}, {37, "dandelion"}, {39, "brown_mushroom"}, {40, "red_mushroom"}, {41, "gold_block"}, {42, "iron_block"}, {45, "bricks"},
    {47, "bookshelf"}, {48, "mossy_cobblestone"}, {49, "obsidian"}, {52, "spawner"}, {56, "diamond_ore"}, {57, "diamond_block"}, {58, "crafting_table"}, {73, "redstone_ore"},
    {74, "redstone_ore[lit=true]"}, {79, "ice"}, {80, "snow_block"}, {82, "clay"}, {85, "oak_fence"}, {87, "netherrack"}, {88, "soul_sand"}, {89, "glowstone"}, {101, "iron_bars"},
    {102, "glass_pane"}, {103, "melon"}, {110, "mycelium"}, {111, "lily_pad"}, {112, "nether_bricks"}, {113, "nether_brick_fence"}, {116, "enchanting_table"}, {119, "end_portal"},
    {121, "end_stone"}, {122, "dragon_egg"}, {123, "redstone_lamp"}, {124, "redstone_lamp[lit=true]"}, {129, "emerald_ore"}, {133, "emerald_block"}, {138, "beacon"}, {140, "flower_pot"},
    {152, "redstone_block"}, {153, "nether_quartz_ore"}, {165, "slime_block"}, {166, "barrier"}, {169, "sea_lantern"}, {172, "terracotta"}, {173, "coal_block"}, {174, "packed_ice"},
    {188, "spruce_fence"}, {189, "birch_fence"}, {190, "jungle_fence"}, {191, "dark_oak_fence"}, {192, "acacia_fence"}, {199, "chorus_plant"}, {201, "purpur_block"},
    {206, "end_stone_bricks"}, {208, "dirt_path"}, {209, "end_gateway"}, {213, "magma_block"}, {214, "nether_wart_block"}, {215, "red_nether_bricks"}, {217, "structure_void"}};
}  // namespace

std::string flatBlock(int id, int d) {
    const std::string n = std::to_string(d);
    for (const auto& [plain, name] : kPlain)
        if (plain == id) return name;
    if (id == 229) return "shulker_box[facing=" + std::string(six(d)) + "]";  // (the plain one was the purple one)
    if (id >= 219 && id <= 234) return std::string(kColors[id - 219]) + "_shulker_box[facing=" + six(d) + "]";
    if (id >= 235 && id <= 250) return std::string(kColors[id - 235]) + "_glazed_terracotta[facing=" + kFour[d & 3] + "]";
    switch (id) {
        case 1: return pick(kStones, d);
        case 3: return d == 1 ? "coarse_dirt" : d == 2 ? "podzol" : "dirt";
        case 5: return pick(kWoods, d) + "_planks";
        case 6: return pick(kWoods, d & 7) + "_sapling[stage=" + std::to_string(d >> 3) + "]";
        case 8: case 9: return "water[level=" + n + "]";
        case 10: case 11: return "lava[level=" + n + "]";
        case 12: return d == 1 ? "red_sand" : "sand";
        case 17: return log(kWoods[d & 3], d);
        case 162: return log((d & 3) == 1 ? "dark_oak" : "acacia", d);
        case 18: return std::string(kWoods[d & 3]) + "_leaves[persistent=" + yes(d & 4) + "]";
        case 161: return std::string((d & 3) == 1 ? "dark_oak" : "acacia") + "_leaves[persistent=" + yes(d & 4) + "]";
        case 19: return d == 1 ? "wet_sponge" : "sponge";
        case 23: return "dispenser" + props({{"facing", six(d)}, {"triggered", yes(d & 8)}});
        case 158: return "dropper" + props({{"facing", six(d)}, {"triggered", yes(d & 8)}});
        case 24: return d == 1 ? "chiseled_sandstone" : d == 2 ? "cut_sandstone" : "sandstone";
        case 179: return d == 1 ? "chiseled_red_sandstone" : d == 2 ? "cut_red_sandstone" : "red_sandstone";
        case 26: return "red_bed" + props({{"facing", kFour[d & 3]}, {"occupied", yes(d & 4)}, {"part", (d & 8) != 0 ? "head" : "foot"}});
        case 27: return rail("powered_rail", d, true);
        case 28: return rail("detector_rail", d, true);
        case 157: return rail("activator_rail", d, true);
        case 66: return rail("rail", d, false);
        case 29: return "sticky_piston" + props({{"facing", six(d)}, {"extended", yes(d & 8)}});
        case 33: return "piston" + props({{"facing", six(d)}, {"extended", yes(d & 8)}});
        case 34: return "piston_head" + props({{"facing", six(d)}, {"type", (d & 8) != 0 ? "sticky" : "normal"}});
        case 36: return "moving_piston" + props({{"facing", six(d)}, {"type", (d & 8) != 0 ? "sticky" : "normal"}});
        case 31: return d == 1 ? "short_grass" : d == 2 ? "fern" : "dead_bush";
        case 35: return std::string(kColors[d]) + "_wool";
        case 38: return pick(kFlowers, d);
        case 43:
            if (d == 8) return "smooth_stone";
            if (d == 9) return "smooth_sandstone";
            if (d == 15) return "smooth_quartz";
            return slab(kStoneSlabs[d & 7], d, true);
        case 44: return slab(kStoneSlabs[d & 7], d, false);
        case 46: return "tnt[unstable=" + yes(d & 1) + "]";
        case 50: return torch("torch", "wall_torch", d, "");
        case 75: return torch("redstone_torch", "redstone_wall_torch", d, "false");
        case 76: return torch("redstone_torch", "redstone_wall_torch", d, "true");
        case 51: return "fire[age=" + n + "]";
        case 53: return stairs("oak", d);
        case 67: return stairs("cobblestone", d);
        case 108: return stairs("brick", d);
        case 109: return stairs("stone_brick", d);
        case 114: return stairs("nether_brick", d);
        case 128: return stairs("sandstone", d);
        case 134: case 135: case 136: return stairs(kWoods[id - 133], d);
        case 156: return stairs("quartz", d);
        case 163: return stairs("acacia", d);
        case 164: return stairs("dark_oak", d);
        case 180: return stairs("red_sandstone", d);
        case 203: return stairs("purpur", d);
        case 54: return "chest[facing=" + side(d) + "]";
        case 130: return "ender_chest[facing=" + side(d) + "]";
        case 146: return "trapped_chest[facing=" + side(d) + "]";
        case 55: return "redstone_wire[power=" + n + "]";
        case 59: return "wheat[age=" + std::to_string(d & 7) + "]";
        case 141: return "carrots[age=" + std::to_string(d & 7) + "]";
        case 142: return "potatoes[age=" + std::to_string(d & 7) + "]";
        case 207: return "beetroots[age=" + std::to_string(d & 3) + "]";
        case 60: return "farmland[moisture=" + std::to_string(d & 7) + "]";
        case 61: return "furnace[facing=" + side(d) + "]";
        case 62: return "furnace[lit=true,facing=" + side(d) + "]";
        case 63: return "oak_sign[rotation=" + n + "]";
        case 68: return "oak_wall_sign[facing=" + side(d) + "]";
        case 64: return door("oak", d);
        case 71: return door("iron", d);
        case 193: case 194: case 195: case 196: case 197: return door(kWoods[id - 192], d);
        case 65: return "ladder[facing=" + side(d) + "]";
        case 69: return lever(d);
        case 70: return "stone_pressure_plate[powered=" + yes(d == 1) + "]";
        case 72: return "oak_pressure_plate[powered=" + yes(d == 1) + "]";
        case 77: return button("stone", d);
        case 143: return button("oak", d);
        case 78: return "snow[layers=" + std::to_string((d & 7) + 1) + "]";
        case 81: return "cactus[age=" + n + "]";
        case 83: return "sugar_cane[age=" + n + "]";
        case 84: return "jukebox[has_record=" + yes(d) + "]";
        case 86: return std::string("carved_pumpkin[facing=") + kFour[d & 3] + "]";
        case 91: return std::string("jack_o_lantern[facing=") + kFour[d & 3] + "]";
        case 90: return std::string("nether_portal[axis=") + ((d & 3) == 2 ? "z" : "x") + "]";
        case 92: return "cake[bites=" + std::to_string(d < 7 ? d : 0) + "]";
        case 93: case 94: return "repeater" + props({{"facing", kFour[d & 3]}, {"delay", std::to_string((d >> 2) + 1)}, {"powered", yes(id == 94)}});
        case 149: case 150: return "comparator" + props({{"facing", kFour[d & 3]}, {"mode", (d & 4) != 0 ? "subtract" : "compare"}, {"powered", yes(id == 150 || (d & 8) != 0)}});
        case 95: return std::string(kColors[d]) + "_stained_glass";
        case 160: return std::string(kColors[d]) + "_stained_glass_pane";
        case 159: return std::string(kColors[d]) + "_terracotta";
        case 171: return std::string(kColors[d]) + "_carpet";
        case 251: return std::string(kColors[d]) + "_concrete";
        case 252: return std::string(kColors[d]) + "_concrete_powder";
        case 96: return trapdoor("oak", d);
        case 167: return trapdoor("iron", d);
        case 97: return "infested_" + pick(kInfested, d);
        case 98: return pick(kStoneBricks, d);
        case 99: return mushroom("brown", d);
        case 100: return mushroom("red", d);
        case 104: return "pumpkin_stem[age=" + std::to_string(d & 7) + "]";
        case 105: return "melon_stem[age=" + std::to_string(d & 7) + "]";
        case 106: return "vine" + props({{"south", yes(d & 1)}, {"west", yes(d & 2)}, {"north", yes(d & 4)}, {"east", yes(d & 8)}});
        case 107: return gate("oak", d);
        case 183: case 184: case 185: return gate(kWoods[id - 182], d);
        case 186: return gate("dark_oak", d);
        case 187: return gate("acacia", d);
        case 115: return "nether_wart[age=" + std::to_string(d & 3) + "]";
        case 117: return "brewing_stand" + props({{"has_bottle_0", yes(d & 1)}, {"has_bottle_1", yes(d & 2)}, {"has_bottle_2", yes(d & 4)}});
        case 118: return d % 4 == 0 ? "cauldron" : "water_cauldron[level=" + std::to_string(d % 4) + "]";
        case 120: return "end_portal_frame" + props({{"facing", kFour[d & 3]}, {"eye", yes(d & 4)}});
        case 125: return slab(pick(kWoods, d & 7), d, true);
        case 126: return slab(pick(kWoods, d & 7), d, false);
        case 181: return d == 8 ? "smooth_red_sandstone" : slab("red_sandstone", d, true);
        case 182: return slab("red_sandstone", d, false);
        case 204: return slab("purpur", d, true);
        case 205: return slab("purpur", d, false);
        case 127: return "cocoa" + props({{"facing", kFour[d & 3]}, {"age", std::to_string(std::min(d >> 2, 2))}});
        case 131: return "tripwire_hook" + props({{"facing", kFour[d & 3]}, {"attached", yes(d & 4)}, {"powered", yes(d & 8)}});
        case 132: return "tripwire" + props({{"powered", yes(d & 1)}, {"attached", yes(d & 4)}, {"disarmed", yes(d & 8)}});
        case 137: return "command_block" + props({{"facing", six(d)}, {"conditional", yes(d & 8)}});
        case 210: return "repeating_command_block" + props({{"facing", six(d)}, {"conditional", yes(d & 8)}});
        case 211: return "chain_command_block" + props({{"facing", six(d)}, {"conditional", yes(d & 8)}});
        case 139: return d == 1 ? "mossy_cobblestone_wall" : "cobblestone_wall";
        case 144: return (d & 7) < 2 ? "skeleton_skull" : "skeleton_wall_skull[facing=" + side(d) + "]";
        case 145: return std::string(d >> 2 == 1 ? "chipped_" : d >> 2 == 2 ? "damaged_" : "") + "anvil[facing=" + kFour[d & 3] + "]";
        case 147: return "light_weighted_pressure_plate[power=" + n + "]";
        case 148: return "heavy_weighted_pressure_plate[power=" + n + "]";
        case 151: return "daylight_detector[power=" + n + "]";
        case 178: return "daylight_detector[inverted=true,power=" + n + "]";
        case 154: return "hopper" + props({{"facing", (d & 7) == 1 || (d & 7) > 5 ? "down" : six(d)}, {"enabled", yes((d & 8) == 0)}});
        case 155: return d == 1 ? "chiseled_quartz_block" : d == 2 ? "quartz_pillar[axis=y]" : d == 3 ? "quartz_pillar[axis=x]" : d == 4 ? "quartz_pillar[axis=z]" : "quartz_block";
        case 168: return d == 1 ? "prismarine_bricks" : d == 2 ? "dark_prismarine" : "prismarine";
        case 170: return pillar("hay_block", d);
        case 202: return pillar("purpur_pillar", d);
        case 216: return pillar("bone_block", d);
        case 175: return (d & 8) != 0 ? "peony[half=upper]" : pick(kTall, d) + "[half=lower]";  // (the upper one is what is under it)
        case 176: return "white_banner[rotation=" + n + "]";
        case 177: return "white_wall_banner[facing=" + side(d) + "]";
        case 198: return "end_rod[facing=" + six(d) + "]";
        case 200: return "chorus_flower[age=" + std::to_string(std::min(d, 5)) + "]";
        case 212: return "frosted_ice[age=" + std::to_string(d & 3) + "]";
        case 218: return "observer" + props({{"facing", six(d)}, {"powered", yes(d & 8)}});
        case 255: return std::string("structure_block[mode=") + (d == 0 ? "save" : d == 1 ? "load" : d == 2 ? "corner" : "data") + "]";
        default: return "air";
    }
}

// The item numbers of before 1.8, by the names 1.8 to 1.12 had. (Up to 255 they are the blocks'.)
static constexpr const char* kItems256[] = {
    "iron_shovel", "iron_pickaxe", "iron_axe", "flint_and_steel", "apple", "bow", "arrow", "coal", "diamond", "iron_ingot", "gold_ingot", "iron_sword", "wooden_sword", "wooden_shovel", "wooden_pickaxe",
    "wooden_axe", "stone_sword", "stone_shovel", "stone_pickaxe", "stone_axe", "diamond_sword", "diamond_shovel", "diamond_pickaxe", "diamond_axe", "stick", "bowl", "mushroom_stew", "golden_sword",
    "golden_shovel", "golden_pickaxe", "golden_axe", "string", "feather", "gunpowder", "wooden_hoe", "stone_hoe", "iron_hoe", "diamond_hoe", "golden_hoe", "wheat_seeds", "wheat", "bread", "leather_helmet",
    "leather_chestplate", "leather_leggings", "leather_boots", "chainmail_helmet", "chainmail_chestplate", "chainmail_leggings", "chainmail_boots", "iron_helmet", "iron_chestplate", "iron_leggings",
    "iron_boots", "diamond_helmet", "diamond_chestplate", "diamond_leggings", "diamond_boots", "golden_helmet", "golden_chestplate", "golden_leggings", "golden_boots", "flint", "porkchop", "cooked_porkchop",
    "painting", "golden_apple", "sign", "wooden_door", "bucket", "water_bucket", "lava_bucket", "minecart", "saddle", "iron_door", "redstone", "snowball", "boat", "leather", "milk_bucket", "brick", "clay_ball",
    "reeds", "paper", "book", "slime_ball", "chest_minecart", "furnace_minecart", "egg", "compass", "fishing_rod", "clock", "glowstone_dust", "fish", "cooked_fish", "dye", "bone", "sugar", "cake", "bed",
    "repeater", "cookie", "filled_map", "shears", "melon", "pumpkin_seeds", "melon_seeds", "beef", "cooked_beef", "chicken", "cooked_chicken", "rotten_flesh", "ender_pearl", "blaze_rod", "ghast_tear",
    "gold_nugget", "nether_wart", "potion", "glass_bottle", "spider_eye", "fermented_spider_eye", "blaze_powder", "magma_cream", "brewing_stand", "cauldron", "ender_eye", "speckled_melon", "spawn_egg",
    "experience_bottle", "fire_charge", "writable_book", "written_book", "emerald", "item_frame", "flower_pot", "carrot", "potato", "baked_potato", "poisonous_potato", "map", "golden_carrot", "skull",
    "carrot_on_a_stick", "nether_star", "pumpkin_pie", "fireworks", "firework_charge", "enchanted_book", "comparator", "netherbrick", "quartz", "tnt_minecart", "hopper_minecart", "prismarine_shard",
    "prismarine_crystals", "rabbit", "cooked_rabbit", "rabbit_stew", "rabbit_foot", "rabbit_hide", "armor_stand", "iron_horse_armor", "golden_horse_armor", "diamond_horse_armor", "lead", "name_tag",
    "command_block_minecart", "mutton", "cooked_mutton", "banner", "end_crystal", "spruce_door", "birch_door", "jungle_door", "acacia_door", "dark_oak_door"};
static constexpr const char* kRecords[] = {"13", "cat", "blocks", "chirp", "far", "mall", "mellohi", "stal", "strad", "ward", "11", "wait"};

std::string flatItem(const std::string& given, int& damage) {
    std::string name = given.rfind("minecraft:", 0) == 0 ? given.substr(10) : given;
    if (!name.empty() && name.find_first_not_of("0123456789") == std::string::npos) {
        const int id = std::stoi(name);
        if (id >= 2256 && id < 2268) return std::string("music_disc_") + kRecords[id - 2256];
        if (id >= 256 && id - 256 < static_cast<int>(std::size(kItems256))) name = kItems256[id - 256];
        else if (id == 145) return damage == 1 ? "chipped_anvil" : damage == 2 ? "damaged_anvil" : "anvil";
        else {
            if (id == 50 || id == 76) damage = 5;  // (a torch in the hand hangs on no wall)
            std::string text = flatBlock(id, damage);
            damage = 0;
            return text.substr(0, text.find('['));
        }
    }
    const int d = damage;
    // The families: what the number picks, and the name behind it.
    struct Family {
        const char *old, *after;
        const char* const* list;
        int size;
    };
    static constexpr const char* kLeaves2[2] = {"acacia", "dark_oak"};
    static constexpr const char* kPrismarine[3] = {"prismarine", "prismarine_bricks", "dark_prismarine"};
    static constexpr const char* kQuartz[3] = {"quartz_block", "chiseled_quartz_block", "quartz_pillar"};
    static constexpr const char* kSandstone[3] = {"sandstone", "chiseled_sandstone", "cut_sandstone"};
    static constexpr const char* kRedSandstone[3] = {"red_sandstone", "chiseled_red_sandstone", "cut_red_sandstone"};
    static constexpr const char* kSkulls[6] = {"skeleton_skull", "wither_skeleton_skull", "zombie_head", "player_head", "creeper_head", "dragon_head"};
    static constexpr const char* kFish[4] = {"cod", "salmon", "tropical_fish", "pufferfish"};
    static constexpr const char* kInfestedItems[6] = {"infested_stone", "infested_cobblestone", "infested_stone_bricks", "infested_mossy_stone_bricks", "infested_cracked_stone_bricks", "infested_chiseled_stone_bricks"};
    static constexpr const char* kGrass[3] = {"dead_bush", "short_grass", "fern"};
    static constexpr const char* kDirt[3] = {"dirt", "coarse_dirt", "podzol"};
    static constexpr const char* kSands[2] = {"sand", "red_sand"};
    static constexpr const char* kSponges[2] = {"sponge", "wet_sponge"};
    static constexpr const char* kCoal[2] = {"coal", "charcoal"};
    static constexpr const char* kApples[2] = {"golden_apple", "enchanted_golden_apple"};
    static constexpr const char* kWalls[2] = {"cobblestone_wall", "mossy_cobblestone_wall"};
    static constexpr const char* kAnvils[3] = {"anvil", "chipped_anvil", "damaged_anvil"};
    static constexpr const char* kDyes[16] = {"ink_sac", "red_dye", "green_dye", "cocoa_beans", "lapis_lazuli", "purple_dye", "cyan_dye", "light_gray_dye",
                                              "gray_dye", "pink_dye", "lime_dye", "yellow_dye", "light_blue_dye", "magenta_dye", "orange_dye", "bone_meal"};
    static constexpr Family kFamilies[] = {
        {"stone", "", kStones, 7}, {"planks", "_planks", kWoods, 6}, {"sapling", "_sapling", kWoods, 6}, {"log", "_log", kWoods, 4}, {"log2", "_log", kLeaves2, 2}, {"leaves", "_leaves", kWoods, 4},
        {"leaves2", "_leaves", kLeaves2, 2}, {"wooden_slab", "_slab", kWoods, 6}, {"stone_slab", "_slab", kStoneSlabs, 8}, {"wool", "_wool", kColors, 16}, {"carpet", "_carpet", kColors, 16},
        {"bed", "_bed", kColors, 16}, {"stained_glass", "_stained_glass", kColors, 16}, {"stained_glass_pane", "_stained_glass_pane", kColors, 16}, {"stained_hardened_clay", "_terracotta", kColors, 16},
        {"concrete", "_concrete", kColors, 16}, {"concrete_powder", "_concrete_powder", kColors, 16}, {"dye", "", kDyes, 16}, {"red_flower", "", kFlowers, 9}, {"double_plant", "", kTall, 6},
        {"tallgrass", "", kGrass, 3}, {"dirt", "", kDirt, 3}, {"sand", "", kSands, 2}, {"sponge", "", kSponges, 2}, {"coal", "", kCoal, 2}, {"golden_apple", "", kApples, 2}, {"sandstone", "", kSandstone, 3},
        {"red_sandstone", "", kRedSandstone, 3}, {"prismarine", "", kPrismarine, 3}, {"quartz_block", "", kQuartz, 3}, {"skull", "", kSkulls, 6}, {"fish", "", kFish, 4}, {"cobblestone_wall", "", kWalls, 2},
        {"anvil", "", kAnvils, 3}, {"monster_egg", "", kInfestedItems, 6}, {"stonebrick", "", kStoneBricks, 4}};
    for (const Family& f : kFamilies) {
        if (name != f.old) continue;
        damage = 0;
        return std::string(f.list[d >= 0 && d < f.size ? d : 0]) + f.after;
    }
    if (name == "cooked_fish" || name == "cooked_fished") return damage = 0, d == 1 ? "cooked_salmon" : "cooked_cod";
    if (name == "banner") return damage = 0, std::string(kColors[(15 - d) & 15]) + "_banner";
    if (name.rfind("record_", 0) == 0) return "music_disc_" + name.substr(7);
    if (name.rfind("silver_", 0) == 0) return "light_gray_" + name.substr(7);
    static constexpr std::pair<const char*, const char*> kNames[] = {
        {"boat", "oak_boat"}, {"brick_block", "bricks"}, {"deadbush", "dead_bush"}, {"end_bricks", "end_stone_bricks"}, {"fence", "oak_fence"}, {"fence_gate", "oak_fence_gate"},
        {"firework_charge", "firework_star"}, {"fireworks", "firework_rocket"}, {"golden_rail", "powered_rail"}, {"grass", "grass_block"}, {"grass_path", "dirt_path"}, {"hardened_clay", "terracotta"},
        {"lit_pumpkin", "jack_o_lantern"}, {"magma", "magma_block"}, {"melon", "melon_slice"}, {"melon_block", "melon"}, {"nether_brick", "nether_bricks"}, {"netherbrick", "nether_brick"},
        {"noteblock", "note_block"}, {"pumpkin", "carved_pumpkin"}, {"quartz_ore", "nether_quartz_ore"}, {"red_nether_brick", "red_nether_bricks"}, {"reeds", "sugar_cane"}, {"slime", "slime_block"},
        {"snow", "snow_block"}, {"snow_layer", "snow"}, {"speckled_melon", "glistering_melon_slice"}, {"stone_slab2", "red_sandstone_slab"}, {"stone_stairs", "cobblestone_stairs"},
        {"trapdoor", "oak_trapdoor"}, {"waterlily", "lily_pad"}, {"web", "cobweb"}, {"wooden_button", "oak_button"}, {"wooden_door", "oak_door"}, {"wooden_pressure_plate", "oak_pressure_plate"},
        {"yellow_flower", "dandelion"}, {"mob_spawner", "spawner"}, {"portal", "nether_portal"}, {"sign", "oak_sign"}, {"chorus_fruit_popped", "popped_chorus_fruit"}};
    for (const auto& [old, now] : kNames)
        if (name == old) return now;
    return name;
}

const char* biomeByNumber(int id) {
    static constexpr const char* kFirst[51] = {
        "ocean", "plains", "desert", "windswept_hills", "forest", "taiga", "swamp", "river", "nether_wastes", "the_end", "frozen_ocean", "frozen_river", "snowy_plains", "snowy_plains", "mushroom_fields",
        "mushroom_fields", "beach", "desert", "forest", "taiga", "windswept_hills", "jungle", "jungle", "sparse_jungle", "deep_ocean", "stony_shore", "snowy_beach", "birch_forest", "birch_forest", "dark_forest",
        "snowy_taiga", "snowy_taiga", "old_growth_pine_taiga", "old_growth_pine_taiga", "windswept_forest", "savanna", "savanna_plateau", "badlands", "wooded_badlands", "badlands", "small_end_islands",
        "end_midlands", "end_highlands", "end_barrens", "warm_ocean", "lukewarm_ocean", "cold_ocean", "warm_ocean", "deep_lukewarm_ocean", "deep_cold_ocean", "deep_frozen_ocean"};
    static constexpr std::pair<int, const char*> kRest[] = {
        {127, "the_void"}, {129, "sunflower_plains"}, {130, "desert"}, {131, "windswept_gravelly_hills"}, {132, "flower_forest"}, {133, "taiga"}, {134, "swamp"}, {140, "ice_spikes"}, {149, "jungle"},
        {151, "sparse_jungle"}, {155, "old_growth_birch_forest"}, {156, "old_growth_birch_forest"}, {157, "dark_forest"}, {158, "snowy_taiga"}, {160, "old_growth_spruce_taiga"}, {161, "old_growth_spruce_taiga"},
        {162, "windswept_gravelly_hills"}, {163, "windswept_savanna"}, {164, "windswept_savanna"}, {165, "eroded_badlands"}, {166, "wooded_badlands"}, {167, "badlands"}, {168, "bamboo_jungle"},
        {169, "bamboo_jungle"}, {170, "soul_sand_valley"}, {171, "crimson_forest"}, {172, "warped_forest"}, {173, "basalt_deltas"}, {174, "dripstone_caves"}, {175, "lush_caves"}, {177, "meadow"}, {178, "grove"},
        {179, "snowy_slopes"}, {180, "frozen_peaks"}, {181, "jagged_peaks"}, {182, "stony_peaks"}};
    if (id >= 0 && id < 51) return kFirst[id];
    for (const auto& [n, name] : kRest)
        if (n == id) return name;
    return "plains";
}

std::string currentBiome(const std::string& given) {
    const std::string n = given.rfind("minecraft:", 0) == 0 ? given.substr(10) : given;
    static constexpr std::pair<const char*, const char*> kNow[] = {
        {"badlands_plateau", "badlands"}, {"bamboo_jungle_hills", "bamboo_jungle"}, {"birch_forest_hills", "birch_forest"}, {"dark_forest_hills", "dark_forest"}, {"desert_hills", "desert"}, {"desert_lakes", "desert"},
        {"giant_spruce_taiga_hills", "old_growth_spruce_taiga"}, {"giant_spruce_taiga", "old_growth_spruce_taiga"}, {"giant_tree_taiga_hills", "old_growth_pine_taiga"}, {"giant_tree_taiga", "old_growth_pine_taiga"},
        {"gravelly_mountains", "windswept_gravelly_hills"}, {"jungle_edge", "sparse_jungle"}, {"jungle_hills", "jungle"}, {"modified_badlands_plateau", "badlands"}, {"modified_gravelly_mountains", "windswept_gravelly_hills"},
        {"modified_jungle_edge", "sparse_jungle"}, {"modified_jungle", "jungle"}, {"modified_wooded_badlands_plateau", "wooded_badlands"}, {"mountain_edge", "windswept_hills"}, {"mountains", "windswept_hills"},
        {"mushroom_field_shore", "mushroom_fields"}, {"shattered_savanna", "windswept_savanna"}, {"shattered_savanna_plateau", "windswept_savanna"}, {"snowy_mountains", "snowy_plains"},
        {"snowy_taiga_hills", "snowy_taiga"}, {"snowy_taiga_mountains", "snowy_taiga"}, {"snowy_tundra", "snowy_plains"}, {"stone_shore", "stony_shore"}, {"swamp_hills", "swamp"}, {"taiga_hills", "taiga"},
        {"taiga_mountains", "taiga"}, {"tall_birch_forest", "old_growth_birch_forest"}, {"tall_birch_hills", "old_growth_birch_forest"}, {"wooded_badlands_plateau", "wooded_badlands"}, {"wooded_hills", "forest"},
        {"wooded_mountains", "windswept_forest"}, {"lofty_peaks", "jagged_peaks"}, {"snowcapped_peaks", "frozen_peaks"}, {"deep_warm_ocean", "warm_ocean"}, {"nether", "nether_wastes"}};
    for (const auto& [old, now] : kNow)
        if (n == old) return std::string("minecraft:") + now;
    return given;
}

std::string blockByEntity(const std::string& block, const NbtTag& e) {
    const std::size_t bracket = std::min(block.find('['), block.size());
    const std::string name = block.substr(0, bracket), rest = block.substr(bracket);
    if (name == "red_bed") return kColors[e.getInt("color", 14) & 15] + std::string("_bed") + rest;
    if (name == "white_banner" || name == "white_wall_banner") return kColors[(15 - e.getInt("Base")) & 15] + name.substr(5) + rest;
    if (name == "skeleton_skull" || name == "skeleton_wall_skull") {
        static constexpr const char* kKinds[6] = {"skeleton", "wither_skeleton", "zombie", "player", "creeper", "dragon"};
        const auto kind = static_cast<std::size_t>(std::clamp<std::int64_t>(e.getInt("SkullType"), 0, 5));
        const std::string what = kind < 2 ? "skull" : "head";
        return std::string(kKinds[kind]) + (name == "skeleton_skull" ? "_" + what + "[rotation=" + std::to_string(e.getInt("Rot") & 15) + "]" : "_wall_" + what + rest);
    }
    if (name == "note_block") return "note_block[note=" + std::to_string(std::clamp<std::int64_t>(e.getInt("note"), 0, 24)) + ",powered=" + yes(static_cast<int>(e.getInt("powered"))) + "]";
    if (name == "flower_pot") {
        const NbtTag* item = e.get("Item");
        int data = static_cast<int>(e.getInt("Data"));
        if (item == nullptr) return block;
        const std::string plant = flatItem(item->type == NbtTag::Type::String ? item->text : std::to_string(item->integer), data);
        static constexpr std::string_view kPotted[] = {"dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "oxeye_daisy", "oak_sapling",
                                                       "spruce_sapling", "birch_sapling", "jungle_sapling", "acacia_sapling", "dark_oak_sapling", "red_mushroom", "brown_mushroom", "dead_bush", "fern", "cactus"};
        return std::find(std::begin(kPotted), std::end(kPotted), plant) != std::end(kPotted) ? "potted_" + plant : block;
    }
    return block;
}

}  // namespace falcon
