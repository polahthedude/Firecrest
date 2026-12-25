#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/texture_manager.hpp"

#include <optional>

namespace falcon {

// Builds a "C++ EDITION" version of the game's "STANDARD EDITION" title badge (the 512x64
// textures/gui/title/edition.png) out of the badge's own pixels, so it keeps the same lettering:
//   * EDITION is copied unchanged,
//   * C is the letter E with its middle arm removed (that is how the logo font draws a C),
//   * + is drawn with the font's outline / extrusion rules and colours sampled from the E.
// The whole text is re-centred. Returns nullopt if `originalBadge` does not look like the
// expected badge (wrong size or lettering), so a resource pack with a different badge is left alone.
[[nodiscard]] std::optional<Image> makeCppEditionBadge(const Image& originalBadge);
// The same with "WII EDITION", for the console: W and I are Falcon's own shapes, drawn as the + is.
[[nodiscard]] std::optional<Image> makeWiiEditionBadge(const Image& originalBadge);
// And with "3DS EDITION", all three of its characters Falcon's own shapes.
[[nodiscard]] std::optional<Image> make3dsEditionBadge(const Image& originalBadge);

// The badge's texture path, as the texture manager knows it.
inline constexpr const char* kEditionTexturePath = "gui/title/edition.png";

// The C++ badge (the Wii one in the console look) made from whichever edition.png the resources currently supply (a
// resource pack may replace it); nullopt if that cannot be done. Touches no GL, so it is safe on any thread.
[[nodiscard]] std::optional<Image> buildEditionBadge(const ResourceManager& resources);

// Reads edition.png from the assets and registers that version as "gui/title/edition.png" in
// the texture manager. Returns false (keeping the original badge) if that is not possible.
bool installEditionBadge(const ResourceManager& resources, TextureManager& textures);

}  // namespace falcon
