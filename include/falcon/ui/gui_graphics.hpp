#pragma once

#include "falcon/gfx/gui_renderer.hpp"
#include "falcon/gfx/texture_manager.hpp"
#include "falcon/platform/cursor.hpp"
#include "falcon/text/font.hpp"
#include "falcon/ui/sprite_manager.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

inline constexpr std::uint32_t kWhite = 0xFFFFFFFFu;

// ARGB.white(float): opaque-white tint carrying `alpha` in the top byte.
[[nodiscard]] std::uint32_t argbWhite(float alpha);
// An RGB colour with `alpha` (0..1) in the top byte.
[[nodiscard]] std::uint32_t argbWithAlpha(std::uint32_t rgb, float alpha);

// One line of an item tooltip and its colour (ARGB).
struct TooltipLine {
    std::string text;
    std::uint32_t argb = 0xFFFFFFFFu;
};

// How much smaller than the GUI the console look writes its prompts, the chat and the toasts: about three quarters, at a size where the font's pixels
// still come out even (GuiGraphics::text). 1 without the Small Text option, where there is no such size, and in the PC look. Set by beginFrame.
inline float smallText = 1.0f;
[[nodiscard]] float smallTextScale(int guiScale);

// The draw API the screens use: texture blits, nine-slice sprites and text. Everything is
// expressed in GUI units; the renderer scales to the framebuffer.
class GuiGraphics {
public:
    GuiGraphics(GuiRenderer& renderer, SpriteManager& sprites, TextureManager& textures,
                const Font& font);

    // guiWidth x guiHeight is the part the menus may use, insetX and insetY in from the screen's edges (GameOptions::screenSize): (0, 0) is
    // that part's corner, and everything is drawn inside it except what is meant to reach the edges (fillScreen, beginWholeScreen).
    void beginFrame(int guiWidth, int guiHeight, int framebufferWidth, int framebufferHeight, int insetX = 0, int insetY = 0);

    bool wantsSmallText = false;  // GameOptions::smallText, for the next beginFrame

    [[nodiscard]] int guiWidth() const { return guiWidth_; }
    [[nodiscard]] int guiHeight() const { return guiHeight_; }
    [[nodiscard]] int insetX() const { return insetX_; }
    [[nodiscard]] int insetY() const { return insetY_; }
    [[nodiscard]] int screenWidth() const { return guiWidth_ + 2 * insetX_; }  // the whole screen, edge to edge
    [[nodiscard]] int screenHeight() const { return guiHeight_ + 2 * insetY_; }
    // A colour over the whole screen, edge to edge, from `top` down (0: all of it).
    void fillScreen(std::uint32_t argb, int top = 0) {
        fill(-insetX_, top == 0 ? -insetY_ : top, guiWidth_ + insetX_, guiHeight_ + insetY_, argb);
    }
    // Until the matching end, (0, 0) is the screen's own corner: for what belongs to the world's picture (the crosshair, name tags, overlays).
    void beginWholeScreen() {
        pushPose();
        pose().translate(static_cast<float>(-insetX_), static_cast<float>(-insetY_));
    }
    void endWholeScreen() { popPose(); }
    // Until the matching end the upper (0) or lower (1) half of the screen is the whole one: splitscreen's HUDs.
    void beginHalf(int half) {
        pushPose();
        const int whole = screenHeight();
        pose().translate(0.0f, static_cast<float>(half * (whole / 2)));
        heightBefore_ = guiHeight_;
        guiHeight_ = whole / 2 - 2 * insetY_;
    }
    void endHalf() {
        guiHeight_ = heightBefore_;
        popPose();
    }
    [[nodiscard]] int framebufferWidth() const { return framebufferWidth_; }
    [[nodiscard]] int framebufferHeight() const { return framebufferHeight_; }
    // The frame clock (milliseconds), for time-based effects such as the text caret blink.
    void setTimeMillis(double millis) { timeMillis_ = millis; }
    [[nodiscard]] double timeMillis() const { return timeMillis_; }
    // options.glintSpeed and glintStrength, for the enchantment glint on items.
    float glintSpeed = 0.5f;
    float glintStrength = 0.75f;
    [[nodiscard]] GuiRenderer& renderer() { return renderer_; }
    [[nodiscard]] TextureManager& textures() { return textures_; }
    [[nodiscard]] int guiScale() const { return renderer_.guiScale(); }
    [[nodiscard]] const Font& font() const { return font_; }

    // Draws the (width x height) region starting at pixel (u, v) of the texture.
    void blit(const Texture2D& texture, int x, int y, float u, float v, int width, int height,
              int textureWidth, int textureHeight, std::uint32_t color = kWhite);
    // Same, but the source region (uWidth x vHeight) may differ from the drawn size.
    void blit(const Texture2D& texture, int x, int y, float u, float v, int width, int height,
              int uWidth, int vHeight, int textureWidth, int textureHeight,
              std::uint32_t color = kWhite);
    // The whole texture over (x, y, width, height), its colours times `color` added to what is there (RenderPipelines.GUI_NAUSEA_OVERLAY).
    void blitAdded(const Texture2D& texture, int x, int y, int width, int height, std::uint32_t color);
    void blitSprite(const std::string& id, int x, int y, int width, int height,
                    std::uint32_t color = kWhite);
    // The crosshair's way (RenderPipelines.CROSSHAIR): the colours under it inverted where the sprite is white.
    // `shown`: only so many pixels of it from the left (the attack indicator); -1 all.
    void blitSpriteInverted(const std::string& id, int x, int y, int width, int height, int shown = -1);
    [[nodiscard]] const Texture2D& sprite(const std::string& id) { return sprites_.get(id).texture; }
    // One frame of an animated sprite whose texture stacks `frameCount` equal frames vertically.
    void blitSpriteFrame(const std::string& id, int x, int y, int width, int height, int frame,
                         int frameCount, std::uint32_t color = kWhite);

    // Text with the game's default font. `shadow` adds the dark 1px drop shadow; `bold` draws every
    // glyph twice, one pixel apart (and one pixel wider).
    void text(std::string_view text, float x, float y, std::uint32_t argb, bool shadow = true,
              bool underline = false, bool bold = false);
    [[nodiscard]] int textWidth(std::string_view text, bool bold = false) const {
        return font_.width(text, bold);
    }
    // A line that has `room` from x: from its left, or in its middle (`centred`). One that is wider ends in "..." or, while it is `pointed` at,
    // slides to its end and back without the dots. Its size stays the same.
    void textIn(const std::string& text, float x, float y, int room, std::uint32_t argb, bool pointed, bool shadow = true, bool centred = false);
    // The same at smallText's size.
    void textSmall(std::string_view text, float x, float y, std::uint32_t argb, bool shadow = true);
    [[nodiscard]] int textSmallWidth(std::string_view text) const;
    [[nodiscard]] float textSmallInk(std::string_view text) const;  // without the gap after its last letter
    // How far text() goes in the pose there is now (a scaled one spaces the letters by the screen's pixels).
    [[nodiscard]] float textAdvance(std::string_view text, bool bold = false) const;
    // The game's "alt" font (the enchanting table's standard galactic alphabet), when it was found; no shadow.
    void setAltFont(const Font* font) { alt_ = font; }
    [[nodiscard]] const Font* altFont() const { return alt_; }
    void altText(std::string_view text, float x, float y, std::uint32_t argb);

    // Asks for a tooltip for this frame (the last request wins); the screen draws it on top of
    // everything with renderTooltip(). `wx..wh` is the hovered widget's rectangle, used to keep the
    // box clear of it. Text is wrapped to 170 px; '\n' starts a new paragraph.
    void setTooltip(const std::string& text, int mouseX, int mouseY, int wx, int wy, int ww, int wh);
    void renderTooltip();
    // The plain tooltip asked for this frame, which is then not drawn: a screen with a place of its own for it.
    [[nodiscard]] std::string takeTooltip();
    // An item's tooltip (the game's default positioner: beside the cursor, 12 right and 12 up, kept on the screen): lines
    // in their own colours with a 2 pixel gap under the first, which is the item's name. The last request of a frame wins.
    void setItemTooltip(std::vector<TooltipLine> lines, int mouseX, int mouseY);

    // A solid rectangle (GUI units).
    void fill(int x0, int y0, int x1, int y1, std::uint32_t argb) {
        renderer_.fill(static_cast<float>(x0), static_cast<float>(y0), static_cast<float>(x1),
                       static_cast<float>(y1), argb);
    }

    // A rectangle that changes what is under it: its colours times these, or (`invert`) turned over as far as these are bright.
    void fillBlended(int x0, int y0, int x1, int y1, std::uint32_t argb, bool invert);

    // Clips drawing to a rectangle (GUI units). Hover tests respect it, like the game.
    void enableScissor(int x0, int y0, int x1, int y1);
    void disableScissor();
    [[nodiscard]] bool containsPointInScissor(int x, int y) const;
    // A nested clip: clips to the given rectangle intersected with the one already active, until the
    // matching popScissor() restores the previous state (use these inside something that is itself clipped,
    // such as a row of a list).
    void pushScissor(int x0, int y0, int x1, int y1);
    void popScissor();

    void pushPose() { renderer_.pushPose(); }
    void popPose() { renderer_.popPose(); }
    [[nodiscard]] Pose2D& pose() { return renderer_.pose(); }

    // The widget under the mouse asks for a cursor shape; the client applies it after the frame.
    void requestCursor(CursorType type) { cursor_ = type; }
    [[nodiscard]] CursorType requestedCursor() const { return cursor_; }

private:
    void tooltipBox(int x, int y, int width, int height);  // the frame round a tooltip's text
    void drawRegion(const Texture2D& tex, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                    int dh, std::uint32_t color);
    void drawTiled(const Texture2D& tex, int sx, int sy, int sw, int sh, int dx, int dy, int dw,
                   int dh, bool stretch, std::uint32_t color);
    void drawNineSlice(const Sprite& sprite, int x, int y, int width, int height,
                       std::uint32_t color);
    void drawTextPass(std::string_view text, float x, float y, std::uint32_t argb, bool bold);
    void drawTextPixels(std::string_view text, float x, float y, std::uint32_t argb, bool bold, float unit, int shift);

    GuiRenderer& renderer_;
    SpriteManager& sprites_;
    TextureManager& textures_;
    const Font& font_;
    const Font* alt_ = nullptr;
    int guiWidth_ = 0;
    int guiHeight_ = 0;
    int heightBefore_ = 0;  // (beginHalf)
    int insetX_ = 0;
    int insetY_ = 0;
    int framebufferWidth_ = 0;
    int framebufferHeight_ = 0;
    CursorType cursor_ = CursorType::Default;
    double timeMillis_ = 0.0;
    struct Sliding {
        std::size_t line = 0;
        double since = 0.0, seen = -1.0e9;
    };
    std::array<Sliding, 4> sliding_{};  // the lines textIn() slides now (a row has a few at most)
    bool tooltipPending_ = false;
    std::vector<TooltipLine> itemTooltipLines_;
    int itemTooltipMouseX_ = 0;
    int itemTooltipMouseY_ = 0;
    std::string tooltipText_;
    int tooltipMouseX_ = 0;
    int tooltipMouseY_ = 0;
    int tooltipX_ = 0;  // the hovered widget
    int tooltipY_ = 0;
    int tooltipW_ = 0;
    int tooltipH_ = 0;
    bool scissorActive_ = false;
    int scissorX0_ = 0;
    int scissorY0_ = 0;
    int scissorX1_ = 0;
    int scissorY1_ = 0;
    struct SavedScissor {
        bool active;
        int x0, y0, x1, y1;
    };
    std::vector<SavedScissor> scissorStack_;
};

}  // namespace falcon
