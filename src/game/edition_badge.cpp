#include "falcon/game/edition_badge.hpp"

#include "falcon/ui/rect.hpp"
#include "falcon/ui/widgets.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace falcon {
namespace {

using Rgba = std::array<std::uint8_t, 4>;

constexpr int kWidth = 512;
constexpr int kHeight = 64;

constexpr Rgba kBlack = {0, 0, 0, 255};
constexpr Rgba kRing = {0, 0, 0, 238};  // translucent outer edge of the outline

// Geometry of the original "STANDARD EDITION" badge (x in pixels). All glyphs share rows 4..43 for
// the face; the letter E occupies x 209..249 and the whole EDITION word runs to x 507.
constexpr int kEFaceLeft = 209;
constexpr int kEFaceRight = 249;
constexpr int kEditionFirstColumn = 203;  // transparent margin just left of the E
constexpr int kEditionFaceLeft = 208;     // where the E's face starts in the original
constexpr int kEditionFaceRight = 507;    // right end of the N
constexpr int kEMid = 230;                // a column through the middle of the E's arms

// Layout of the new text (face to face, in pixels).
constexpr int kLetterGap = 7;
constexpr int kWordGap = 18;
constexpr int kCWidth = kEFaceRight - kEFaceLeft + 1;  // 41
constexpr int kPlusWidth = 33;

// The plus: an 11px wide vertical bar (rows 8..39) crossed by a 10px thick bar (rows 19..28).
constexpr int kPlusBarWidth = 11;
constexpr int kPlusTop = 8;
constexpr int kPlusBottom = 39;
constexpr int kPlusArmTop = 19;
constexpr int kPlusArmBottom = 28;

Rgba get(const Image& img, int x, int y) {
    const std::size_t i = (static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)) * 4;
    return {img.rgba[i], img.rgba[i + 1], img.rgba[i + 2], img.rgba[i + 3]};
}

void put(Image& img, int x, int y, const Rgba& c) {
    const std::size_t i = (static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x)) * 4;
    img.rgba[i] = c[0];
    img.rgba[i + 1] = c[1];
    img.rgba[i + 2] = c[2];
    img.rgba[i + 3] = c[3];
}

Image blank() {
    Image img;
    img.width = kWidth;
    img.height = kHeight;
    img.rgba.assign(static_cast<std::size_t>(kWidth) * kHeight * 4, 0);
    return img;
}

bool inBounds(int x, int y) { return x >= 0 && x < kWidth && y >= 0 && y < kHeight; }

// Composites `src` over `dst` (straight alpha).
void alphaOver(Image& dst, const Image& src) {
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            const Rgba s = get(src, x, y);
            if (s[3] == 0) continue;
            const Rgba d = get(dst, x, y);
            const float sa = static_cast<float>(s[3]) / 255.0f;
            const float da = static_cast<float>(d[3]) / 255.0f;
            const float oa = sa + da * (1.0f - sa);
            Rgba out{};
            for (int c = 0; c < 3; ++c) {
                const float v = (static_cast<float>(s[static_cast<std::size_t>(c)]) * sa +
                                 static_cast<float>(d[static_cast<std::size_t>(c)]) * da * (1.0f - sa)) /
                                oa;
                out[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(std::lround(v));
            }
            out[3] = static_cast<std::uint8_t>(std::lround(oa * 255.0f));
            put(dst, x, y, out);
        }
    }
}

// The font's outline: 3px solid black around everything opaque (the diagonal corner pixel is
// left out, which chamfers corners by one pixel) plus a 1px translucent ring outside it.
void addOutline(Image& layer) {
    std::vector<std::uint8_t> solid(static_cast<std::size_t>(kWidth) * kHeight, 0);
    std::vector<std::uint8_t> ring(solid.size(), 0);
    const auto at = [](int x, int y) {
        return static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x);
    };

    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            if (get(layer, x, y)[3] == 0) continue;
            for (int dy = -4; dy <= 4; ++dy) {
                for (int dx = -4; dx <= 4; ++dx) {
                    const int cheb = std::max(std::abs(dx), std::abs(dy));
                    const int corner = std::min(std::abs(dx), std::abs(dy));
                    const int nx = x + dx;
                    const int ny = y + dy;
                    if (!inBounds(nx, ny)) continue;
                    if (cheb <= 3 && !(cheb == 3 && corner == 3)) {
                        solid[at(nx, ny)] = 1;
                    } else if (cheb <= 4 && !(cheb == 4 && corner >= 3)) {
                        ring[at(nx, ny)] = 1;  // outer edge (and the chamfered corner pixel)
                    }
                }
            }
        }
    }
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            if (get(layer, x, y)[3] != 0) continue;
            if (solid[at(x, y)] != 0) {
                put(layer, x, y, kBlack);
            } else if (ring[at(x, y)] != 0) {
                put(layer, x, y, kRing);
            }
        }
    }
}

bool isLight(const Rgba& c) { return c[3] == 255 && c[0] >= 190; }
bool isBlack(const Rgba& c) { return c[3] == 255 && c[0] < 30 && c[1] < 30 && c[2] < 30; }

// Spot checks that this really is the STANDARD EDITION lettering where we expect it.
bool looksLikeOriginalBadge(const Image& img) {
    if (img.width != kWidth || img.height != kHeight ||
        img.rgba.size() != static_cast<std::size_t>(kWidth) * kHeight * 4) {
        return false;
    }
    const bool shape = isLight(get(img, 215, 8)) &&   // E: top arm
                       isLight(get(img, 240, 8)) &&
                       isLight(get(img, 212, 24)) &&  // E: stem
                       isLight(get(img, 240, 38)) &&  // E: bottom arm
                       isBlack(get(img, 242, 26)) &&  // E: counter between the arms
                       get(img, 195, 30)[3] < 40;     // empty margin left of the E
    if (!shape) return false;

    // The plus is coloured by sampling the E, so those samples must be solid pixels.
    if (get(img, kEMid, 4)[3] != 255 || get(img, kEMid, 13)[3] != 255 ||
        get(img, kEFaceLeft, 8)[3] != 255 || get(img, kEFaceRight, 8)[3] != 255) {
        return false;
    }
    for (int row = 43; row <= 50; ++row) {
        if (get(img, kEMid, row)[3] != 255) return false;
    }
    return true;
}

// A letter whose face is these rectangles, with extrusion band and outline, using colours sampled
// from the E so it matches the lettering.
Image renderFace(const Image& orig, std::initializer_list<Rect> rects) {
    const Rgba fill = get(orig, kEMid, 8);
    const Rgba topEdge = get(orig, kEMid, 4);
    const Rgba highlight = get(orig, kEMid, 13);
    const Rgba leftEdge = get(orig, kEFaceLeft, 8);
    const Rgba rightEdge = get(orig, kEFaceRight, 8);
    std::array<Rgba, 8> band{};
    for (int k = 1; k <= 8; ++k) band[static_cast<std::size_t>(k - 1)] = get(orig, kEMid, 43 + k - 1);

    std::vector<std::uint8_t> face(static_cast<std::size_t>(kWidth) * kHeight, 0);
    const auto idx = [](int x, int y) {
        return static_cast<std::size_t>(y) * kWidth + static_cast<std::size_t>(x);
    };
    const auto isFace = [&](int x, int y) { return inBounds(x, y) && face[idx(x, y)] != 0; };

    for (const Rect& r : rects) {
        for (int y = r.y; y < r.y + r.height; ++y) {
            for (int x = r.x; x < r.x + r.width; ++x) face[idx(x, y)] = 1;
        }
    }

    Image layer = blank();
    for (int y = 0; y < kHeight; ++y) {
        for (int x = 0; x < kWidth; ++x) {
            if (isFace(x, y)) {
                if (!isFace(x, y + 1)) {
                    put(layer, x, y, highlight);
                } else if (!isFace(x, y - 1)) {
                    put(layer, x, y, topEdge);
                } else if (!isFace(x - 1, y)) {
                    put(layer, x, y, leftEdge);
                } else if (!isFace(x + 1, y)) {
                    put(layer, x, y, rightEdge);
                } else {
                    put(layer, x, y, fill);
                }
            } else {
                // Extrusion: up to 8px of dark band below any face pixel.
                for (int k = 1; k <= 8; ++k) {
                    if (isFace(x, y - k)) {
                        put(layer, x, y, band[static_cast<std::size_t>(k - 1)]);
                        break;
                    }
                }
            }
        }
    }
    addOutline(layer);
    return layer;
}

Image renderPlus(const Image& orig, int left) {
    return renderFace(orig, {{left + (kPlusWidth - kPlusBarWidth) / 2, kPlusTop, kPlusBarWidth, kPlusBottom - kPlusTop + 1},
                             {left, kPlusArmTop, kPlusWidth, kPlusArmBottom - kPlusArmTop + 1}});
}

// EDITION, unchanged, with its E's face starting at column `face`.
Image withEdition(const Image& orig, int face) {
    Image out = blank();
    const int shift = face - kEditionFaceLeft;
    for (int y = 0; y < kHeight; ++y) {
        for (int x = kEditionFirstColumn; x < kWidth; ++x) {
            if (inBounds(x + shift, y)) put(out, x + shift, y, get(orig, x, y));
        }
    }
    return out;
}

}  // namespace

std::optional<Image> makeWiiEditionBadge(const Image& orig) {
    if (!looksLikeOriginalBadge(orig)) return std::nullopt;
    constexpr int kStem = 11, kTop = 4, kCell = 8, kTall = 5 * kCell;  // (the letters' stems, and rows 4..43 in five)
    const int total = 5 * kStem + kLetterGap + kStem + kLetterGap + kStem + kWordGap + kEditionFaceRight - kEditionFaceLeft + 1;
    const int w = (kWidth - total) / 2, i1 = w + 5 * kStem + kLetterGap, i2 = i1 + kStem + kLetterGap;
    Image out = withEdition(orig, i2 + kStem + kWordGap);
    // W, five stems wide: the two sides, the middle's peak, all joined, then two feet.
    alphaOver(out, renderFace(orig, {{w, kTop, kStem, 4 * kCell},
                                     {w + 4 * kStem, kTop, kStem, 4 * kCell},
                                     {w + 2 * kStem, kTop + 2 * kCell, kStem, 2 * kCell},
                                     {w, kTop + 3 * kCell, 5 * kStem, kCell},
                                     {w + kStem, kTop + 4 * kCell, kStem, kCell},
                                     {w + 3 * kStem, kTop + 4 * kCell, kStem, kCell}}));
    alphaOver(out, renderFace(orig, {{i1, kTop, kStem, kTall}}));
    alphaOver(out, renderFace(orig, {{i2, kTop, kStem, kTall}}));
    return out;
}

std::optional<Image> make3dsEditionBadge(const Image& orig) {
    if (!looksLikeOriginalBadge(orig)) return std::nullopt;
    constexpr int kStem = 11, kTop = 4, kCell = 8, kWide = kCWidth;  // (rows 4..43 in five, as above)
    constexpr int total = 3 * kWide + 2 * kLetterGap + kWordGap + kEditionFaceRight - kEditionFaceLeft + 1;
    const int three = (kWidth - total) / 2, d = three + kWide + kLetterGap, s = d + kWide + kLetterGap;
    const auto row = [](int x, int cell, int width = kCWidth) { return Rect{x, kTop + cell * kCell, width, kCell}; };
    Image out = withEdition(orig, s + kWide + kWordGap);
    alphaOver(out, renderFace(orig, {row(three, 0), row(three, 2), row(three, 4), {three + kWide - kStem, kTop, kStem, 5 * kCell}}));
    alphaOver(out, renderFace(orig, {row(d, 0, kWide - 6), row(d, 4, kWide - 6), {d, kTop, kStem, 5 * kCell}, {d + kWide - kStem, kTop + kCell, kStem, 3 * kCell}}));
    alphaOver(out, renderFace(orig, {row(s, 0), row(s, 1, kStem), row(s, 2), row(s + kWide - kStem, 3, kStem), row(s, 4)}));
    return out;
}

std::optional<Image> makeCppEditionBadge(const Image& originalBadge) {
    if (!looksLikeOriginalBadge(originalBadge)) return std::nullopt;
    const Image& orig = originalBadge;

    // Face-to-face layout of "C++ EDITION", centred like the original text (faces at 4..507).
    const int editionWidth = kEditionFaceRight - kEditionFaceLeft + 1;
    const int total = kCWidth + kLetterGap + kPlusWidth + kLetterGap + kPlusWidth + kWordGap + editionWidth;
    const int cFace = (kWidth - total) / 2;
    const int plus1Face = cFace + kCWidth + kLetterGap;
    const int plus2Face = plus1Face + kPlusWidth + kLetterGap;
    const int editionFace = plus2Face + kPlusWidth + kWordGap;

    Image out = withEdition(orig, editionFace);

    // C: the E (columns 205..252) with the middle arm removed.
    constexpr int kCellLeft = 205;
    constexpr int kCellRight = 252;
    const int cellShift = cFace - kEFaceLeft;
    Image cLayer = blank();
    for (int y = 0; y < kHeight; ++y) {
        for (int x = kCellLeft; x <= kCellRight; ++x) {
            Rgba c = get(orig, x, y);
            if (y >= 18 && y <= 21) {
                c = get(orig, x, 17);  // the band under the top arm carries on
            } else if (y >= 22 && y <= 32) {
                // Counter: keep only the stem, everything right of it is black.
                if (x >= 220) {
                    c = kBlack;
                } else if (x == 219) {
                    c = get(orig, 219, 16);  // the stem's right edge pixel
                }
            }
            put(cLayer, x + cellShift, y, c);
        }
    }
    alphaOver(out, cLayer);

    // ++
    alphaOver(out, renderPlus(orig, plus1Face));
    alphaOver(out, renderPlus(orig, plus2Face));
    return out;
}

std::optional<Image> buildEditionBadge(const ResourceManager& resources) {
    const auto original = TextureManager::decode(resources, kEditionTexturePath);
    if (!original) return std::nullopt;
#ifdef __3DS__
    return make3dsEditionBadge(*original);
#else
    return consoleStyle ? makeWiiEditionBadge(*original) : makeCppEditionBadge(*original);
#endif
}

bool installEditionBadge(const ResourceManager& resources, TextureManager& textures) {
    const auto badge = buildEditionBadge(resources);
    if (!badge) return false;
    textures.add(kEditionTexturePath, *badge);
    return true;
}

}  // namespace falcon
