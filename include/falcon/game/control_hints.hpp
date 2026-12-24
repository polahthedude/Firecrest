#pragma once

#include "falcon/platform/control_schemes.hpp"

#include <string>
#include <string_view>

namespace falcon {

// What the HUD's row of hints (LCE's, the console look) goes by.
struct HintState {
    std::string_view block;     // the block aimed at, in reach ("" for none)
    bool ripe = false;          // it has berries to pick
    std::string_view item;      // the item in the hand ("" for none)
    bool itemPlaces = false;    // it is a block
    bool itemConsumable = false;  // it can be eaten or drunk now
    std::string_view mob;       // the mob aimed at, nearer than the block ("" for none, "player" for one of them)
    bool mobTamed = false, mobSaddled = false, mobBaby = false;  // (not known on a server)
    bool sneaking = false;      // (a sneaking player's item comes before the block's own use)
    bool canMine = true;        // survival or creative
    bool crafting = true;       // the crafting button does something (not in creative)
    std::string_view riding;    // what the player sits on ("" for nothing)
    bool flying = false, inWater = false, canGlide = false, gliding = false;

    bool operator==(const HintState&) const = default;
};

// What the use button does now ("Open", "Place", "Eat" ...), nullptr for nothing worth saying.
[[nodiscard]] const char* useHint(const HintState& s);
// The row, as drawConsolePrompts takes it, with the scheme's buttons as they are mapped, what matters most first (the end may not fit):
// "B Mine|Z Place|Up Inventory|2 Crafting|Down Drop|C Sneak|A Jump".
[[nodiscard]] std::string controlHints(ControlScheme scheme, const HintState& s);

}  // namespace falcon
