#include "falcon/ui/gui_graphics.hpp"

#include "falcon/ui/menu_colors.hpp"

#include "falcon/ui/widgets.hpp"
#include "falcon/gfx/gl.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/util/text_util.hpp"

#include <functional>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace falcon {
namespace {

std::uint32_t alphaByte(float alpha) {
    // ARGB.as8BitChannel: floor(value * 255), clamped to a byte.
    const float scaled = std::floor(alpha * 255.0f);
    return static_cast<std::uint32_t>(std::clamp(scaled, 0.0f, 255.0f));
}

// ARGB.scaleRGB(color, 0.25f): the text drop-shadow colour.
std::uint32_t shadowColor(std::uint32_t argb) {
    const auto scale = [](std::uint32_t channel) {
        return static_cast<std::uint32_t>(static_cast<float>(channel) * 0.25f);
    };
    return (argb & 0xFF000000u) | (scale((argb >> 16) & 0xFF) << 16) |
           (scale((argb >> 8) & 0xFF) << 8) | scale(argb & 0xFF);
}

// Legacy Console Edition's shadow is black, and half a font pixel off: hard against the letters. (Never less than a screen pixel.)
std::uint32_t dropColor(std::uint32_t argb) { return consoleStyle ? argb & 0xFF000000u : shadowColor(argb); }
int dropPixels(float unit) { return std::max(1, static_cast<int>(consoleStyle ? unit * 0.5f : unit)); }

}  // namespace

std::uint32_t argbWhite(float alpha) { return (alphaByte(alpha) << 24) | 0x00FFFFFFu; }

std::uint32_t argbWithAlpha(std::uint32_t rgb, float alpha) {
    return (alphaByte(alpha) << 24) | (rgb & 0x00FFFFFFu);
}

GuiGraphics::GuiGraphics(GuiRenderer& renderer, SpriteManager& sprites, TextureManager& textures,
                         const Font& font)
    : renderer_(renderer), sprites_(sprites), textures_(textures), font_(font) {}

void GuiGraphics::beginFrame(int guiWidth, int guiHeight, int framebufferWidth,
                             int framebufferHeight, int insetX, int insetY) {
    insetX_ = insetX;
    insetY_ = insetY;
    renderer_.pose().translate(static_cast<float>(insetX), static_cast<float>(insetY));
    guiWidth_ = guiWidth;
    guiHeight_ = guiHeight;
    framebufferWidth_ = framebufferWidth;
    framebufferHeight_ = framebufferHeight;
    cursor_ = CursorType::Default;
    scissorActive_ = false;
    smallText = consoleStyle && wantsSmallText ? smallTextScale(renderer_.guiScale()) : 1.0f;
}

float smallTextScale(int guiScale) {
    if (guiScale <= 1) return 1.0f;
    return guiScale == 2 ? 0.75f : std::round(static_cast<float>(guiScale) * 0.75f) / static_cast<float>(guiScale);
}

// ---- textures ---------------------------------------------------------------------------

void GuiGraphics::blit(const Texture2D& texture, int x, int y, float u, float v, int width,
                       int height, int textureWidth, int textureHeight, std::uint32_t color) {
    blit(texture, x, y, u, v, width, height, width, height, textureWidth, textureHeight, color);
}

void GuiGraphics::blit(const Texture2D& texture, int x, int y, float u, float v, int width,
                       int height, int uWidth, int vHeight, int textureWidth, int textureHeight,
                       std::uint32_t color) {
    const auto tw = static_cast<float>(textureWidth);
    const auto th = static_cast<float>(textureHeight);
    renderer_.quad(texture, static_cast<float>(x), static_cast<float>(y),
                   static_cast<float>(x + width), static_cast<float>(y + height), u / tw, v / th,
                   (u + static_cast<float>(uWidth)) / tw, (v + static_cast<float>(vHeight)) / th,
                   color);
}

// ---- sprites ----------------------------------------------------------------------------

void GuiGraphics::drawRegion(const Texture2D& tex, int sx, int sy, int sw, int sh, int dx, int dy,
                             int dw, int dh, std::uint32_t color) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    const auto tw = static_cast<float>(tex.width());
    const auto th = static_cast<float>(tex.height());
    renderer_.quad(tex, static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dx + dw),
                   static_cast<float>(dy + dh), static_cast<float>(sx) / tw,
                   static_cast<float>(sy) / th, static_cast<float>(sx + sw) / tw,
                   static_cast<float>(sy + sh) / th, color);
}

void GuiGraphics::drawTiled(const Texture2D& tex, int sx, int sy, int sw, int sh, int dx, int dy,
                            int dw, int dh, bool stretch, std::uint32_t color) {
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;
    if (stretch) {
        drawRegion(tex, sx, sy, sw, sh, dx, dy, dw, dh, color);
        return;
    }
    for (int ty = 0; ty < dh; ty += sh) {
        const int tileH = std::min(sh, dh - ty);
        for (int tx = 0; tx < dw; tx += sw) {
            const int tileW = std::min(sw, dw - tx);
            drawRegion(tex, sx, sy, tileW, tileH, dx + tx, dy + ty, tileW, tileH, color);
        }
    }
}

void GuiGraphics::drawNineSlice(const Sprite& sprite, int x, int y, int width, int height,
                                std::uint32_t color) {
    const SpriteScaling& s = sprite.scaling;
    const Texture2D& tex = sprite.texture;
    const int sw = s.width;
    const int sh = s.height;
    const int l = std::min(s.left, width / 2);
    const int r = std::min(s.right, width / 2);
    const int t = std::min(s.top, height / 2);
    const int b = std::min(s.bottom, height / 2);
    const bool stretch = s.stretchInner;

    if (width == sw && height == sh) {
        drawRegion(tex, 0, 0, sw, sh, x, y, width, height, color);
    } else if (height == sh) {
        drawRegion(tex, 0, 0, l, sh, x, y, l, height, color);
        drawTiled(tex, l, 0, sw - l - r, sh, x + l, y, width - l - r, height, stretch, color);
        drawRegion(tex, sw - r, 0, r, sh, x + width - r, y, r, height, color);
    } else if (width == sw) {
        drawRegion(tex, 0, 0, sw, t, x, y, width, t, color);
        drawTiled(tex, 0, t, sw, sh - t - b, x, y + t, width, height - t - b, stretch, color);
        drawRegion(tex, 0, sh - b, sw, b, x, y + height - b, width, b, color);
    } else {
        // corners
        drawRegion(tex, 0, 0, l, t, x, y, l, t, color);
        drawRegion(tex, sw - r, 0, r, t, x + width - r, y, r, t, color);
        drawRegion(tex, 0, sh - b, l, b, x, y + height - b, l, b, color);
        drawRegion(tex, sw - r, sh - b, r, b, x + width - r, y + height - b, r, b, color);
        // edges
        drawTiled(tex, l, 0, sw - l - r, t, x + l, y, width - l - r, t, stretch, color);
        drawTiled(tex, l, sh - b, sw - l - r, b, x + l, y + height - b, width - l - r, b, stretch,
                  color);
        drawTiled(tex, 0, t, l, sh - t - b, x, y + t, l, height - t - b, stretch, color);
        drawTiled(tex, sw - r, t, r, sh - t - b, x + width - r, y + t, r, height - t - b, stretch,
                  color);
        // centre
        drawTiled(tex, l, t, sw - l - r, sh - t - b, x + l, y + t, width - l - r, height - t - b,
                  stretch, color);
    }
}

void GuiGraphics::blitSprite(const std::string& id, int x, int y, int width, int height,
                             std::uint32_t color) {
    const Sprite& sprite = sprites_.get(id);
    switch (sprite.scaling.type) {
        case SpriteScaling::Type::Stretch:
            renderer_.quad(sprite.texture, static_cast<float>(x), static_cast<float>(y),
                           static_cast<float>(x + width), static_cast<float>(y + height), 0.0f,
                           0.0f, 1.0f, 1.0f, color);
            break;
        case SpriteScaling::Type::Tile:
            drawTiled(sprite.texture, 0, 0, sprite.scaling.width, sprite.scaling.height, x, y,
                      width, height, false, color);
            break;
        case SpriteScaling::Type::NineSlice:
            drawNineSlice(sprite, x, y, width, height, color);
            break;
    }
}

void GuiGraphics::blitSpriteInverted(const std::string& id, int x, int y, int width, int height, int shown) {
    renderer_.flush();
    gl::BlendFuncSeparate(gl::ONE_MINUS_DST_COLOR, gl::ONE_MINUS_SRC_COLOR, gl::ONE, gl::ZERO);
    if (shown < 0) blitSprite(id, x, y, width, height);
    else if (shown > 0) blit(sprite(id), x, y, 0.0f, 0.0f, std::min(shown, width), height, width, height);
    renderer_.flush();
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);  // (GuiRenderer's own)
}

void GuiGraphics::fillBlended(int x0, int y0, int x1, int y1, std::uint32_t argb, bool invert) {
    renderer_.flush();
    if (invert) gl::BlendFuncSeparate(gl::ONE_MINUS_DST_COLOR, gl::ONE_MINUS_SRC_COLOR, gl::ZERO, gl::ONE);
    else gl::BlendFuncSeparate(gl::DST_COLOR, gl::ZERO, gl::ZERO, gl::ONE);
    fill(x0, y0, x1, y1, argb);
    renderer_.flush();
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);  // (GuiRenderer's own)
}

void GuiGraphics::blitAdded(const Texture2D& texture, int x, int y, int width, int height, std::uint32_t color) {
    renderer_.flush();
    gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ONE, gl::ONE);
    blit(texture, x, y, 0.0f, 0.0f, width, height, texture.width(), texture.height(), texture.width(), texture.height(), color);
    renderer_.flush();
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);  // (GuiRenderer's own)
}

void GuiGraphics::blitSpriteFrame(const std::string& id, int x, int y, int width, int height,
                                  int frame, int frameCount, std::uint32_t color) {
    const Sprite& sprite = sprites_.get(id);
    const float v0 = static_cast<float>(frame) / static_cast<float>(frameCount);
    const float v1 = static_cast<float>(frame + 1) / static_cast<float>(frameCount);
    renderer_.quad(sprite.texture, static_cast<float>(x), static_cast<float>(y),
                   static_cast<float>(x + width), static_cast<float>(y + height), 0.0f, v0, 1.0f, v1,
                   color);
}

// ---- text -------------------------------------------------------------------------------

void GuiGraphics::drawTextPass(std::string_view text, float x, float y, std::uint32_t argb,
                               bool bold) {
    float pen = x;
    for (const char32_t cp : decodeUtf8(text)) {
        const Glyph& g = font_.glyph(cp);
        if (g.texture != nullptr) {
            renderer_.quad(*g.texture, pen + g.x0, y + g.y0, pen + g.x1, y + g.y1, g.u0, g.v0,
                           g.u1, g.v1, argb);
            if (bold) {  // bold = the same glyph again, one pixel to the right
                renderer_.quad(*g.texture, pen + 1.0f + g.x0, y + g.y0, pen + 1.0f + g.x1, y + g.y1,
                               g.u0, g.v0, g.u1, g.v1, argb);
            }
        }
        pen += static_cast<float>(g.advance) + (bold ? 1.0f : 0.0f);
    }
}

namespace {

// How many screen pixels a pose makes of a font pixel, when it is a scaled one that they come out even in (one and a half, or a whole number); else 0.
float evenPixels(const Pose2D& pose, int guiScale) {
    const float unit = pose.a * static_cast<float>(guiScale);
    return pose.a != 1.0f && pose.b == 0.0f && pose.c == 0.0f && unit >= 1.0f && (unit == 1.5f || unit == std::floor(unit)) ? unit : 0.0f;
}

// From one letter to the next, in screen pixels. At one and a half a stroke is 2 wide, and so is the gap: the same after every letter.
int pixelAdvance(const Glyph& g, float unit, bool bold) {
    if (unit == 1.5f) return g.advance * 3 / 2 + 1 + (bold ? 1 : 0);
    return static_cast<int>(static_cast<float>(g.advance + (bold ? 1 : 0)) * unit);
}

int pixelWidth(const Font& font, std::string_view text, float unit, bool bold) {
    int total = 0;
    for (const char32_t cp : decodeUtf8(text)) total += pixelAdvance(font.glyph(cp), unit, bold);
    return total;
}

}  // namespace

// Text in such a pose: every letter starts on a screen pixel, so all its strokes are as wide as each other.
void GuiGraphics::drawTextPixels(std::string_view text, float x, float y, std::uint32_t argb, bool bold, float unit, int shift) {
    const Pose2D& pose = renderer_.pose();
    const float gui = static_cast<float>(renderer_.guiScale());
    float left = 0.0f, top = 0.0f;
    pose.apply(x, y, left, top);
    float pen = std::floor(left * gui + 0.25f) + static_cast<float>(shift);
    top = std::floor(top * gui + 0.25f) + static_cast<float>(shift);
    const auto draw = [&](const Glyph& g, float px) {
        const bool fine = unit == 1.5f && g.oneAndHalf != nullptr;
        const float bias = unit == 1.5f && !fine ? 0.1f : 0.0f;  // (a sample must not fall between two font pixels)
        const float at = px + g.x0 * unit, py = top + std::floor(g.y0 * unit), du = bias * (g.u1 - g.u0) / (g.x1 - g.x0), dv = bias * (g.v1 - g.v0) / (g.y1 - g.y0);
        const auto across = [&](float sx) { return (sx / gui - pose.e) / pose.a; };
        const auto down = [&](float sy) { return (sy / gui - pose.f) / pose.a; };
        renderer_.quad(fine ? *g.oneAndHalf : *g.texture, across(at), down(py), across(at + (g.x1 - g.x0) * unit), down(py + (g.y1 - g.y0) * unit), g.u0 - du, g.v0 - dv, g.u1 - du, g.v1 - dv, argb);
    };
    for (const char32_t cp : decodeUtf8(text)) {
        const Glyph& g = font_.glyph(cp);
        if (g.texture != nullptr) {
            draw(g, pen);
            if (bold) draw(g, pen + std::floor(unit));
        }
        pen += static_cast<float>(pixelAdvance(g, unit, bold));
    }
}

float GuiGraphics::textAdvance(std::string_view text, bool bold) const {
    const float unit = evenPixels(renderer_.pose(), renderer_.guiScale());
    if (unit == 0.0f) return static_cast<float>(textWidth(text, bold));
    return static_cast<float>(pixelWidth(font_, text, unit, bold)) / unit;
}

void GuiGraphics::textIn(const std::string& words, float x, float y, int room, std::uint32_t argb, bool pointed, bool shadow, bool centred) {
    const int wide = textWidth(words) - 1;  // (the gap after the last letter needs no room)
    if (wide <= room) return text(words, centred ? x + static_cast<float>((room - wide) / 2) : x, y, argb, shadow);
    if (!pointed) return text(ellipsize(font_, words, room + 1), x, y, argb, shadow);
    const std::size_t line = std::hash<std::string>{}(words);
    Sliding* now = &sliding_[0];
    for (Sliding& s : sliding_) {
        if (s.line == line) {
            now = &s;
            break;
        }
        if (s.seen < now->seen) now = &s;  // (the one longest gone)
    }
    if (now->line != line || timeMillis_ - now->seen > 250.0) *now = {line, timeMillis_, timeMillis_};  // (pointed at anew: from the start)
    now->seen = timeMillis_;
    float left = 0.0f, top = 0.0f, right = 0.0f, foot = 0.0f;
    pose().apply(x, y - 2.0f, left, top);
    pose().apply(x + static_cast<float>(room + 1), y + 11.0f, right, foot);
    // (the clips are kept in the screen's own units and go through the pose there is when they are set: here, the screen's)
    const auto onScreen = [&](const auto& change) {
        const auto scaled = pose();
        pose() = {};
        pose().translate(static_cast<float>(insetX_), static_cast<float>(insetY_));
        change();
        pose() = scaled;
    };
    onScreen([&] {
        pushScissor(static_cast<int>(std::floor(left)) - insetX_, static_cast<int>(std::floor(top)) - insetY_, static_cast<int>(std::ceil(right)) - insetX_, static_cast<int>(std::ceil(foot)) - insetY_);
    });
    text(words, x - static_cast<float>(textSlide(timeMillis_ - now->since, wide - room)), y, argb, shadow);
    onScreen([&] { popScissor(); });
}

void GuiGraphics::textSmall(std::string_view words, float x, float y, std::uint32_t argb, bool shadow) {
    if (smallText == 1.0f) return text(words, x, y, argb, shadow);
    pushPose();
    pose().translate(x, y).scale(smallText);
    text(words, 0.0f, 0.0f, argb, shadow);
    popPose();
}

float GuiGraphics::textSmallInk(std::string_view words) const {
    if (smallText == 1.0f) return static_cast<float>(textWidth(words) - 1);
    const float gui = static_cast<float>(renderer_.guiScale()), unit = smallText * gui;
    return (static_cast<float>(pixelWidth(font_, words, unit, false)) - std::ceil(unit)) / gui;
}

int GuiGraphics::textSmallWidth(std::string_view words) const { return static_cast<int>(std::ceil(textSmallInk(words))) + 1; }

void GuiGraphics::altText(std::string_view text, float x, float y, std::uint32_t argb) {
    if (alt_ == nullptr) return;
    float pen = x;
    for (const char32_t cp : decodeUtf8(text)) {
        const Glyph& g = alt_->glyph(cp);
        if (g.texture != nullptr) renderer_.quad(*g.texture, pen + g.x0, y + g.y0, pen + g.x1, y + g.y1, g.u0, g.v0, g.u1, g.v1, argb);
        pen += static_cast<float>(g.advance);
    }
}

void GuiGraphics::setTooltip(const std::string& text, int mouseX, int mouseY, int wx, int wy, int ww, int wh) {
    tooltipPending_ = true;
    itemTooltipLines_.clear();
    tooltipText_ = text;
    tooltipMouseX_ = mouseX;
    tooltipMouseY_ = mouseY;
    tooltipX_ = wx;
    tooltipY_ = wy;
    tooltipW_ = ww;
    tooltipH_ = wh;
}

void GuiGraphics::setItemTooltip(std::vector<TooltipLine> lines, int mouseX, int mouseY) {
    tooltipPending_ = !lines.empty();
    tooltipText_.clear();
    itemTooltipLines_ = std::move(lines);
    itemTooltipMouseX_ = mouseX;
    itemTooltipMouseY_ = mouseY;
}

void GuiGraphics::tooltipBox(int x, int y, int width, int height) {
    if (consoleStyle && !menuColors.tooltip) return consoleTip(*this, x - 4, y - 4, width + 8, height + 8);
    renderer_.flush();
    blitSprite("tooltip/background", x - 12, y - 12, width + 24, height + 24);
    blitSprite("tooltip/frame", x - 12, y - 12, width + 24, height + 24);
}

std::string GuiGraphics::takeTooltip() {
    if (!tooltipPending_ || !itemTooltipLines_.empty()) return {};
    tooltipPending_ = false;
    return std::move(tooltipText_);
}

void GuiGraphics::renderTooltip() {
    if (!tooltipPending_) return;
    if (!itemTooltipLines_.empty()) {
        tooltipPending_ = false;
        const std::vector<TooltipLine> lines = std::move(itemTooltipLines_);
        itemTooltipLines_.clear();
        int width = 0;
        for (const TooltipLine& l : lines) width = std::max(width, font_.width(l.text));
        const int height = lines.size() == 1 ? 8 : 10 * static_cast<int>(lines.size()) + 2;
        // DefaultTooltipPositioner.
        int x = itemTooltipMouseX_ + 12;
        int y = itemTooltipMouseY_ - 12;
        if (x + width > guiWidth_) x = std::max(x - 24 - width, 4);
        if (y + height + 3 > guiHeight_) y = guiHeight_ - height - 3;
        tooltipBox(x, y, width, height);
        int lineY = y;
        for (std::size_t i = 0; i < lines.size(); ++i) {
            text(lines[i].text, static_cast<float>(x), static_cast<float>(lineY), lines[i].argb);
            lineY += 10 + (i == 0 ? 2 : 0);
        }
        return;
    }
    tooltipPending_ = false;

    // Wrap each paragraph to 170 px.
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start <= tooltipText_.size()) {
        const std::size_t end = std::min(tooltipText_.find('\n', start), tooltipText_.size());
        const std::string paragraph = tooltipText_.substr(start, end - start);
        if (paragraph.empty()) {
            lines.emplace_back();
        } else {
            for (std::string& line : wrapText(font_, paragraph, 170)) lines.push_back(std::move(line));
        }
        start = end + 1;
    }
    int textWidth = 0;
    for (const std::string& line : lines) textWidth = std::max(textWidth, font_.width(line));
    const int textHeight = lines.size() == 1 ? 8 : 10 * static_cast<int>(lines.size());

    // MenuTooltipPositioner: beside the cursor, nudged clear of the hovered widget.
    const auto offset = [](int a, int b, int c) {
        const float t = static_cast<float>(std::min(std::abs(a - b), c)) / static_cast<float>(c);
        return static_cast<int>(std::lround(static_cast<float>(c - 3) + t * (5.0f - static_cast<float>(c - 3))));
    };
    int px = tooltipMouseX_ + 12;
    int py = tooltipMouseY_;
    if (px + textWidth > guiWidth_ - 5) px = std::max(tooltipMouseX_ - 12 - textWidth, 9);
    py += 3;
    const int boxHeight = textHeight + 6;
    const int below = tooltipY_ + tooltipH_ + 3 + offset(0, 0, tooltipH_);
    if (below + boxHeight <= guiHeight_ - 5) {
        py += offset(py, tooltipY_, tooltipH_);
    } else {
        py -= boxHeight + offset(py, tooltipY_ + tooltipH_, tooltipH_);
    }
    if (consoleStyle) {  // (the rows under the one pointed at stay readable: the tip stands at the foot of the menu, or above a row that is there)
        px = (guiWidth_ - textWidth) / 2;
        py = guiHeight_ - 18 - boxHeight;
        if (tooltipY_ + tooltipH_ + 2 > py) py = tooltipY_ - boxHeight - 2;
    }

    tooltipBox(px, py, textWidth, textHeight);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        text(lines[i], static_cast<float>(px), static_cast<float>(py + 10 * static_cast<int>(i)), kWhite);
    }
}

void GuiGraphics::enableScissor(int x0, int y0, int x1, int y1) {
    scissorX0_ = std::clamp(x0, 0, guiWidth_);
    scissorY0_ = std::clamp(y0, 0, guiHeight_);
    scissorX1_ = std::clamp(x1, 0, guiWidth_);
    scissorY1_ = std::clamp(y1, 0, guiHeight_);
    scissorActive_ = true;
    renderer_.enableScissor(scissorX0_, scissorY0_, scissorX1_, scissorY1_);
}

void GuiGraphics::disableScissor() {
    scissorActive_ = false;
    renderer_.disableScissor();
}

void GuiGraphics::pushScissor(int x0, int y0, int x1, int y1) {
    scissorStack_.push_back({scissorActive_, scissorX0_, scissorY0_, scissorX1_, scissorY1_});
    if (scissorActive_) {  // never wider than the clip we are already inside
        x0 = std::max(x0, scissorX0_);
        y0 = std::max(y0, scissorY0_);
        x1 = std::min(x1, scissorX1_);
        y1 = std::min(y1, scissorY1_);
    }
    enableScissor(x0, y0, std::max(x1, x0), std::max(y1, y0));
}

void GuiGraphics::popScissor() {
    if (scissorStack_.empty()) return;
    const SavedScissor saved = scissorStack_.back();
    scissorStack_.pop_back();
    if (saved.active) {
        enableScissor(saved.x0, saved.y0, saved.x1, saved.y1);
    } else {
        disableScissor();
    }
}

bool GuiGraphics::containsPointInScissor(int x, int y) const {
    return !scissorActive_ ||
           (x >= scissorX0_ && x < scissorX1_ && y >= scissorY0_ && y < scissorY1_);
}

void GuiGraphics::text(std::string_view text, float x, float y, std::uint32_t argb, bool shadow,
                       bool underline, bool bold) {
    if ((argb & 0xFFFFFFu) == 0x404040u) argb = withAlphaOf(argb, menuColors.ink);  // (every label on a panel, ours and the game's)
    if ((argb & 0xFC000000u) == 0) return;  // effectively transparent: the game skips it too
    renderer_.setTextMode(true);
    const float across = renderer_.pose().a * static_cast<float>(renderer_.guiScale());  // (a font pixel on the screen)
    const bool turned = renderer_.pose().b != 0.0f || across <= 0.0f;  // (the splash text: LCE's own has the colour's shadow, a whole pixel off)
    const float off = turned || !consoleStyle ? 1.0f : static_cast<float>(dropPixels(across)) / across;
    if (const float unit = evenPixels(renderer_.pose(), renderer_.guiScale()); unit > 0.0f) {
        if (shadow) drawTextPixels(text, x, y, dropColor(argb), bold, unit, dropPixels(unit));
        drawTextPixels(text, x, y, argb, bold, unit, 0);
    } else {
        if (shadow) drawTextPass(text, x + off, y + off, turned ? shadowColor(argb) : dropColor(argb), bold);
        drawTextPass(text, x, y, argb, bold);
    }
    if (underline) {
        const float w = textAdvance(text, bold);
        // The underline is a 1px bar on the line below the baseline.
        if (shadow) {
            renderer_.fill(x + off, y + 8.0f + off, x + off + w, y + 9.0f + off, turned ? shadowColor(argb) : dropColor(argb));
        }
        renderer_.fill(x, y + 8.0f, x + w, y + 9.0f, argb);
    }
    renderer_.setTextMode(false);
}

}  // namespace falcon
