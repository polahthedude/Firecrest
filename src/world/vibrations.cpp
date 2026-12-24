#include "falcon/world/vibrations.hpp"

namespace falcon {

SoundVibration vibrationOfSound(std::string_view event, float pitch) {
    const auto has = [&](std::string_view s) { return event.find(s) != std::string_view::npos; };
    const auto starts = [&](std::string_view s) { return event.starts_with(s); };
    const auto ends = [&](std::string_view s) { return event.ends_with(s); };
    if (has("warden") || has("sculk")) return {};  // (WARDEN dampens its own; the sensors' and shriekers' are not vibrations)
    const bool player = starts("entity.player.");
    if (starts("entity.")) {
        if (ends(".step") || ends(".flap")) return {1, true, false};
        if (ends(".swim")) return {1, true, player};
        if (has(".splash") && !has("splash_potion")) return {2, false, player || starts("entity.fishing_bobber.")};
        if (has(".hurt") || event == "entity.armor_stand.hit") return {7, false, player};
        if (ends(".death")) return {event == "entity.ender_eye.death" ? 0 : 15, false, player};
        if (ends(".explode") || ends(".wind_burst") || ends("_blast") || ends(".blast")) return {15};
        if (ends(".primed")) return {10};
        if (ends(".teleport")) return {14};
        if (event == "entity.lightning_bolt.impact") return {14};
        if (ends(".place")) return {14};
        if (ends(".shoot") || ends(".throw") || ends(".spit") || ends(".launch")) return {3, true};
        if (event == "entity.fishing_bobber.retrieve") return {3, true};
        if (ends(".shear")) return {6};
        if (ends(".eat")) return {event == "entity.generic.eat" ? 0 : 8, false, false};  // (the player's: once, at the last bite)
        if (ends(".unequip")) return {4};
        if (ends(".equip") || ends(".saddle") || ends(".swag") || event == "entity.horse.armor") return {5};
        if (event == "entity.shulker.open") return {10, false, false};
        if (event == "entity.shulker.close") return {9, false, false};
        if (ends(".roar") || ends(".cast_spell") || ends(".tongue") || ends(".roll") || ends(".unroll_start") || ends(".dash") || ends(".shake") || event == "entity.guardian.attack") return {4, false, false};
        if (event == "entity.turtle.egg_crack") return {11};
        if (event == "entity.turtle.egg_break") return {12};
        return {};
    }
    if (starts("block.")) {
        if (event == "block.lever.click") return {pitch > 0.55f ? 10 : 9};  // (LeverBlock.playSound: 0.6 on, 0.5 off)
        if (ends(".open") || ends(".click_on") || ends(".extend") || ends(".attach") || starts("block.note_block.") || event == "block.dispenser.fail") return {10};
        if (ends(".close") || ends(".click_off") || ends(".contract") || ends(".detach")) return {9};
        if (event == "block.dispenser.launch") return {3};
        if (event == "block.beehive.shear") return {6};
        if (ends(".pick_berries") || ends(".extinguish") || starts("block.composter.") || starts("block.chiseled_bookshelf.") || starts("block.big_dripleaf.") || event == "block.bell.use" ||
            event == "block.decorated_pot.insert" || event == "block.respawn_anchor.charge" || event == "block.beehive.enter" || event == "block.beehive.exit" || event == "block.cake.add_candle")
            return {event == "block.lava.extinguish" ? 0 : 11};
        return {};
    }
    if (!starts("item.")) return {};
    if (ends(".unequip") || ends(".unequip_wolf")) return {4};
    if (starts("item.armor.equip") || ends("saddle_equip")) return {5};
    if (event == "item.crossbow.shoot" || event == "item.trident.throw" || starts("item.trident.riptide") || event == "item.spyglass.stop_using" || event == "item.bone_meal.use") return {3, true};
    if (starts("item.goat_horn.sound")) return {3};
    if (starts("item.bucket.fill") || event == "item.bottle.fill") return {12};
    if (starts("item.bucket.empty") || event == "item.bottle.empty" || event == "item.flintandsteel.use" || event == "item.firecharge.use" || event == "item.crop.plant") return {13};
    if (event == "item.lead.tied") return {10};
    if (event == "item.lead.untied") return {9};
    if (starts("item.axe.") || event == "item.honeycomb.wax_on" || event == "item.hoe.till" || event == "item.shovel.flatten" || event == "item.book.put") return {11};
    return {};
}

}  // namespace falcon
