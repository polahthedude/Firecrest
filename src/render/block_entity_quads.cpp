#include "falcon/render/block_entity_quads.hpp"

#include "falcon/util/text_util.hpp"
#include "falcon/text/styled_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace falcon {
namespace {

struct Dye {
    const char* name;
    std::uint32_t text, diffuse;
};
constexpr Dye kDyes[] = {{"white", 0xFFFFFF, 0xF9FFFE},      {"orange", 0xFF681F, 0xF9801D}, {"magenta", 0xFF00FF, 0xC74EBD}, {"light_blue", 0x9AC0CD, 0x3AB3DA},
                         {"yellow", 0xFFFF00, 0xFED83D},     {"lime", 0xBFFF00, 0x80C71F},   {"pink", 0xFF69B4, 0xF38BAA},    {"gray", 0x808080, 0x474F52},
                         {"light_gray", 0xD3D3D3, 0x9D9D97}, {"cyan", 0x00FFFF, 0x169C9C},   {"purple", 0xA020F0, 0x8932B8},  {"blue", 0x0000FF, 0x3C44AA},
                         {"brown", 0x8B4513, 0x835432},      {"green", 0x00FF00, 0x5E7C16},  {"red", 0xFF0000, 0xB02E26},     {"black", 0x000000, 0x1D1D21}};

const Dye* dyeOf(std::string_view name) {
    if (name.starts_with("minecraft:")) name.remove_prefix(10);
    for (const Dye& d : kDyes) {
        if (name == d.name) return &d;
    }
    return nullptr;
}

using M = std::array<double, 12>;  // 3 x 4, row major
M mul(const M& a, const M& b) {
    M r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) {
            double v = j == 3 ? a[static_cast<std::size_t>(i * 4 + 3)] : 0.0;
            for (int k = 0; k < 3; ++k) v += a[static_cast<std::size_t>(i * 4 + k)] * b[static_cast<std::size_t>(k * 4 + j)];
            r[static_cast<std::size_t>(i * 4 + j)] = v;
        }
    }
    return r;
}
M translate(double x, double y, double z) { return {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}; }
M scale(double x, double y, double z) { return {x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0}; }
M rotY(double degrees) {
    const double a = degrees * 3.14159265358979323846 / 180.0;
    return {std::cos(a), 0, std::sin(a), 0, 0, 1, 0, 0, -std::sin(a), 0, std::cos(a), 0};
}
std::array<double, 3> apply(const M& m, double x, double y, double z) {
    return {m[0] * x + m[1] * y + m[2] * z + m[3], m[4] * x + m[5] * y + m[6] * z + m[7], m[8] * x + m[9] * y + m[10] * z + m[11]};
}

}  // namespace

std::uint32_t dyeTextColor(std::string_view dye) {
    const Dye* d = dyeOf(dye);
    return d != nullptr ? d->text : 0;
}
std::uint32_t dyeDiffuseColor(std::string_view dye) {
    const Dye* d = dyeOf(dye);
    return d != nullptr ? d->diffuse : 0xF9FFFE;
}
bool isDyeName(std::string_view dye) { return dyeOf(dye) != nullptr; }

bool isSignBlock(std::string_view name) { return name.ends_with("_sign"); }
bool isHangingSign(std::string_view name) { return name.ends_with("_hanging_sign"); }
std::string signWood(std::string_view name) {
    for (const char* suffix : {"_wall_hanging_sign", "_hanging_sign", "_wall_sign", "_sign"}) {
        if (name.ends_with(suffix)) return std::string(name.substr(0, name.size() - std::string_view(suffix).size()));
    }
    return std::string(name);
}
float signYRotation(const BlockRegistry& registry, Block block) {
    const std::string& name = registry.type(block).name;
    if (name.find("_wall_") != std::string::npos) {
        const std::string_view f = registry.get(block, "facing");
        return f == "west" ? 90.0f : f == "north" ? 180.0f : f == "east" ? 270.0f : 0.0f;
    }
    return 22.5f * static_cast<float>(std::atoi(std::string(registry.get(block, "rotation")).c_str()));
}
int signMaxLineWidth(bool hanging) { return hanging ? 60 : 90; }
int signLineHeight(bool hanging) { return hanging ? 9 : 10; }
std::uint32_t signDarkColor(const SignSideText& side) {
    const std::uint32_t c = dyeTextColor(side.color);
    if (c == 0 && side.glow) return 0xF0EBCC;
    const auto part = [c](int shift) { return static_cast<std::uint32_t>(static_cast<double>((c >> shift) & 0xFF) * 0.4) << shift; };
    return part(16) | part(8) | part(0);
}

std::vector<ExtraQuad> signTextQuads(const BlockModels& models, const Font& font, Block block, const SignSideText& front, const SignSideText& back) {
    std::vector<ExtraQuad> out;
    const BlockRegistry& registry = models.registry();
    const std::string& name = registry.type(block).name;
    if (!isSignBlock(name)) return out;
    const bool hanging = isHangingSign(name), wall = name.find("_wall_") != std::string::npos;
    const double angle = signYRotation(registry, block);
    const int lineHeight = signLineHeight(hanging), maxWidth = signMaxLineWidth(hanging);
    const int midpoint = 4 * lineHeight / 2;
    for (const bool isFront : {true, false}) {
        const SignSideText& side = isFront ? front : back;
        if (side.empty()) continue;
        // StandingSignRenderer / HangingSignRenderer.textTransformation, the back turned round.
        M m;
        if (hanging) {
            m = mul(mul(translate(0.5, 0.9375, 0.5), rotY(-angle)), translate(0.0, -0.3125, 0.0));
            if (!isFront) m = mul(m, rotY(180.0));
            m = mul(mul(m, translate(0.0, -0.32, 0.073)), scale(0.0140625, -0.0140625, 0.0140625));
        } else {
            m = mul(translate(0.5, 0.5, 0.5), rotY(-angle));
            if (wall) m = mul(m, translate(0.0, -0.3125, -0.4375));
            if (!isFront) m = mul(m, rotY(180.0));
            m = mul(mul(m, translate(0.0, 1.0 / 3.0, 0.046666667)), scale(0.010416667, -0.010416667, 0.010416667));
        }
        // The way the text faces: the turn's +z.
        const std::array<double, 3> facing = {m[2], m[6], m[10]};
        const std::uint32_t rgb = side.glow ? dyeTextColor(side.color) : signDarkColor(side);
        for (int line = 0; line < 4; ++line) {
            // The part of the line that fits (the editor keeps lines inside the width anyway), each letter in its span's colour (a
            // component's, from a command; else the sign's) and bold drawn twice a pixel apart, a pixel wider.
            struct Letter {
                char32_t cp;
                std::uint32_t rgb;
                bool bold;
            };
            std::vector<Letter> shown;
            int width = 0;
            for (const TextSpan& span : parseLegacyFormatting(side.lines[static_cast<std::size_t>(line)])) {
                const std::uint32_t spanRgb = span.hasColor ? span.rgb : rgb;
                for (const char32_t cp : decodeUtf8(span.text)) {
                    const int advance = font.glyph(cp).advance + (span.bold ? 1 : 0);
                    if (width + advance > maxWidth) break;
                    width += advance;
                    shown.push_back({cp, spanRgb, span.bold});
                }
            }
            double pen = -(width / 2);
            const double y = line * lineHeight - midpoint;
            for (const Letter& letter : shown) {
                const char32_t cp = letter.cp;
                const Glyph& g = font.glyph(cp);
                for (int pass = 0; pass < (letter.bold ? 2 : 1) && g.texture != nullptr && g.sheet != nullptr; ++pass) {
                    const double bx = pass;  // (the bold copy, a pixel on)
                    const int tw = g.texture->width(), th = g.texture->height();
                    const int rx = static_cast<int>(std::lround(g.u0 * tw)), ry = static_cast<int>(std::lround(g.v0 * th));
                    const int rw = static_cast<int>(std::lround(g.u1 * tw)) - rx, rh = static_cast<int>(std::lround(g.v1 * th)) - ry;
                    const BlockModels::SubRect r = models.subRect(*g.sheet, rx, ry, rw, rh);
                    ExtraQuad e;
                    e.rgb = letter.rgb;
                    e.glow = side.glow;
                    e.quad.layer = r.layer;
                    e.quad.type = RenderType::Cutout;
                    e.quad.shade = false;
                    e.quad.ao = false;
                    const double x0 = pen + bx + g.x0, x1 = pen + bx + g.x1, y0 = y + g.y0, y1 = y + g.y1;
                    const double corners[4][4] = {{x0, y0, 0, 0}, {x0, y1, 0, r.th}, {x1, y1, r.tw, r.th}, {x1, y0, r.tw, 0}};
                    std::array<std::array<double, 3>, 4> p;
                    for (int i = 0; i < 4; ++i) p[static_cast<std::size_t>(i)] = apply(m, corners[i][0], corners[i][1], 0.0);
                    const std::array<double, 3> e1{p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2]}, e2{p[2][0] - p[0][0], p[2][1] - p[0][1], p[2][2] - p[0][2]};
                    const std::array<double, 3> normal{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                    const bool flip = normal[0] * facing[0] + normal[1] * facing[1] + normal[2] * facing[2] < 0.0;  // (counter-clockwise seen from the front)
                    for (int i = 0; i < 4; ++i) {
                        const int k = flip ? (4 - i) % 4 : i;
                        e.quad.pos[static_cast<std::size_t>(i)] = {static_cast<float>(p[static_cast<std::size_t>(k)][0]), static_cast<float>(p[static_cast<std::size_t>(k)][1]),
                                                                   static_cast<float>(p[static_cast<std::size_t>(k)][2])};
                        e.quad.uv[static_cast<std::size_t>(i)] = {static_cast<float>(corners[k][2]), static_cast<float>(corners[k][3])};
                    }
                    const double ax = std::abs(facing[0]), az = std::abs(facing[2]);
                    e.quad.face = static_cast<std::uint8_t>(ax > az ? (facing[0] > 0 ? kEast : kWest) : (facing[2] > 0 ? kSouth : kNorth));
                    e.quad.axial = std::max(ax, az) > 0.99999;
                    out.push_back(e);
                }
                pen += g.advance + (letter.bold ? 1 : 0);
            }
        }
    }
    return out;
}

}  // namespace falcon
