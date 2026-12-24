#pragma once

#include <optional>
#include <string>
#include <vector>

namespace falcon {

class ZipArchive;

// The mobs' keyframed animations, which the game keeps in code (net.minecraft.client.animation.definitions), read out of the player's own
// client .jar as text for loadKeyframeAnimations (render/keyframe_animation.hpp):
//   @WardenAnimation.WARDEN_EMERGE <seconds> <1 when it loops>
//   <part> <R, P or S> then per keyframe <time> <x> <y> <z> <c for Catmull-Rom, l for linear>
// One class file's animations; nullopt (and why in `error`) when it holds anything but a plain list of them.
[[nodiscard]] std::optional<std::string> readAnimationClass(const std::vector<unsigned char>& bytes, const std::string& name, std::string& error);
// All of them in the .jar: "" when it has none, nullopt when one cannot be read.
[[nodiscard]] std::optional<std::string> readAnimations(const ZipArchive& jar, std::string& error);

}  // namespace falcon
