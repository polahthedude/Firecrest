#pragma once

#include "falcon/render/entity_model.hpp"
#include "falcon/render/mob_renderer.hpp"

#include <string_view>

namespace falcon {

// The parts of `model` (a fresh copy, as the game's data has it) moved the way the game moves them for this kind of mob: a blaze's rods, a bat's
// wings, a spider's legs and so on (each model's setupAnim). What only turns its head or swings its legs is posed by MobRenderer itself.
void poseMob(EntityPart& model, std::string_view type, bool baby, const MobPose& pose);

// Mobs drawn as if in full block light (their renderers' getBlockLightLevel).
[[nodiscard]] inline bool shinesInTheDark(std::string_view type) {
    return type == "blaze" || type == "magma_cube" || type == "vex" || type == "allay" || type == "wither" || type == "glow_squid";
}

}  // namespace falcon
