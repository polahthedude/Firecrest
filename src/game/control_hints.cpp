#include "falcon/game/control_hints.hpp"

#include "falcon/world/mob.hpp"

#include <algorithm>
#include <array>

namespace falcon {
namespace {

bool isOneOf(std::string_view name, std::initializer_list<std::string_view> names) { return std::find(names.begin(), names.end(), name) != names.end(); }

// ponytail: the blocks and items a player meets, by name; one that is left out shows no hint, or "Place".
const char* blockUse(std::string_view b) {
    if (b.empty()) return nullptr;
    if (b.ends_with("_bed")) return "Sleep";
    if ((b.ends_with("_door") || b.ends_with("_trapdoor")) && !b.starts_with("iron_")) return "Open";
    if (b.ends_with("_fence_gate") || b.ends_with("shulker_box") || b.ends_with("chest") || isOneOf(b, {"barrel", "hopper", "dispenser", "dropper"})) return "Open";
    if (b.ends_with("_sign")) return "Edit";
    if (b == "lectern") return "Read";
    if (b == "cake" || b.ends_with("candle_cake")) return "Eat";
    if (b.ends_with("_button") || b.ends_with("anvil") ||
        isOneOf(b, {"crafting_table", "furnace", "blast_furnace", "smoker", "lever", "enchanting_table", "brewing_stand", "beacon", "grindstone", "stonecutter", "loom",
                    "cartography_table", "smithing_table", "crafter", "repeater", "comparator", "bell", "note_block", "daylight_detector"})) return "Use";
    return nullptr;
}

// What an item does to the block it is aimed at, when that is not the item's only use.
const char* itemOnBlock(std::string_view item, std::string_view b) {
    if (item.ends_with("_axe") && !b.starts_with("stripped_") && (b.ends_with("_log") || b.ends_with("_wood") || b.ends_with("_stem") || b.ends_with("_hyphae") || b == "bamboo_block")) return "Strip";
    if (item.ends_with("_shovel") && isOneOf(b, {"grass_block", "dirt", "podzol", "coarse_dirt", "mycelium", "rooted_dirt"})) return "Make Path";
    if (item.ends_with("_hoe") && isOneOf(b, {"grass_block", "dirt", "dirt_path", "coarse_dirt", "rooted_dirt"})) return "Till";
    if (item == "bone_meal") return "Grow";
    if (item == "flint_and_steel" || item == "fire_charge") return "Light";
    if (item == "shears" && b == "pumpkin") return "Carve";
    if ((item == "shears" || item == "glass_bottle") && (b == "beehive" || b == "bee_nest")) return "Collect";
    if (b == "jukebox" && item.starts_with("music_disc_")) return "Play";
    if (b == "end_portal_frame" && item == "ender_eye") return "Place";
    return nullptr;
}

bool isHorse(std::string_view m) { return m.ends_with("horse") || isOneOf(m, {"donkey", "mule", "camel", "camel_husk"}); }

// What the use button does to a mob (Mobs::interact). ponytail: by its kind and the item, so a full-grown cow just fed still says "Feed".
const char* mobUse(const HintState& s) {
    const std::string_view m = s.mob, item = s.item;
    if (m == "player") return nullptr;
    if (m.ends_with("boat") || m.ends_with("raft") || m == "minecart") return "Ride";
    if (m == "chest_minecart" || m == "hopper_minecart") return "Open";
    if (m.ends_with("_cushion")) return s.sneaking ? nullptr : "Sit";
    if (item == "name_tag") return "Name";
    if (item == "shears" && !s.mobBaby && isOneOf(m, {"sheep", "mooshroom", "snow_golem", "bogged"})) return "Shear";
    if (item == "bucket" && !s.mobBaby && isOneOf(m, {"cow", "mooshroom", "goat"})) return "Milk";
    if (item == "bowl" && !s.mobBaby && m == "mooshroom") return "Milk";
    if (item == "brush" && m == "armadillo") return "Brush";
    if (item.ends_with("_dye") && (m == "sheep" || (s.mobTamed && (m == "wolf" || m == "cat")))) return "Dye";
    if (m == "creeper" && (item == "flint_and_steel" || item == "fire_charge")) return "Light";
    if (m == "piglin" && item == "gold_ingot") return "Barter";
    if (m == "villager" || m == "wandering_trader") return s.mobBaby ? nullptr : "Trade";
    if (!item.empty() && isFoodOf(std::string(m), std::string(item))) return "Feed";
    if (!s.mobTamed && ((m == "wolf" && item == "bone") || (m == "parrot" && item.ends_with("_seeds")))) return "Tame";
    if (s.mobTamed && isOneOf(m, {"wolf", "cat", "parrot"})) return "Sit / Stand";
    const bool steed = m == "pig" || m == "strider";
    if (item == "saddle" && !s.mobBaby && !s.mobSaddled && (isHorse(m) || steed)) return "Saddle";
    if ((isHorse(m) || isLlama(m)) && !s.mobBaby) return s.sneaking && s.mobTamed ? "Open" : "Ride";
    if (steed && s.mobSaddled) return "Ride";
    return nullptr;
}

const char* jumpHint(const HintState& s) {
    if (!s.riding.empty()) return isHorse(s.riding) ? "Jump" : nullptr;
    if (s.flying) return "Fly Up";
    if (s.inWater) return "Swim Up";
    if (s.gliding) return nullptr;
    return s.canGlide ? "Glide" : "Jump";
}

const char* sneakHint(const HintState& s) {
    if (!s.riding.empty()) return "Get Off";
    if (s.flying) return "Fly Down";
    if (s.inWater) return "Swim Down";
    return s.sneaking ? "Stand Up" : "Sneak";
}

}  // namespace

const char* useHint(const HintState& s) {
    if (!s.mob.empty()) {
        if (const char* use = mobUse(s)) return use;
    } else {
        if (!s.sneaking || s.item.empty()) {
            if (s.ripe) return "Collect";
            if (const char* use = blockUse(s.block)) return use;
        }
        if (const char* use = s.block.empty() ? nullptr : itemOnBlock(s.item, s.block)) return use;
    }
    if (s.itemConsumable && !(s.itemPlaces && !s.block.empty())) return s.item.ends_with("potion") || s.item.ends_with("milk_bucket") || s.item.ends_with("honey_bottle") ? "Drink" : "Eat";
    if (s.itemPlaces) return s.block.empty() || !s.mob.empty() ? nullptr : "Place";
    if (isOneOf(s.item, {"bow", "crossbow"})) return "Draw";
    if (s.item == "shield") return "Block";
    if (s.item == "fishing_rod") return "Cast";
    if (s.item == "spyglass") return "Look";
    if (isOneOf(s.item, {"trident", "ender_pearl", "snowball", "ice_ball", "egg", "experience_bottle", "splash_potion", "lingering_potion", "wind_charge", "ender_eye"})) return "Throw";
    if (!s.block.empty() && (s.item.ends_with("_spawn_egg") || s.item.ends_with("bucket") || s.item.ends_with("minecart"))) return s.item == "bucket" ? nullptr : "Place";
    return nullptr;
}

std::string controlHints(ControlScheme scheme, const HintState& s) {
    const bool usual = s.riding.empty() && !s.flying && !s.inWater;  // (what jump and sneak do then is the last thing to say)
    const char* const jump = jumpHint(s);
    const bool creative = s.canMine && !s.crafting, onlyFights = creative && (s.item.ends_with("_sword") || s.item == "mace" || s.item == "trident");  // (ItemType::breaksInCreative)
    const bool glide = usual && s.canGlide && !s.gliding;
    const std::array<std::pair<PadAction, const char*>, 9> wanted = {{
        {PadAction::Attack, !s.canMine ? nullptr : !s.mob.empty() ? "Hit" : s.block.empty() || onlyFights ? nullptr : "Mine"},
        {PadAction::Use, s.canMine ? useHint(s) : nullptr},
        {PadAction::Jump, glide || !usual ? jump : nullptr},
        {PadAction::Sneak, usual ? nullptr : sneakHint(s)},
        {PadAction::Inventory, "Inventory"},
        {PadAction::Crafting, s.crafting ? "Crafting" : nullptr},
        {PadAction::Drop, s.item.empty() || !s.canMine ? nullptr : "Drop"},
        {PadAction::Sneak, usual ? sneakHint(s) : nullptr},
        {PadAction::Jump, usual && !glide ? jump : nullptr},
    }};
    std::string out;
    for (const auto& [action, what] : wanted) {
        if (what == nullptr) continue;
        for (const PadBinding& b : padBindings(scheme)) {
            if (!b.shown || (b.action != action && !(action == PadAction::Sneak && b.action == PadAction::SneakToggle))) continue;
            if (!out.empty()) out += '|';
            out += padButtonGlyph(scheme, {b.button, b.with});
            out += ' ';
            out += what;
            break;
        }
    }
    return out;
}

}  // namespace falcon
