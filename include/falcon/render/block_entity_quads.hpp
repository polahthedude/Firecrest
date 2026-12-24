#pragma once

#include "falcon/render/block_models.hpp"
#include "falcon/text/font.hpp"
#include "falcon/world/mesher.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Block entity data drawn as part of the chunk: sign text (AbstractSignRenderer) and banner patterns (BannerRenderer). The quads go to the mesher
// as ExtraQuads of the block's cell.

namespace falcon {

// One side of a sign (SignText): four lines of plain text, the dye it was coloured with, and whether glow ink was put on it.
struct SignSideText {
    std::array<std::string, 4> lines;
    std::string color = "black";
    bool glow = false;
    [[nodiscard]] bool empty() const { return lines[0].empty() && lines[1].empty() && lines[2].empty() && lines[3].empty(); }
};

[[nodiscard]] std::uint32_t dyeTextColor(std::string_view dye);     // DyeColor.getTextColor (sign text)
[[nodiscard]] std::uint32_t dyeDiffuseColor(std::string_view dye);  // DyeColor.getTextureDiffuseColor (banners)
[[nodiscard]] bool isDyeName(std::string_view dye);

// "oak_sign", "spruce_wall_sign", "bamboo_hanging_sign", "cherry_wall_hanging_sign" ...
[[nodiscard]] bool isSignBlock(std::string_view name);
[[nodiscard]] bool isHangingSign(std::string_view name);
[[nodiscard]] std::string signWood(std::string_view name);  // "oak" for every oak sign
// SignBlock.getYRotationDegrees: which way the front faces (0 south, 90 west ...).
[[nodiscard]] float signYRotation(const BlockRegistry& registry, Block block);
[[nodiscard]] int signMaxLineWidth(bool hanging);  // 90, a hanging sign 60
[[nodiscard]] int signLineHeight(bool hanging);    // 10, a hanging sign 9
// AbstractSignRenderer.getDarkColor: the colour text that does not glow is drawn in.
[[nodiscard]] std::uint32_t signDarkColor(const SignSideText& side);

// The glyphs of both sides of a sign block, placed as its renderer places them (only glyphs from the font's bitmap sheets: Unifont-only
// characters are left out).
[[nodiscard]] std::vector<ExtraQuad> signTextQuads(const BlockModels& models, const Font& font, Block block, const SignSideText& front, const SignSideText& back);

}  // namespace falcon
