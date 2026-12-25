#include "falcon/game/use_prediction.hpp"

#include "falcon/net/remote_looks.hpp"
#include "falcon/world/mob.hpp"

#include <algorithm>
#include <initializer_list>

namespace falcon {
namespace {

bool is(std::string_view name, std::initializer_list<std::string_view> any) { return std::find(any.begin(), any.end(), name) != any.end(); }
bool ends(std::string_view name, std::initializer_list<std::string_view> any) {
    return std::any_of(any.begin(), any.end(), [&](std::string_view tail) { return name.ends_with(tail); });
}

bool isHorse(std::string_view kind) { return is(kind, {"horse", "donkey", "mule", "llama", "trader_llama", "skeleton_horse", "zombie_horse", "camel", "camel_husk"}); }
bool isNautilus(std::string_view kind) { return kind.ends_with("nautilus"); }
bool isBoat(std::string_view kind) { return ends(kind, {"_boat", "_raft"}); }
bool isAnimal(std::string_view kind) {
    return isHorse(kind) || is(kind, {"armadillo", "axolotl", "bee", "cat", "chicken", "cow", "fox", "frog", "goat", "happy_ghast", "hoglin", "mooshroom", "ocelot", "panda", "parrot", "pig", "polar_bear", "rabbit",
                                      "sheep", "sniffer", "strider", "turtle", "wolf"});
}
bool wears(const net::RemotePlayer& p, int slot) { return !p.equipment[static_cast<std::size_t>(slot)].isEmpty(); }
constexpr int kBody = 6, kSaddle = 7;

// ItemStack.interactLivingEntity: a name tag with a name on it, and what goes on when it is used on a mob (Equippable.equipOnInteract).
UseResult itemOnMob(std::string_view kind, const net::RemotePlayer& p, const UseHand& hand) {
    const std::string_view item = hand.item();
    if (item == "name_tag") return hand.held->customName.empty() || kind == "player" ? UseResult::Pass : UseResult::Success;
    if (net::remoteBaby(kind, p)) return UseResult::Pass;
    const bool saddled = (isHorse(kind) && !kind.ends_with("llama")) || is(kind, {"pig", "strider"}) || isNautilus(kind);
    if (item == "saddle") return saddled && !wears(p, kSaddle) ? UseResult::Success : UseResult::Pass;
    if (item.ends_with("_harness")) return kind == "happy_ghast" && !wears(p, kBody) ? UseResult::Success : UseResult::Pass;
    if (item.ends_with("_horse_armor")) return is(kind, {"horse", "zombie_horse"}) && !wears(p, kBody) ? UseResult::Success : UseResult::Pass;
    if (item.ends_with("_nautilus_armor")) return isNautilus(kind) && !wears(p, kBody) ? UseResult::Success : UseResult::Pass;
    if (item.ends_with("_carpet")) return kind.ends_with("llama") && !wears(p, kBody) ? UseResult::Success : UseResult::Pass;
    return UseResult::Pass;
}

// Animal.mobInteract: food is taken by the young at once; a grown one's is for the server to say.
UseResult feed(std::string_view kind, const net::RemotePlayer& p, const UseHand& hand) {
    const bool baby = net::remoteBaby(kind, p);
    if (isFoodOf(std::string(kind), std::string(hand.item()))) return baby ? UseResult::Success : UseResult::Consume;
    return baby && hand.item() == "golden_dandelion" ? UseResult::Success : UseResult::Pass;
}

UseResult mobUse(std::string_view kind, const net::RemotePlayer& p, bool ridden, const UseHand& hand) {
    const std::string_view item = hand.item();
    const bool baby = net::remoteBaby(kind, p), empty = item.empty();
    const auto bucketed = [&] { return item == "water_bucket" ? UseResult::Success : UseResult::Pass; };  // (Bucketable.bucketMobPickup)
    if (is(kind, {"villager", "wandering_trader"})) {
        if (kind == "wandering_trader") return baby ? UseResult::Pass : UseResult::Consume;
        return p.pose == 2 ? UseResult::Pass : UseResult::Success;
    }
    if (kind == "zombie_villager") return item == "golden_apple" ? UseResult::Consume : UseResult::Pass;
    if (kind == "creeper") return is(item, {"flint_and_steel", "fire_charge"}) ? UseResult::Success : UseResult::Pass;
    if (kind == "bogged") return item == "shears" && p.look(16) == 0 ? UseResult::Success : UseResult::Pass;
    if (kind == "snow_golem") return item == "shears" && (p.look(16, 16) & 16) != 0 ? UseResult::Success : UseResult::Pass;
    if (kind == "iron_golem") return item == "iron_ingot" && p.health >= 0.0f && p.health < 100.0f ? UseResult::Success : UseResult::Pass;
    if (kind == "copper_golem") return (empty && wears(p, 0)) || (item == "shears" && wears(p, kSaddle)) ? UseResult::Success : UseResult::Pass;
    if (kind == "piglin") return item == "gold_ingot" && !baby && !wears(p, 1) ? UseResult::Success : UseResult::Pass;
    if (kind == "dolphin") return is(item, {"cod", "salmon", "tropical_fish", "pufferfish", "cooked_cod", "cooked_salmon"}) ? UseResult::Success : UseResult::Pass;
    if (is(kind, {"cod", "salmon", "pufferfish", "tropical_fish"})) return bucketed();
    if (kind == "tadpole") return item == "slime_ball" ? UseResult::Success : bucketed();
    if (kind == "allay") {
        if (!empty) return wears(p, 0) ? UseResult::Pass : UseResult::Success;
        return !hand.offHand && wears(p, 0) ? UseResult::Success : UseResult::Pass;
    }
    if (kind == "sulfur_cube") {
        if (baby) return item == "slime_ball" ? UseResult::Success : UseResult::Pass;
        if (item == "shears" && wears(p, kBody)) return UseResult::Success;
        if (item == "bucket") return UseResult::Success;
        // (what it swallows is a tag of the game's: blocks)  ponytail: any block counts, the server puts it right
        return !empty && hand.held->type().isBlockItem() && !wears(p, kBody) ? UseResult::Consume : UseResult::Pass;
    }
    if (!isAnimal(kind) && !isNautilus(kind)) return UseResult::Pass;

    const bool tame = (p.look(18) & (isHorse(kind) ? 2 : 4)) != 0, mine = tame && p.owner == hand.id;
    const bool food = isFoodOf(std::string(kind), std::string(item)), dye = item.ends_with("_dye");
    if (kind == "axolotl") return item == "water_bucket" ? UseResult::Success : feed(kind, p, hand);
    if (kind == "armadillo") return item == "brush" && !baby ? UseResult::Success : p.look(18) != 0 ? UseResult::Fail : feed(kind, p, hand);
    if (is(kind, {"cow", "mooshroom", "goat"}) && !baby) {
        if (item == "bucket" || (kind == "mooshroom" && is(item, {"bowl", "shears"}))) return UseResult::Success;
    }
    if (kind == "sheep") {
        if (item == "shears") return UseResult::Consume;
        if (dye && (p.look(18) & 16) == 0) return UseResult::Success;
    }
    if (kind == "cat") {
        if (!tame) return food ? UseResult::Success : UseResult::Pass;
        if (!mine) return feed(kind, p, hand);
        if (dye || (food && p.health >= 0.0f && p.health < 10.0f)) return UseResult::Success;
        const UseResult fed = feed(kind, p, hand);
        return fed != UseResult::Pass ? fed : UseResult::Success;  // (sits down or stands up)
    }
    if (kind == "wolf") {
        if (!tame) return item == "bone" ? UseResult::Pass : feed(kind, p, hand);
        if (food && p.health >= 0.0f && p.health < 40.0f) return UseResult::Success;
        if (mine && (dye || (item == "wolf_armor" && !wears(p, kBody) && !baby))) return UseResult::Success;
        const UseResult fed = feed(kind, p, hand);
        return fed != UseResult::Pass || !mine ? fed : UseResult::Success;
    }
    if (kind == "parrot") {
        if (item == "cookie" || (!tame && is(item, {"wheat_seeds", "melon_seeds", "pumpkin_seeds", "beetroot_seeds", "torchflower_seeds", "pitcher_pod"}))) return UseResult::Success;
        return mine && p.onGround ? UseResult::Success : UseResult::Pass;
    }
    if (is(kind, {"pig", "strider"})) {
        if (!food && wears(p, kSaddle) && !ridden && !hand.sneaking) return UseResult::Success;
        const UseResult fed = feed(kind, p, hand);
        return fed != UseResult::Pass ? fed : itemOnMob(kind, p, hand);
    }
    if (kind == "panda") return food && baby ? UseResult::Consume : UseResult::Pass;
    if (kind == "happy_ghast") {
        if (baby) return feed(kind, p, hand);
        if (const UseResult worn = itemOnMob(kind, p, hand); worn != UseResult::Pass) return worn;
        return wears(p, kBody) && !hand.sneaking ? UseResult::Success : UseResult::Pass;
    }
    if (isNautilus(kind)) {
        if (baby) return UseResult::Pass;
        if (tame && hand.sneaking) return UseResult::Success;
        if (const UseResult worn = itemOnMob(kind, p, hand); worn != UseResult::Pass) return worn;
        return tame && !hand.sneaking ? UseResult::Success : UseResult::Pass;
    }
    if (kind.starts_with("camel")) {
        if (hand.sneaking && !baby) return UseResult::Success;
        if (const UseResult worn = itemOnMob(kind, p, hand); worn != UseResult::Pass) return worn;
        if (food) return UseResult::Success;
        return baby ? feed(kind, p, hand) : ridden ? UseResult::Fail : UseResult::Consume;
    }
    if (isHorse(kind)) {
        if (ridden || (baby && !food)) return feed(kind, p, hand);
        if (!baby && tame && hand.sneaking) return UseResult::Success;
        return UseResult::Success;  // (fed, made angry, loaded, dressed or ridden)
    }
    return feed(kind, p, hand);
}

}  // namespace

UseResult predictEntityUse(std::string_view kind, const net::RemotePlayer& p, bool ridden, const UseHand& hand) {
    const std::string_view item = hand.item();
    if (kind == "armor_stand") return (p.standFlags & 16) != 0 || item == "name_tag" ? itemOnMob(kind, p, hand) : UseResult::Consume;
    if (kind == "interaction") return p.answers ? UseResult::Success : UseResult::Consume;
    if (kind == "leash_knot") return UseResult::Success;
    if (is(kind, {"item_frame", "glow_item_frame"})) return p.stack.isEmpty() && item.empty() ? UseResult::Pass : UseResult::Success;
    const bool boat = isBoat(kind), mob = kind != "player" && !kind.ends_with("minecart") && kind != "painting" && !kind.ends_with("cushion");
    if (mob && !boat) {  // Mob.checkAndHandleImportantInteractions
        if (item == "name_tag" && !hand.held->customName.empty()) return UseResult::Success;
        if (item.ends_with("_spawn_egg")) return UseResult::Consume;
    }
    if (mob) {  // Entity.interact: a lead tied or let go, what it wears shorn off
        if (p.leashHolder != 0 && (item == "shears" || p.leashHolder == hand.self)) return UseResult::Success;
        if (item == "lead") return UseResult::Consume;
        if (item == "shears" && !hand.sneaking && (wears(p, kSaddle) || (wears(p, kBody) && kind != "sulfur_cube"))) return UseResult::Success;
    }
    if (kind == "minecart") return !hand.sneaking && !ridden ? UseResult::Consume : UseResult::Pass;
    if (kind.ends_with("cushion")) return !hand.sneaking && !ridden ? UseResult::Consume : UseResult::Pass;
    if (is(kind, {"chest_minecart", "hopper_minecart", "furnace_minecart"})) return UseResult::Success;
    if (boat) return !hand.sneaking || kind.find("chest") != std::string_view::npos ? UseResult::Success : UseResult::Pass;
    if (!mob) return UseResult::Pass;
    const UseResult own = mobUse(kind, p, ridden, hand);
    return own == UseResult::Pass && !item.empty() ? itemOnMob(kind, p, hand) : own;
}

UseResult predictBlockUse(std::string_view block, const std::function<std::string_view(const char*)>& property, const UseHand& hand, int face) {
    const std::string_view item = hand.item();
    const bool empty = item.empty(), main = !hand.offHand;
    const auto on = [&](const char* name) { return property(name) == "true"; };
    const auto when = [](bool yes) { return yes ? UseResult::Success : UseResult::Pass; };
    // What answers to the item in the hand (useItemOn), either hand's.
    if (block.ends_with("cauldron")) {
        if (is(item, {"water_bucket", "lava_bucket", "powder_snow_bucket"})) return UseResult::Success;
        if (block == "cauldron") return when(item == "potion" && hand.held->components.find("water") != std::string::npos);
        const bool full = block == "lava_cauldron" || property("level") == "3";
        if (item == "bucket") return when(full);
        if (block != "water_cauldron") return UseResult::Pass;
        if (item == "potion") return when(!full && hand.held->components.find("water") != std::string::npos);
        return when(item == "glass_bottle" || (item.starts_with("leather_") && hand.held->tintColor >= 0) || (item.ends_with("shulker_box") && item != "shulker_box") ||
                    (item.ends_with("_banner") && !bannerPatterns(*hand.held).empty()));
    }
    if (block == "composter") {
        if (property("level") == "8") return when(main);
        return when(!empty && hand.held->type().compostChance > 0.0f);
    }
    if (is(block, {"beehive", "bee_nest"})) return when(property("honey_level") == "5" && is(item, {"shears", "glass_bottle"}));
    if (block.ends_with("campfire")) {
        static constexpr std::string_view kCooked[] = {"beef", "porkchop", "chicken", "mutton", "rabbit", "cod", "salmon", "potato", "kelp"};
        return std::find(std::begin(kCooked), std::end(kCooked), item) != std::end(kCooked) ? UseResult::Consume : UseResult::Pass;
    }
    if (block == "pumpkin") return when(item == "shears");
    if (block == "tnt") return when(is(item, {"flint_and_steel", "fire_charge"}));
    if (block == "jukebox") return on("has_record") ? when(main) : when(item.starts_with("music_disc_"));
    if (block == "lectern") return on("has_book") ? when(main) : !empty && is(item, {"writable_book", "written_book"}) ? UseResult::Success : !empty || !main ? UseResult::Pass : UseResult::Consume;
    if (block == "chiseled_bookshelf") {
        static constexpr std::string_view kFaces[] = {"down", "up", "north", "south", "west", "east"};
        if (face < 0 || face > 5 || property("facing") != kFaces[face]) return UseResult::Pass;
        return is(item, {"book", "written_book", "enchanted_book", "writable_book", "knowledge_book"}) ? UseResult::Success : when(main);
    }
    if (block.ends_with("_shelf")) return main ? UseResult::Consume : UseResult::Pass;
    if (is(block, {"redstone_ore", "deepslate_redstone_ore"})) return when(empty ? main : !hand.held->type().isBlockItem());
    if (block == "decorated_pot") return when(main || !empty);
    if (block == "flower_pot") return !empty && hand.held->type().isBlockItem() && !hand.held->type().isTool ? when(!is(item, {"stone", "dirt", "torch"}) && (ends(item, {"_sapling", "_tulip", "_mushroom", "_fungus", "_roots", "fern"}) || is(item, {"dandelion", "golden_dandelion", "poppy", "blue_orchid", "allium", "azure_bluet", "oxeye_daisy", "cornflower", "lily_of_the_valley", "wither_rose", "torchflower", "cactus", "bamboo", "dead_bush", "azalea", "flowering_azalea", "mangrove_propagule", "open_eyeblossom", "closed_eyeblossom"}))) : UseResult::Pass;
    if (block.starts_with("potted_")) return when(main);
    if (block == "respawn_anchor") {
        if (item == "glowstone" && property("charges") != "4") return UseResult::Success;
        return property("charges") != "0" && main ? UseResult::Success : UseResult::Pass;
    }
    if (ends(block, {"candle_cake"})) return is(item, {"flint_and_steel", "fire_charge"}) ? UseResult::Pass : when(main);
    if (block.ends_with("candle")) return when(empty && on("lit"));
    if (block == "cake") return when(main || (item.ends_with("candle") && property("bites") == "0"));  // (eaten; not when full, which only the server can put right)
    if (block.ends_with("copper_golem_statue")) return when(main || item.ends_with("_axe"));
    if (block == "vault") return !empty && property("vault_state") == "active" ? UseResult::Consume : UseResult::Pass;
    if (block.ends_with("_sign")) return main || ends(item, {"_dye", "ink_sac", "honeycomb"}) ? UseResult::Consume : UseResult::Pass;
    if (block == "sweet_berry_bush") return item == "bone_meal" && property("age") != "3" ? UseResult::Pass : when(main && (property("age") == "2" || property("age") == "3"));
    if (block.starts_with("cave_vines")) return when(main && on("berries"));
    if (block == "note_block") return ends(item, {"_head", "_skull"}) ? UseResult::Pass : when(main);
    // What answers to the click itself (useWithoutItem): the main hand's only.
    if (!main) return UseResult::Pass;
    if (is(block, {"iron_door", "iron_trapdoor", "chipped_anvil"})) return when(block == "chipped_anvil");
    if (ends(block, {"_door", "_trapdoor", "_button", "_bed", "_fence_gate", "shulker_box", "chest"})) return UseResult::Success;
    if (is(block, {"lever", "barrel", "furnace", "blast_furnace", "smoker", "crafting_table", "anvil", "damaged_anvil", "hopper", "dispenser", "dropper", "loom", "grindstone", "stonecutter",
                   "cartography_table", "smithing_table", "enchanting_table", "brewing_stand", "beacon", "repeater", "comparator", "daylight_detector", "bell", "crafter", "dragon_egg"})) {
        return UseResult::Success;
    }
    if (block == "redstone_wire") {  // (a dot or a cross turns into the other)
        const std::string_view north = property("north");
        return when(property("south") == north && property("west") == north && property("east") == north);
    }
    return UseResult::Pass;
}

UseResult predictItemOnBlock(std::string_view block, const std::function<std::string_view(const char*)>& property, const UseHand& hand, int face, bool airAbove) {
    const std::string_view item = hand.item();
    const auto when = [](bool yes) { return yes ? UseResult::Success : UseResult::Pass; };
    const bool under = face == 0;
    if (item.empty()) return UseResult::Pass;
    if (item.ends_with("_axe")) {
        if (!block.starts_with("stripped_") && (ends(block, {"_log", "_wood", "_stem", "_hyphae"}) || block == "bamboo_block")) return UseResult::Success;
        if (block.find("copper") == std::string_view::npos || block.find("ore") != std::string_view::npos || block == "raw_copper_block") return UseResult::Pass;
        return when(block.starts_with("waxed_") || block.starts_with("exposed_") || block.starts_with("weathered_") || block.starts_with("oxidized_"));
    }
    if (item.ends_with("_shovel")) {
        if (block.ends_with("campfire")) return when(property("lit") == "true");
        return when(!under && airAbove && is(block, {"grass_block", "dirt", "podzol", "coarse_dirt", "mycelium", "rooted_dirt"}));
    }
    if (item.ends_with("_hoe")) return when(block == "rooted_dirt" || (!under && airAbove && is(block, {"grass_block", "dirt_path", "dirt", "coarse_dirt"})));
    if (item == "shears") return when(is(block, {"kelp", "cave_vines", "weeping_vines", "twisting_vines"}) && property("age") != "25");
    if (item == "honeycomb") return when(block.find("copper") != std::string_view::npos && !block.starts_with("waxed_") && block.find("ore") == std::string_view::npos && block != "raw_copper_block");
    if (item == "brush") return UseResult::Consume;
    if (is(item, {"flint_and_steel", "fire_charge", "firework_rocket", "minecart", "end_crystal", "armor_stand", "painting", "item_frame", "glow_item_frame", "lead", "ender_eye", "compass", "bone_meal"}) ||
        item.ends_with("_minecart") || item.ends_with("_spawn_egg")) {
        if (item.ends_with("minecart")) return when(block.ends_with("rail"));
        if (item == "end_crystal") return when(airAbove && is(block, {"obsidian", "bedrock"}));
        if (item == "armor_stand") return when(!under);
        if (item == "lead") return UseResult::Pass;  // (LeadItem.useOn: the server ties)
        if (item == "ender_eye") return when(block == "end_portal_frame" && property("eye") != "true");
        if (item == "compass") return when(block == "lodestone");
        if (item == "bone_meal") {  // ponytail: by the block's name, not whether it can still grow; water beside the block isn't looked at
            return when(ends(block, {"_sapling", "_fungus", "_nylium", "_mushroom", "moss_block"}) ||
                        is(block, {"grass_block", "wheat", "carrots", "potatoes", "beetroots", "melon_stem", "pumpkin_stem", "sweet_berry_bush", "cocoa", "bamboo", "bamboo_sapling", "kelp", "seagrass", "short_grass", "fern",
                                   "sunflower", "lilac", "rose_bush", "peony", "netherrack", "azalea", "flowering_azalea", "cave_vines", "cave_vines_plant", "glow_lichen", "big_dripleaf", "small_dripleaf",
                                   "rooted_dirt", "mangrove_leaves", "mangrove_propagule", "torchflower_crop", "pitcher_crop", "sea_pickle", "weeping_vines", "twisting_vines"}));
        }
        if (item == "painting") return when(face >= 2);
        return UseResult::Success;
    }
    if (item == "potion") return when(!under && is(block, {"dirt", "coarse_dirt", "rooted_dirt"}) && hand.held->components.find("water") != std::string::npos);
    return UseResult::Pass;
}

bool heldInUse(const ItemStack& stack) {
    if (stack.isEmpty()) return false;
    const std::string& name = stack.type().name;
    return stack.type().consumable || is(name, {"bow", "crossbow", "trident", "shield", "spyglass", "goat_horn", "brush"}) || name.ends_with("_spear") ||
           stack.components.find("minecraft:consumable") != std::string::npos || stack.components.find("minecraft:blocks_attacks") != std::string::npos;
}

UseResult predictItemUse(const UseHand& hand, const ItemUse& how) {
    const std::string_view item = hand.item();
    if (item.empty()) return UseResult::Pass;
    const ItemType& type = hand.held->type();
    if (item == "bow") return how.hasArrow || hand.creative ? UseResult::Consume : UseResult::Fail;
    if (item == "crossbow") return hand.held->charged || how.hasArrow || hand.creative ? UseResult::Consume : UseResult::Fail;
    if (is(item, {"bucket", "glass_bottle", "lily_pad", "frogspawn"}) || ends(item, {"_boat", "_raft"})) return how.seesFluid ? UseResult::Success : UseResult::Pass;
    if (type.consumable) return how.canEat || !type.food ? UseResult::Consume : UseResult::Fail;
    if (item.ends_with("_bucket")) return how.onBlock ? UseResult::Success : UseResult::Pass;
    if (item == "firework_rocket") return how.gliding ? UseResult::Success : UseResult::Pass;
    if (item == "brush") return UseResult::Pass;  // (a block's only)
    if (is(item, {"snowball", "ice_ball", "egg", "blue_egg", "brown_egg", "ender_pearl", "ender_eye", "experience_bottle", "splash_potion", "lingering_potion", "wind_charge", "fishing_rod", "map",
                  "writable_book", "written_book", "bundle", "knowledge_book"}) ||
        item.ends_with("_bundle")) {
        return UseResult::Success;
    }
    if (heldInUse(*hand.held)) return UseResult::Consume;
    const EquipSlot slot = type.armorSlot != EquipSlot::None ? type.armorSlot : item == "elytra" ? EquipSlot::Chest : EquipSlot::None;  // (Equippable.swapWithEquipmentSlot)
    if (slot == EquipSlot::Head || slot == EquipSlot::Chest || slot == EquipSlot::Legs || slot == EquipSlot::Feet) return UseResult::Success;
    return UseResult::Pass;
}

}  // namespace falcon
