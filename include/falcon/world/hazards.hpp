#pragma once

#include "falcon/world/block_registry.hpp"

#include <string>
#include <string_view>

namespace falcon {

// Entity.getTicksRequiredToFreeze: ticks in powder snow until the cold hurts.
inline constexpr int kFrozenFully = 140;

// BlockBehaviour.Properties.isSuffocating for a block with a full collision box: the see-through ones and pistons let a head in them breathe.
[[nodiscard]] inline bool suffocates(std::string_view name) {
    return name.find("glass") == std::string_view::npos && !name.ends_with("_leaves") && !name.ends_with("copper_grate") && name != "mangrove_roots" && !name.ends_with("piston") &&
           name != "barrier" && !name.ends_with("shulker_box");
}

// FarmlandBlock.fallOn: a landing after `fall` blocks tramples it by chance (`roll` 0..1), for a body big enough (a chicken's is not).
[[nodiscard]] inline bool tramplesFarmland(double fall, float roll, float width, float height) {
    return static_cast<double>(roll) < fall - 0.5 && width * width * height > 0.512f;
}

// WeatheringCopper.getPrevious: the name one stage less weathered; empty for copper that is not weathered (or is waxed), and all else.
[[nodiscard]] inline std::string scrapedCopper(std::string_view name) {
    if (name.find("copper") == std::string_view::npos && name.find("lightning_rod") == std::string_view::npos) return {};
    constexpr std::string_view kStages[4] = {"", "exposed_", "weathered_", "oxidized_"};
    for (int i = 1; i < 4; ++i) {
        if (!name.starts_with(kStages[i])) continue;
        const std::string base(name.substr(kStages[i].size()));
        return i == 1 && base == "copper" ? "copper_block" : std::string(kStages[i - 1]) + base;
    }
    return {};
}

// The day timeline's eyeblossom_open: from dusk to dawn.
[[nodiscard]] inline bool eyeblossomsOpen(long long dayTime) {
    const long long t = ((dayTime % 24000) + 24000) % 24000;
    return t >= 12600 && t < 23401;
}

// A water or powder snow cauldron with a third less in it (empty after the last). (mob_hazards.cpp)
[[nodiscard]] Block drainedCauldron(Block b);

// The items made not to burn (their damage_resistant component is #is_fire): ancient debris and what is made of netherite.
[[nodiscard]] inline bool fireproofItem(std::string_view name) {
    return name == "ancient_debris" || (name.starts_with("netherite_") && !name.ends_with("_smithing_template"));
}

// A coral that is alive: its dead form is "dead_" + name.
[[nodiscard]] inline bool livingCoral(std::string_view name) { return name.find("_coral") != std::string_view::npos && !name.starts_with("dead_"); }

}  // namespace falcon
