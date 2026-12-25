#include "falcon/game/item_render.hpp"

#include "falcon/platform/second_screen.hpp"
#include "falcon/world/enchantments.hpp"

#include <exception>
#include <cmath>
#include <cstdint>

namespace falcon {

// (a second screen's slots are twice as large: one size for both, or the pictures would be made anew each time a menu opens)
static void setIconScale(const GuiGraphics& g, ItemIcons& icons) { icons.setScale(secondScreen.there() ? 2 : g.guiScale()); }

void drawItem(GuiGraphics& g, ItemIcons& icons, const ItemStack& stack, int x, int y) {
    if (stack.isEmpty()) return;
    setIconScale(g, icons);  // keep the atlas at 1:1 with the screen before taking an icon from it
    // (the game seeds a slot's spin by its place: x + y * the panel's width; here the screen place stands in, so copies spin apart)
    const auto at = icons.slot(stack, x + y * 176);  // ponytail: 176 is the panel's width, the screen place stands for the slot's own
    if (!at) return;  // (on its way: ItemIcons::inBackground)
    const ItemIcons::Slot icon = *at;

    const int px = icons.iconPixels();
    const Texture2D& atlas = icons.texture();
    g.blit(atlas, x, y, icon.u, icon.v, 16, 16, px, px, atlas.width(), atlas.height());
    if (!hasFoil(stack)) return;
    // GLINT_TEXTURING (TextureTransform.setupGlintTexturing, scale 8) over the icon's UVs: as if each icon were a 16-pixel sprite of a 512-pixel
    // atlas at its place here, so an icon shows a quarter of the glint picture and neighbours' glints differ.
    const float cu = icon.u / static_cast<float>(px), cv = icon.v / static_cast<float>(px);
    std::array<float, 8> uv{};
    const float corners[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; ++i) {
        const auto glintAt = glintUv((cu + corners[i][0]) / 32.0f, (cv + corners[i][1]) / 32.0f, 8.0f, g.timeMillis(), g.glintSpeed);
        uv[i * 2] = glintAt[0];
        uv[i * 2 + 1] = glintAt[1];
    }
    const float w = static_cast<float>(atlas.width()), h = static_cast<float>(atlas.height());
    const Texture2D* glint = nullptr;
    try {
        glint = &g.textures().get("misc/enchanted_glint_item.png");
    } catch (const std::exception&) {  // (no memory to decode it, on the Wii: the item without its shine, not the game ended mid-frame)
        return;
    }
    g.renderer().glint(atlas, static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + 16), static_cast<float>(y + 16), icon.u / w, icon.v / h,
                       (icon.u + px) / w, (icon.v + px) / h, *glint, uv, g.glintStrength);
}

void drawMenuPicture(GuiGraphics& g, ItemIcons& icons, const std::string& key, const ItemStack& standIn, int x, int y) {
    setIconScale(g, icons);
    if (key.empty() || !icons.hasPicture(key)) return drawItem(g, icons, standIn, x, y);
    const auto at = icons.pictureSlot(key);
    if (!at) return;  // (on its way)
    const int px = icons.iconPixels();
    const Texture2D& atlas = icons.texture();
    g.blit(atlas, x, y, at->u, at->v, 16, 16, px, px, atlas.width(), atlas.height());
}

void drawItemDecorations(GuiGraphics& g, const ItemStack& stack, int x, int y, const std::string* countText, std::uint32_t countArgb) {
    if (stack.isEmpty()) return;
    if (stack.isDamaged()) {
        const int left = x + 2;
        const int top = y + 13;
        g.fill(left, top, left + 13, top + 2, 0xFF000000u);
        g.fill(left, top, left + stack.barWidth(), top + 1, 0xFF000000u | stack.barColor());
    }
    if (stack.count != 1 || countText != nullptr) {
        const std::string text = countText != nullptr ? *countText : std::to_string(stack.count);
        g.text(text, static_cast<float>(x + 19 - 2 - g.textWidth(text)), static_cast<float>(y + 6 + 3), countArgb);
    }
    if (const float f = gItemCooldown ? gItemCooldown(stack) : 0.0f; f > 0.0f) {
        const int top = y + static_cast<int>(std::floor(16.0f * (1.0f - f)));
        g.fill(x, top, x + 16, top + static_cast<int>(std::ceil(16.0f * f)), 0x7FFFFFFFu);
    }
}

void drawItemStack(GuiGraphics& g, ItemIcons& icons, const ItemStack& stack, int x, int y, const std::string* countText, std::uint32_t countArgb) {
    drawItem(g, icons, stack, x, y);
    drawItemDecorations(g, stack, x, y, countText, countArgb);
}

}  // namespace falcon
