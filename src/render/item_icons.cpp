#include "falcon/render/item_icons.hpp"
#include "falcon/util/thread_local.hpp"
#include "falcon/platform/system_info.hpp"
#include "falcon/render/block_entity_quads.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/brewing.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/enchantments.hpp"

#include "entity_draw.hpp"

#include <nlohmann/json.hpp>
#include <stb_image.h>  // (the declaration of stbi_zlib_decode_buffer)

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif !defined(GEKKO)  // (the Wii: libogc threads, no nice values)
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace falcon {

namespace {
const ItemStack*& tDrawing() {
    FALCON_THREAD_LOCAL(value, const ItemStack*);
    return value;
}  // the stack render() is making the picture of (a banner's patterns)
constexpr std::chrono::milliseconds kForgotten{250};  // a picture not asked for again in this long is not on screen any more
constexpr std::chrono::milliseconds kPutEvery{50};    // see putReadyInAtlas
}  // namespace

using nlohmann::json;

namespace {

std::string stripNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

constexpr double kPi = 3.14159265358979323846;

// ---------------------------------------------------------------------------------------------------------------
// Resolving an item definition

std::uint32_t rgbOf(const json& v, std::uint32_t fallback = 0xFFFFFF) {
    if (v.is_number_integer()) return static_cast<std::uint32_t>(v.get<std::int64_t>()) & 0xFFFFFFu;  // the game writes ARGB as a signed int
    return fallback;
}

std::vector<std::uint32_t> readTints(const json& node, const BlockModels* colors, std::vector<std::uint8_t>& fromStack) {
    std::vector<std::uint32_t> out;
    const auto tints = node.find("tints");
    if (tints == node.end() || !tints->is_array()) return out;
    for (const json& t : *tints) {
        const std::string type = stripNamespace(t.value("type", std::string()));
        std::uint32_t rgb = 0xFFFFFF;
        fromStack.push_back(type == "dye" || type == "potion" ? 1 : 0);
        if (type == "constant") {
            rgb = rgbOf(t.value("value", json()));
        } else if (type == "grass") {
            const double temperature = t.value("temperature", 0.5);
            const double downfall = t.value("downfall", 1.0);
            rgb = colors != nullptr ? colors->grassColor(temperature, downfall) : 0x91BD59;
        } else if (type == "foliage") {
            rgb = colors != nullptr ? colors->foliageColor(0.8, 0.4) : 0x77AB2F;
        } else {  // dye, potion, firework, map_color, team, custom_model_data: what the item looks like without the component
            rgb = rgbOf(t.value("default", json()));
        }
        out.push_back(rgb);
    }
    return out;
}

bool contextMatches(const json& when, const std::string& context) {
    if (when.is_string()) return stripNamespace(when.get<std::string>()) == context;
    if (when.is_array()) {
        for (const json& w : when) {
            if (w.is_string() && stripNamespace(w.get<std::string>()) == context) return true;
        }
    }
    return false;
}

void resolveNode(const json& node, const BlockModels* colors, ResolvedItemModel& out, int depth, const std::string& context) {
    if (!node.is_object() || depth > 12) return;
    const std::string type = stripNamespace(node.value("type", std::string()));
    if (type == "model") {
        IconPart part;
        part.model = stripNamespace(node.value("model", std::string()));
        part.tints = readTints(node, colors, part.fromStack);
        if (!part.model.empty()) out.parts.push_back(std::move(part));
    } else if (type == "condition") {
        // Nothing is being used, selected or broken: the "off" branch.
        if (const auto f = node.find("on_false"); f != node.end()) resolveNode(*f, colors, out, depth + 1, context);
    } else if (type == "select") {
        const std::string property = stripNamespace(node.value("property", std::string()));
        const json* chosen = nullptr;
        const auto cases = node.find("cases");
        // A select on the display context (e.g. a spear: a flat icon in the menu, a 3D model in the hand) picks the case that
        // lists the context we are rendering for; the fallback covers the rest (held items are the fallback for spears).
        if (property == "display_context" && cases != node.end() && cases->is_array()) {
            for (const json& c : *cases) {
                if (c.contains("when") && contextMatches(c["when"], context) && c.contains("model")) {
                    chosen = &c["model"];
                    break;
                }
            }
        }
        if (chosen == nullptr) {
            if (const auto f = node.find("fallback"); f != node.end()) {
                chosen = &*f;
            } else if (cases != node.end() && cases->is_array() && !cases->empty() && (*cases)[0].contains("model")) {
                chosen = &(*cases)[0]["model"];
            }
        }
        if (chosen != nullptr) resolveNode(*chosen, colors, out, depth + 1, context);
    } else if (type == "range_dispatch") {
        const json* chosen = nullptr;
        if (const auto f = node.find("fallback"); f != node.end()) {
            chosen = &*f;
        } else if (const auto entries = node.find("entries"); entries != node.end() && entries->is_array()) {
            double best = 1e300;  // the lowest threshold: a compass pointing one way, a clock at the start
            for (const json& e : *entries) {
                const double threshold = e.value("threshold", 0.0);
                if (e.contains("model") && threshold < best) {
                    best = threshold;
                    chosen = &e["model"];
                }
            }
        }
        if (chosen != nullptr) resolveNode(*chosen, colors, out, depth + 1, context);
    } else if (type == "composite") {
        if (const auto models = node.find("models"); models != node.end() && models->is_array()) {
            for (const json& m : *models) resolveNode(m, colors, out, depth + 1, context);
        }
    } else if (type == "special") {
        IconPart part;
        part.model = stripNamespace(node.value("base", std::string()));
        if (const auto m = node.find("model"); m != node.end() && m->is_object()) {
            part.special = stripNamespace(m->value("type", std::string()));
            part.specialDetail = stripNamespace(m->value("color", m->value("kind", std::string())));
            if (part.special == "player_head") part.special = "head", part.specialDetail = "player";  // (a type of its own, for the skin)
            part.specialTexture = stripNamespace(m->value("texture", std::string()));  // a chest's: "normal", "trapped", "ender", "copper" ...
        }
        if (!part.model.empty()) out.parts.push_back(std::move(part));
    } else if (type == "empty") {
        out.empty = true;
    }
    // bundle/selected_item and anything unknown draws nothing
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The compass and clock in the hand

const char* dimensionId(int dimension) {
    return dimension == 1 ? "minecraft:the_nether" : dimension == 2 ? "minecraft:the_end" : "minecraft:overworld";
}

double compassTurn(double x, double z, double yawDegrees, double targetX, double targetZ) {
    // Minecraft's yaw: the facing is (-sin, cos) in (x, z) and the player's right hand is (-cos, -sin). Both are measured from the target.
    const double yaw = yawDegrees * kPi / 180.0;
    const double dx = targetX - x, dz = targetZ - z;
    const double ahead = dz * std::cos(yaw) - dx * std::sin(yaw);
    const double right = -dx * std::cos(yaw) - dz * std::sin(yaw);
    const double turn = std::atan2(right, ahead) / (2.0 * kPi);
    return turn - std::floor(turn);
}

std::string compassModel(double turn, const char* item) {
    // items/compass.json: its 33 thresholds (0.0, 0.5, 1.5 ... 31.5) start at compass_16 and count round, wrapping at 32.
    const long long frame = (16 + static_cast<long long>(std::floor(turn * 32.0 + 0.5))) % 32;
    char name[48];
    std::snprintf(name, sizeof name, "item/%s_%02lld", item, frame);
    return name;
}

std::string clockModel(double dayFraction) {
    const long long frame = static_cast<long long>(std::floor(dayFraction * 64.0 + 0.5)) % 64;  // items/clock.json: 65 thresholds, the same rounding
    char name[32];
    std::snprintf(name, sizeof name, "item/clock_%02lld", frame);
    return name;
}

std::optional<std::array<int, 3>> trackedLodestone(const std::string& components, int dimension) {
    const std::string value = componentValue(components, "lodestone_tracker");  // {target:{dimension:"minecraft:overworld",pos:[I;x,y,z]},tracked:1b}
    if (value.find(dimensionId(dimension)) == std::string::npos) return std::nullopt;
    const std::size_t at = value.find("pos:[I;");
    if (at == std::string::npos) return std::nullopt;
    std::array<int, 3> pos{};
    if (std::sscanf(value.c_str() + at + 7, "%d,%d,%d", &pos[0], &pos[1], &pos[2]) != 3) return std::nullopt;
    return pos;
}

namespace {
float wrapUnit(float v) { return v - std::floor(v); }
}  // namespace

float ItemDials::Needle::at(long long gameTime, float target, float factor) {
    if (gameTime != tick) {
        tick = gameTime;
        delta += (wrapUnit(target - rotation + 0.5f) - 0.5f) * 0.1f;
        delta *= factor;
        rotation = wrapUnit(rotation + delta);
    }
    return rotation;
}

float ItemDials::random() {
    seed_ = seed_ * 1664525u + 1013904223u;
    return static_cast<float>(seed_ >> 8) / 16777216.0f;
}

std::string ItemDials::model(const std::string& name, const std::string& components, const At* at, int seed) {
    const long long t = world.gameTime;
    if (name == "clock") {
        const bool overworld = world.dimension == 0;
        const float target = overworld ? daycycle::timeOfDay(static_cast<double>(world.dayTime)) : random();
        return clockModel(clock_[overworld ? 0 : 1].at(t, target, 0.9f));
    }
    const bool recovery = name == "recovery_compass";
    if (!recovery && name != "compass") return {};
    std::optional<std::array<double, 2>> target;
    if (recovery) {
        if (world.lastDeath && world.lastDeathDimension == world.dimension) target = std::array<double, 2>{(*world.lastDeath)[0] + 0.5, (*world.lastDeath)[2] + 0.5};
    } else if (components.find("lodestone_tracker") != std::string::npos) {
        if (const auto pos = trackedLodestone(components, world.dimension)) target = std::array<double, 2>{(*pos)[0] + 0.5, (*pos)[2] + 0.5};
    } else if (world.dimension == 0) {
        target = std::array<double, 2>{world.spawnX, world.spawnZ};
    }
    const char* item = recovery ? "recovery_compass" : "compass";
    const int k = recovery ? 1 : 0;
    if (!target) {  // (CompassAngleState.getRandomlySpinningRotation: the spin, plus the seed's offset, `hash(seed) / 2^31`, in Java's int)
        const auto hashed = static_cast<std::int32_t>(static_cast<std::uint32_t>(seed) * 1327217883u);
        const float offset = static_cast<float>(hashed) / 2.1474836E9f;
        return compassModel(wrapUnit(spin_[k].at(t, random(), 0.8f) + offset), item);
    }
    if (at != nullptr) return compassModel(compassTurn(at->x, at->z, at->yaw, (*target)[0], (*target)[1]), item);
    // The player's: the angle to the target plus a needle that follows the way the player faces, wobbling (getRotationTowardsCompassTarget).
    const float angle = static_cast<float>(std::atan2((*target)[1] - world.z, (*target)[0] - world.x) / (2.0 * kPi));
    const float facing = wrapUnit(world.yaw / 360.0f);
    return compassModel(wrapUnit(angle + aim_[k].at(t, 0.5f - (facing - 0.25f), 0.8f)), item);
}

namespace {

// ---------------------------------------------------------------------------------------------------------------
// Pictures

Image blankImage(int size) {
    Image image;
    image.width = size;
    image.height = size;
    image.rgba.assign(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4, 0);
    return image;
}

Image resizeNearest(const Image& image, int size) {
    if (image.width == size && image.height == size) return image;
    Image out = blankImage(size);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int sx = std::min(image.width - 1, x * image.width / size);
            const int sy = std::min(image.height - 1, y * image.height / size);
            std::copy_n(&image.rgba[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(sx)) * 4], 4,
                        &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4]);
        }
    }
    return out;
}

// The top square of a picture that may be a strip of animation frames.
Image firstFrame(const Image& image) {
    if (image.width == image.height || image.width <= 0 || image.height < image.width) return image;
    Image frame;
    frame.width = image.width;
    frame.height = image.width;
    frame.rgba.assign(image.rgba.begin(), image.rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.width) * 4));
    return frame;
}

// `top` drawn over `bottom` (straight alpha).
void drawOver(Image& bottom, const Image& top) {
    for (std::size_t i = 0; i + 3 < bottom.rgba.size() && i + 3 < top.rgba.size(); i += 4) {
        const double sa = top.rgba[i + 3] / 255.0;
        if (sa <= 0.0) continue;
        const double da = bottom.rgba[i + 3] / 255.0;
        const double oa = sa + da * (1.0 - sa);
        for (int c = 0; c < 3; ++c) {
            const double v = (top.rgba[i + static_cast<std::size_t>(c)] * sa + bottom.rgba[i + static_cast<std::size_t>(c)] * da * (1.0 - sa)) / oa;
            bottom.rgba[i + static_cast<std::size_t>(c)] = static_cast<unsigned char>(std::clamp(v + 0.5, 0.0, 255.0));
        }
        bottom.rgba[i + 3] = static_cast<unsigned char>(std::clamp(oa * 255.0 + 0.5, 0.0, 255.0));
    }
}

void tintImage(Image& image, std::uint32_t rgb) {
    if (rgb == 0xFFFFFF) return;
    const double r = ((rgb >> 16) & 0xFF) / 255.0, g = ((rgb >> 8) & 0xFF) / 255.0, b = (rgb & 0xFF) / 255.0;
    for (std::size_t i = 0; i + 3 < image.rgba.size(); i += 4) {
        image.rgba[i] = static_cast<unsigned char>(image.rgba[i] * r);
        image.rgba[i + 1] = static_cast<unsigned char>(image.rgba[i + 1] * g);
        image.rgba[i + 2] = static_cast<unsigned char>(image.rgba[i + 2] * b);
    }
}

void fillRect(Image& image, int x0, int y0, int x1, int y1, std::uint32_t rgb) {
    for (int y = std::max(0, y0); y < std::min(image.height, y1); ++y) {
        for (int x = std::max(0, x0); x < std::min(image.width, x1); ++x) {
            unsigned char* p = &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x)) * 4];
            p[0] = static_cast<unsigned char>(rgb >> 16);
            p[1] = static_cast<unsigned char>(rgb >> 8);
            p[2] = static_cast<unsigned char>(rgb);
            p[3] = 255;
        }
    }
}

// DyeColor.getTextureDiffuseColor.
std::uint32_t dyeColor(const std::string& name) {
    static const struct {
        const char* name;
        std::uint32_t rgb;
    } kDyes[] = {{"white", 0xF9FFFE},  {"orange", 0xF9801D},     {"magenta", 0xC74EBD}, {"light_blue", 0x3AB3DA}, {"yellow", 0xFED83D}, {"lime", 0x80C71F},
                 {"pink", 0xF38BAA},   {"gray", 0x474F52},       {"light_gray", 0x9D9D97}, {"cyan", 0x169C9C},    {"purple", 0x8932B8}, {"blue", 0x3C44AA},
                 {"brown", 0x835432},  {"green", 0x5E7C16},      {"red", 0xB02E26},     {"black", 0x1D1D21}};
    for (const auto& d : kDyes) {
        if (name == d.name) return d.rgb;
    }
    return 0xF9FFFE;
}

// A banner: a cloth hanging from a crossbar, in its dye colour (the game draws the real one with code).
Image bannerStandIn(int size, const std::string& color) {
    Image image = blankImage(size);
    const auto u = [&](double f) { return static_cast<int>(std::lround(f * size)); };
    const std::uint32_t cloth = dyeColor(color);
    fillRect(image, u(0.28), u(0.12), u(0.72), u(0.84), cloth);
    for (int y = u(0.66); y < u(0.84); ++y) {  // the notch at the bottom
        const int cut = (y - u(0.66)) * 2;
        fillRect(image, u(0.5) - cut / 2, y, u(0.5) + cut / 2, y + 1, 0);
        for (int x = u(0.5) - cut / 2; x < u(0.5) + cut / 2; ++x) {
            if (x >= 0 && x < size) image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4 + 3] = 0;
        }
    }
    fillRect(image, u(0.22), u(0.06), u(0.78), u(0.13), 0x7A5C34);  // the crossbar
    return image;
}

// The rectangle [x0,x0+w) x [y0,y0+h) of a picture, as a new w x h picture (out-of-bounds pixels are transparent).
Image cropImage(const Image& src, int x0, int y0, int w, int h) {
    Image out;
    out.width = w;
    out.height = h;
    out.rgba.assign(static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h)) * 4, 0);
    for (int y = 0; y < h; ++y) {
        const int sy = y0 + y;
        if (sy < 0 || sy >= src.height) continue;
        for (int x = 0; x < w; ++x) {
            const int sx = x0 + x;
            if (sx < 0 || sx >= src.width) continue;
            std::copy_n(&src.rgba[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(src.width) + static_cast<std::size_t>(sx)) * 4], 4,
                        &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4]);
        }
    }
    return out;
}

// A shield (drawn by code in the game): its real front face — the wooden board with its metal rim and boss — standing upright,
// its true 12:22 proportions kept, filling most of the icon. `front` is that face already cut from the shield texture; if it is
// empty (the texture could not be read) a plain wood-and-metal board is drawn instead.
Image shieldStandIn(int size, const Image& front) {
    Image image = blankImage(size);
    if (!front.empty() && front.width > 0 && front.height > 0) {
        const int h = std::max(1, static_cast<int>(std::lround(size * 0.94)));
        const int w = std::max(1, static_cast<int>(std::lround(static_cast<double>(h) * front.width / front.height)));
        const int ox = (size - w) / 2, oy = (size - h) / 2;
        for (int y = 0; y < h; ++y) {
            const int sy = std::min(front.height - 1, y * front.height / h);
            for (int x = 0; x < w; ++x) {
                const int sx = std::min(front.width - 1, x * front.width / w);
                const std::size_t si = (static_cast<std::size_t>(sy) * static_cast<std::size_t>(front.width) + static_cast<std::size_t>(sx)) * 4;
                if (front.rgba[si + 3] == 0) continue;
                const int dx = ox + x, dy = oy + y;
                if (dx < 0 || dy < 0 || dx >= size || dy >= size) continue;
                std::copy_n(&front.rgba[si], 4, &image.rgba[(static_cast<std::size_t>(dy) * static_cast<std::size_t>(size) + static_cast<std::size_t>(dx)) * 4]);
            }
        }
        return image;
    }
    const auto u = [&](double f) { return static_cast<int>(std::lround(f * size)); };
    for (int y = u(0.10); y < u(0.92); ++y) {
        const double t = static_cast<double>(y - u(0.10)) / static_cast<double>(u(0.82));
        const double half = t < 0.55 ? 0.30 : 0.30 * (1.0 - (t - 0.55) / 0.45) + 0.02;
        const int x0 = u(0.5 - half), x1 = u(0.5 + half);
        fillRect(image, x0, y, x1, y + 1, 0xA0A0A8);
        fillRect(image, x0 + 2, y, x1 - 2, y + 1, 0x8F6A3D);
    }
    fillRect(image, u(0.20), u(0.10), u(0.80), u(0.14), 0xA0A0A8);
    return image;
}

struct Vtx {
    double sx, sy, depth;  // screen position (pixels) and depth (bigger: nearer)
    double u, v;           // picture coordinates, 0..1
};

using Vec3 = std::array<double, 3>;

// Quaternionf.rotationXYZ(x, y, z): the matrix Rx * Ry * Rz, so z is turned first.
Vec3 rotateXYZ(Vec3 p, const std::array<float, 3>& degrees) {
    const double ax = degrees[0] * kPi / 180.0, ay = degrees[1] * kPi / 180.0, az = degrees[2] * kPi / 180.0;
    const double cx = std::cos(ax), sx = std::sin(ax), cy = std::cos(ay), sy = std::sin(ay), cz = std::cos(az), sz = std::sin(az);
    double x = p[0] * cz - p[1] * sz;
    double y = p[0] * sz + p[1] * cz;
    double z = p[2];
    const double x2 = x * cy + z * sy;
    const double z2 = -x * sy + z * cy;
    x = x2;
    z = z2;
    const double y3 = y * cx - z * sx;
    const double z3 = y * sx + z * cx;
    return {x, y3, z3};
}

// Draws baked quads like the GUI draws an item with a display transform, into a `size` x `size` picture. The image is made at
// twice the size and averaged down so the edges are smooth.
Image rasterize(const BlockModels& models, const std::vector<ModelQuad>& quads, const DisplayTransform& display, bool litLikeBlock,
                const std::vector<std::uint32_t>& tints, int size, const Image* textureOverride = nullptr) {
    constexpr int kSuper = 2;
    const int w = size * kSuper;
    Image out = blankImage(size);
    if (quads.empty()) return out;

    const auto project = [&](const std::array<float, 3>& p, double u, double v) {
        Vec3 c{(p[0] - 0.5) * display.scale[0], (p[1] - 0.5) * display.scale[1], (p[2] - 0.5) * display.scale[2]};
        c = rotateXYZ(c, display.rotation);
        c[0] += display.translation[0] / 16.0;
        c[1] += display.translation[1] / 16.0;
        c[2] += display.translation[2] / 16.0;
        return Vtx{w / 2.0 + c[0] * w, w / 2.0 - c[1] * w, c[2], u, v};
    };

    std::vector<float> depth(static_cast<std::size_t>(w) * static_cast<std::size_t>(w), -1e9f);
    std::vector<unsigned char> color(static_cast<std::size_t>(w) * static_cast<std::size_t>(w) * 4, 0);

    for (const ModelQuad& quad : quads) {
        Image layerCopy;
        const Image* tilePtr = textureOverride;  // an entity model brings its own picture (a 64 x 64 chest texture), not a block texture layer
        if (tilePtr == nullptr) {
            layerCopy = models.layerImage(quad.layer);
            tilePtr = &layerCopy;
        }
        const Image& tile = *tilePtr;
        if (tile.empty()) continue;
        Vtx v[4];
        for (int i = 0; i < 4; ++i) {
            v[i] = project(quad.pos[static_cast<std::size_t>(i)], quad.uv[static_cast<std::size_t>(i)][0], quad.uv[static_cast<std::size_t>(i)][1]);
        }
        // The face's normal in view space (y up, z towards the viewer) from its corners: counter-clockwise seen from outside.
        const double e1x = v[1].sx - v[0].sx, e1y = -(v[1].sy - v[0].sy), e1z = v[1].depth - v[0].depth;
        const double e2x = v[2].sx - v[0].sx, e2y = -(v[2].sy - v[0].sy), e2z = v[2].depth - v[0].depth;
        double nx = e1y * e2z - e1z * e2y, ny = e1z * e2x - e1x * e2z, nz = e1x * e2y - e1y * e2x;
        const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (length < 1e-9) continue;
        nx /= length;
        ny /= length;
        nz /= length;
        const bool front = nz > 0;
        const bool twoSided = quad.type != RenderType::Opaque;
        if (!front && !twoSided) continue;
        // The game's own GUI lighting for block models (Lighting.ITEMS_3D with light.glsl): two lamps,
        // normalize(0.2, 1, -0.7) and normalize(-0.2, 1, 0.7), placed in the model's own space, and
        //   shade = min(1, (max(0, dot(L0, n)) + max(0, dot(L1, n))) * 0.6 + 0.4).
        // A cube comes out at 1.0 on top, 0.74 on north and south, 0.50 on east and west and 0.4 underneath.
        double shade = 1.0;
        if (litLikeBlock && quad.shade) {
            const auto& q0 = quad.pos[0];
            const auto& q1 = quad.pos[1];
            const auto& q2 = quad.pos[2];
            const double a[3] = {q1[0] - q0[0], q1[1] - q0[1], q1[2] - q0[2]};
            const double b[3] = {q2[0] - q0[0], q2[1] - q0[1], q2[2] - q0[2]};
            double m[3] = {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
            const double mlen = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
            if (mlen > 1e-9) {
                for (double& c : m) c /= mlen;
                constexpr double kL0[3] = {0.161696, 0.808479, -0.565936};
                constexpr double kL1[3] = {-0.161696, 0.808479, 0.565936};
                const double d0 = std::max(0.0, kL0[0] * m[0] + kL0[1] * m[1] + kL0[2] * m[2]);
                const double d1 = std::max(0.0, kL1[0] * m[0] + kL1[1] * m[1] + kL1[2] * m[2]);
                shade = std::min(1.0, (d0 + d1) * 0.6 + 0.4);
            }
        }
        double tr = 1.0, tg = 1.0, tb = 1.0;
        if (quad.tint >= 0 && static_cast<std::size_t>(quad.tint) < tints.size()) {
            const std::uint32_t t = tints[static_cast<std::size_t>(quad.tint)];
            tr = ((t >> 16) & 0xFF) / 255.0;
            tg = ((t >> 8) & 0xFF) / 255.0;
            tb = (t & 0xFF) / 255.0;
        }

        const auto triangle = [&](const Vtx& a, const Vtx& b, const Vtx& c) {
            const double minX = std::min({a.sx, b.sx, c.sx}), maxX = std::max({a.sx, b.sx, c.sx});
            const double minY = std::min({a.sy, b.sy, c.sy}), maxY = std::max({a.sy, b.sy, c.sy});
            const double det = (b.sx - a.sx) * (c.sy - a.sy) - (b.sy - a.sy) * (c.sx - a.sx);
            if (std::abs(det) < 1e-9) return;
            for (int py = std::max(0, static_cast<int>(std::floor(minY))); py <= std::min(w - 1, static_cast<int>(std::ceil(maxY))); ++py) {
                for (int px = std::max(0, static_cast<int>(std::floor(minX))); px <= std::min(w - 1, static_cast<int>(std::ceil(maxX))); ++px) {
                    const double x = px + 0.5, y = py + 0.5;
                    const double l1 = ((x - a.sx) * (c.sy - a.sy) - (y - a.sy) * (c.sx - a.sx)) / det;
                    const double l2 = ((b.sx - a.sx) * (y - a.sy) - (b.sy - a.sy) * (x - a.sx)) / det;
                    const double l0 = 1.0 - l1 - l2;
                    if (l0 < -1e-6 || l1 < -1e-6 || l2 < -1e-6) continue;
                    const double z = l0 * a.depth + l1 * b.depth + l2 * c.depth;
                    const std::size_t at = static_cast<std::size_t>(py) * static_cast<std::size_t>(w) + static_cast<std::size_t>(px);
                    if (z <= static_cast<double>(depth[at]) - 1e-6) continue;
                    const double u = l0 * a.u + l1 * b.u + l2 * c.u;
                    const double t = l0 * a.v + l1 * b.v + l2 * c.v;
                    const int tx = std::clamp(static_cast<int>(std::floor(u * tile.width)), 0, tile.width - 1);
                    const int ty = std::clamp(static_cast<int>(std::floor(t * tile.height)), 0, tile.height - 1);
                    const unsigned char* s = &tile.rgba[(static_cast<std::size_t>(ty) * static_cast<std::size_t>(tile.width) + static_cast<std::size_t>(tx)) * 4];
                    if (s[3] < 26) continue;
                    depth[at] = static_cast<float>(z);
                    unsigned char* d = &color[at * 4];
                    d[0] = static_cast<unsigned char>(std::min(255.0, s[0] * shade * tr));
                    d[1] = static_cast<unsigned char>(std::min(255.0, s[1] * shade * tg));
                    d[2] = static_cast<unsigned char>(std::min(255.0, s[2] * shade * tb));
                    d[3] = s[3];
                }
            }
        };
        triangle(v[0], v[1], v[2]);
        triangle(v[0], v[2], v[3]);
    }

    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            double r = 0, g = 0, b = 0, a = 0;
            for (int sy2 = 0; sy2 < kSuper; ++sy2) {
                for (int sx2 = 0; sx2 < kSuper; ++sx2) {
                    const unsigned char* p = &color[(static_cast<std::size_t>(y * kSuper + sy2) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x * kSuper + sx2)) * 4];
                    r += p[0] * p[3];
                    g += p[1] * p[3];
                    b += p[2] * p[3];
                    a += p[3];
                }
            }
            unsigned char* d = &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4];
            if (a > 0) {
                d[0] = static_cast<unsigned char>(r / a);
                d[1] = static_cast<unsigned char>(g / a);
                d[2] = static_cast<unsigned char>(b / a);
                d[3] = static_cast<unsigned char>(a / (kSuper * kSuper));
            }
        }
    }
    return out;
}

// A unit cube whose six faces show one picture: the stand-in for models the game draws with code.
std::vector<ModelQuad> cubeQuads(std::uint16_t layer) {
    struct FaceCorners {
        int sel[4][3];
    };
    static constexpr FaceCorners kCorners[kFaceCount] = {
        /* east  */ {{{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}}},
        /* west  */ {{{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}}},
        /* up    */ {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}},
        /* down  */ {{{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}}},
        /* south */ {{{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}}},
        /* north */ {{{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}}},
    };
    static constexpr float kUv[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
    std::vector<ModelQuad> out;
    for (int face = 0; face < kFaceCount; ++face) {
        ModelQuad q;
        q.layer = layer;
        q.face = static_cast<std::uint8_t>(face);
        q.cullFace = -1;
        for (int i = 0; i < 4; ++i) {
            q.pos[static_cast<std::size_t>(i)] = {static_cast<float>(kCorners[face].sel[i][0]), static_cast<float>(kCorners[face].sel[i][1]),
                                                  static_cast<float>(kCorners[face].sel[i][2])};
            q.uv[static_cast<std::size_t>(i)] = {kUv[i][0], kUv[i][1]};
        }
        out.push_back(q);
    }
    return out;
}

// The gui transform of block models that do not say: the block default (30, 225, 0, scale 0.625).
DisplayTransform defaultGui() {
    DisplayTransform t;
    t.rotation = {30.0f, 225.0f, 0.0f};
    t.scale = {0.625f, 0.625f, 0.625f};
    t.present = true;
    return t;
}

}  // namespace

ResolvedItemModel resolveItemModel(const json& definition, const BlockModels* colors, const std::string& context) {
    ResolvedItemModel out;
    if (!definition.is_object() || !definition.contains("model")) {
        out.missing = true;
        return out;
    }
    resolveNode(definition["model"], colors, out, 0, context);
    if (out.parts.empty()) out.empty = true;
    return out;
}

// ---------------------------------------------------------------------------------------------------------------

struct ItemIcons::Rendered {
    Image image;
    std::string kind;  // "flat", "block", "stand-in", "missing"
};

ItemIcons::ItemIcons(BlockModels& models) : models_(models), usePackIcons_(!models.resources().packs().empty()) {}

ItemIcons::~ItemIcons() {
    if (bakedFile_ != nullptr) std::fclose(bakedFile_);
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        stopping_ = true;
        queue_.clear();
        onScreen_.clear();
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void ItemIcons::workerLoop() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);  // pictures can wait; a game running beside this one cannot
#elif !defined(GEKKO)
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 5);  // (on Linux a "nice" value belongs to a thread: this one only)
#endif
    int made = 0;  // (since the queue was last empty: the log's line)
    auto since = std::chrono::steady_clock::now();
    if (inBackground) runAheadOfWorkers();  // (the Wii's threads take no turns: behind a chunk being made the pictures came a third of a second later)
    for (;;) {
        Wanted wanted;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            idle_.notify_all();
            if (queue_.empty() && onScreen_.empty()) {
                if (made >= 16) falcon::log::line("icons: %d pictures in %.0f ms\n", made, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count());
                made = 0;
            }
            // (inBackground: not far ahead of the atlas, which takes a few at a time)
            wake_.wait(lock, [this] { return stopping_ || ((!queue_.empty() || !onScreen_.empty()) && (!inBackground || ready_.size() < 32)); });
            if (stopping_) return;
            std::deque<Wanted>& from = onScreen_.empty() ? queue_ : onScreen_;
            wanted = std::move(from.front());
            from.pop_front();
            // (a menu shut or a tab left since: what is on screen now does not wait for those)
            if (const auto it = queued_.find(wanted.key); inBackground && it != queued_.end() && std::chrono::steady_clock::now() - it->second.last > kForgotten) {
                queued_.erase(it);
                continue;
            }
            busy_ = true;
            if (made == 0) since = std::chrono::steady_clock::now();
        }
        std::string key = wanted.key;
        Image image;
        try {
            image = make(wanted);
            if (!wanted.stack.isEmpty() && wanted.dial.empty()) {
                if (std::string now = keyOf(wanted.stack); now != key) wanted.key = now, image = make(wanted);  // (a head's skin came meanwhile)
            }
        } catch (const std::bad_alloc&) {  // (the Wii: asked for again as long as it is on screen)
            image = Image();
        }
        const bool done = !image.empty();
        made += done;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            // ponytail: not the oldest, any: these are icons scrolled past before they were drawn (a 32-pixel one is 4 KB, and flipping
            // through the tabs left hundreds, ~6 MB the Wii ran out of). Drawn ones leave ready_ for the atlas.
            if (ready_.size() >= 96) ready_.erase(ready_.begin());
            if (done) ready_[wanted.key] = std::move(image);
            queued_.erase(key);
            busy_ = false;
        }
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}

Image ItemIcons::make(const Wanted& wanted) {
    const int size = iconPixels_.load(std::memory_order_relaxed);
    if (!wanted.dial.empty()) return dialPicture(wanted.dial, size);
    Image picture;
    if (baked(wanted.key, &picture) || wanted.stack.isEmpty()) return picture;
    return render(wanted.stack, size);
}

Image ItemIcons::dialPicture(const std::string& model, int size) {
    Image picture = blankImage(size);
    IconPart part;
    part.model = model;
    std::lock_guard<std::mutex> lock(renderMutex_);
    drawOver(picture, renderPart(part, size).image);
    return picture;
}

void ItemIcons::prefetch(const ItemStack& stack) {
    if (stack.isEmpty() || !dials.model(stack).empty()) return;  // (a compass or clock picture is made when drawn: see slot)
    const std::string key = keyOf(stack);
    if (inBackground ? cell(key).has_value() : cell_.count(key) != 0 || baked(key, nullptr)) return;  // (a baked one read when drawn is no work to do ahead)
    ask(key, stack, {}, false);
}

bool ItemIcons::ask(const std::string& key, const ItemStack& stack, const std::string& dial, bool onScreen) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    if (ready_.count(key) != 0) return true;
    const auto [it, isNew] = queued_.try_emplace(key);
    it->second.last = std::chrono::steady_clock::now();
    if (!isNew) {
        if (!onScreen || it->second.onScreen) return true;
        it->second.onScreen = true;  // (asked for ahead, now drawn: to the front; not found when it is being made just now)
        const auto at = std::find_if(queue_.begin(), queue_.end(), [&](const Wanted& w) { return w.key == key; });
        if (at == queue_.end()) return true;
        onScreen_.push_back(std::move(*at));
        queue_.erase(at);
        return true;
    }
    it->second.onScreen = onScreen;
    if (!onScreen && queue_.size() >= 96) {  // the oldest asked for: rows scrolled past since (asked for again if they come back)
        queued_.erase(queue_.front().key);
        queue_.pop_front();
    }
    (onScreen ? onScreen_ : queue_).push_back({key, stack, dial});
    if (!worker_.joinable()) {
        try {
            worker_ = std::thread([this] { workerLoop(); });
        } catch (const std::system_error&) {  // (no memory for its stack, on the Wii: it was fatal on opening the inventory; asked for again next time)
            onScreen_.clear();
            queue_.clear();
            queued_.clear();
            return false;
        }
    }
    wake_.notify_one();
    return true;
}

std::optional<Image> ItemIcons::takeReady(const std::string& key) {
    std::lock_guard<std::mutex> lock(queueMutex_);
    const auto r = ready_.find(key);
    if (r == ready_.end()) return std::nullopt;
    Image picture = std::move(r->second);
    ready_.erase(r);
    wake_.notify_one();
    if (picture.width != iconPixels_.load(std::memory_order_relaxed)) return std::nullopt;  // (made for the GUI scale before)
    return picture;
}

void ItemIcons::waitForPrefetch() {
    std::unique_lock<std::mutex> lock(queueMutex_);
    idle_.wait(lock, [this] { return queue_.empty() && onScreen_.empty() && !busy_; });
}

std::size_t ItemIcons::readyCount() {
    std::lock_guard<std::mutex> lock(queueMutex_);
    return ready_.size();
}

void ItemIcons::readBakedIndex() {
    if (bakedTried_.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(bakedMutex_);
    if (!bakedTried_.load(std::memory_order_relaxed)) {
        const char* path = std::getenv("FALCON_BAKED_ICONS");
#ifdef __wii__
        if (path == nullptr) path = "sd:/falcon/icons.bin";
#endif
        if (path != nullptr && (bakedFile_ = std::fopen(path, "rb")) != nullptr) {
            const auto u32 = [&](std::uint32_t& v) {
                unsigned char b[4];
                if (std::fread(b, 1, 4, bakedFile_) != 4) return false;
                v = static_cast<std::uint32_t>(b[0]) | static_cast<std::uint32_t>(b[1]) << 8 | static_cast<std::uint32_t>(b[2]) << 16 | static_cast<std::uint32_t>(b[3]) << 24;
                return true;
            };
            char magic[4];
            std::uint32_t size = 0, count = 0;
            bool ok = std::fread(magic, 1, 4, bakedFile_) == 4 && (std::memcmp(magic, "FIC1", 4) == 0 || std::memcmp(magic, "FIC2", 4) == 0) && u32(size) && u32(count);
            const bool packed = magic[3] == '2';
            for (std::uint32_t i = 0; ok && i < count; ++i) {
                unsigned char len[2];
                std::string k;
                std::uint32_t offset = 0;
                ok = std::fread(len, 1, 2, bakedFile_) == 2;
                if (ok) k.resize(static_cast<std::size_t>(len[0] | len[1] << 8));
                ok = ok && std::fread(k.data(), 1, k.size(), bakedFile_) == k.size() && u32(offset);
                if (ok && packed) ok = std::fread(len, 1, 2, bakedFile_) == 2;
                if (ok) bakedIndex_.emplace(std::move(k), Baked{offset, static_cast<std::uint16_t>(packed ? len[0] | len[1] << 8 : 0)});
            }
            if (ok) {
                bakedSize_ = static_cast<int>(size);
                bakedPixels_ = std::ftell(bakedFile_);
                std::fclose(bakedFile_);  // (again without a buffer, which on the Wii read a whole cluster of the card for each picture)
                if ((bakedFile_ = std::fopen(path, "rb")) != nullptr) std::setvbuf(bakedFile_, nullptr, _IONBF, 0);
                else bakedIndex_.clear();
            } else {
                bakedIndex_.clear();
            }
        }
        bakedTried_.store(true, std::memory_order_release);
    }
}

bool ItemIcons::baked(const std::string& key, Image* out) {
    if (usePackIcons_) return false;
    readBakedIndex();
    if (bakedSize_ != iconPixels_.load(std::memory_order_relaxed)) return false;
    const auto it = bakedIndex_.find(key);
    if (it == bakedIndex_.end()) return false;
    if (out == nullptr) return true;
    Image image;
    image.width = image.height = bakedSize_;
    image.rgba.resize(static_cast<std::size_t>(bakedSize_) * static_cast<std::size_t>(bakedSize_) * 4);
    std::lock_guard<std::mutex> lock(bakedMutex_);  // (not above: the main thread asks what there is while the other one reads the card)
    constexpr long kWindow = 32 * 1024;
    const Baked& b = it->second;
    const long at = bakedPixels_ + static_cast<long>(b.offset), length = b.length != 0 ? b.length : static_cast<long>(image.rgba.size());
    if (at < bakedWindowAt_ || at + length > bakedWindowAt_ + static_cast<long>(bakedWindow_.size())) {
        long from = at / kWindow * kWindow;
        if (at + length > from + kWindow) from = at / 512 * 512;
        bakedWindow_.resize(static_cast<std::size_t>(kWindow));
        bakedWindowAt_ = from;
        bakedWindow_.resize(std::fseek(bakedFile_, from, SEEK_SET) == 0 ? std::fread(bakedWindow_.data(), 1, bakedWindow_.size(), bakedFile_) : 0);
        if (at + length > from + static_cast<long>(bakedWindow_.size())) return false;
    }
    const unsigned char* const from = bakedWindow_.data() + (at - bakedWindowAt_);
    if (b.length == 0) std::copy_n(from, image.rgba.size(), image.rgba.data());
    else if (stbi_zlib_decode_buffer(reinterpret_cast<char*>(image.rgba.data()), static_cast<int>(image.rgba.size()), reinterpret_cast<const char*>(from), b.length) != static_cast<int>(image.rgba.size())) return false;
    *out = std::move(image);
    return true;
}

const ResolvedItemModel& ItemIcons::resolved(const std::string& itemModel, const std::string& context) {
    std::lock_guard<std::mutex> lock(renderMutex_);
    return resolvedLocked(itemModel, context);
}

// (Callers hold renderMutex_.)
const ResolvedItemModel& ItemIcons::resolvedLocked(const std::string& itemModel, const std::string& context) {
    const std::string cacheKey = context == "gui" ? itemModel : itemModel + "|" + context;
    const auto found = resolved_.find(cacheKey);
    if (found != resolved_.end()) return found->second;
    ResolvedItemModel result;
    const auto text = models_.resources().readText(ResourceLocation("minecraft", "items/" + itemModel + ".json"));
    if (!text) {
        result.missing = true;
    } else {
        const json doc = json::parse(*text, nullptr, false, true);
        if (doc.is_discarded()) {
            result.missing = true;
        } else {
            result = resolveItemModel(doc, &models_, context);
        }
    }
    return resolved_.emplace(cacheKey, std::move(result)).first->second;
}

ItemIcons::Rendered ItemIcons::renderPart(const IconPart& part, int size, int stackColor) {
    const std::vector<std::uint32_t> tints = part.tintsFor(stackColor);
    Rendered r;
    r.image = blankImage(size);
    const auto info = models_.itemModelInfo(part.model);

    const auto missingCube = [&] {
        r.kind = "missing";
        r.image = rasterize(models_, cubeQuads(models_.layerFor("missingno")), defaultGui(), true, {}, size);
    };
    if (!info) {
        missingCube();
        return r;
    }
    if (info->generated) {
        r.kind = "flat";
        for (std::size_t i = 0; i < info->layers.size(); ++i) {
            const std::string& name = info->layers[i];
            auto it = textures_.find(name);
            if (it == textures_.end()) {
                Image image;
                if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + name + ".png"))) {
                    if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = firstFrame(*decoded);
                }
                if (image.empty()) image = models_.layerImage(models_.layerFor("missingno"));  // (the game's magenta and black squares)
                it = textures_.emplace(name, std::move(image)).first;
            }
            Image layer = resizeNearest(it->second, size);
            if (i < tints.size()) tintImage(layer, tints[i]);
            drawOver(r.image, layer);
        }
        return r;
    }
    if (!part.special.empty() || info->builtinEntity || !info->quads || info->quads->empty()) {
        // The chests: the game draws the chest model itself (ChestSpecialRenderer: the closed chest, as it stands in the world with its front on
        // the south side, which the item's display transform turns to face the viewer). The model comes from entity-models.json and its
        // picture from textures/entity/chest/<name>.png.
        if (part.special == "chest") {
            if (!chestModelTried_) {
                chestModelTried_ = true;
                std::string error;
                chestModel_ = loadEntityModel(models_.resources().dataRoot(), "minecraft:chest#main", error);
                if (!chestModel_) falcon::log::line("chest icon: %s\n", error.c_str());
            }
            const std::string textureName = "entity/chest/" + (part.specialTexture.empty() ? std::string("normal") : part.specialTexture);
            auto it = textures_.find(textureName);
            if (it == textures_.end()) {
                Image image;
                if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/" + textureName + ".png"))) {
                    if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) image = firstFrame(*decoded);
                }
                it = textures_.emplace(textureName, std::move(image)).first;
            }
            if (chestModel_ && !it->second.empty()) {
                std::vector<ModelQuad> quads;
                const auto addPart = [&](const auto& self, const EntityPart& p, float ox, float oy, float oz) -> void {
                    // (The lid is shut, so the parts only need their offsets; block entity models are y-up and in 1/16 blocks.)
                    const float px = ox + p.offset[0], py = oy + p.offset[1], pz = oz + p.offset[2];
                    for (const EntityPolygon& poly : p.polygons) {
                        ModelQuad q;
                        for (std::size_t i = 0; i < 4; ++i) {
                            q.pos[i] = {(poly.vertex[i][0] + px) / 16.0f, (poly.vertex[i][1] + py) / 16.0f, (poly.vertex[i][2] + pz) / 16.0f};
                            q.uv[i] = {poly.vertex[i][3], poly.vertex[i][4]};
                        }
                        quads.push_back(q);
                    }
                    for (const EntityPart& c : p.children) self(self, c, px, py, pz);
                };
                addPart(addPart, *chestModel_, 0.0f, 0.0f, 0.0f);
                r.kind = "entity";
                r.image = rasterize(models_, quads, info->display.count("gui") != 0 ? info->display.at("gui") : defaultGui(), true, {}, size, &it->second);
                return r;
            }
        }
        // Shulker boxes, heads and decorated pots: the block as the world draws it (BlockModels' block entity quads), in the item's gui transform.
        if (part.special == "shulker_box" || part.special == "head" || part.special == "decorated_pot" || part.special == "banner") {
            std::string name = stripNamespace(part.model);
            if (name.rfind("item/", 0) == 0) name.erase(0, 5);
            if (part.special == "head") name = part.specialDetail + (part.specialDetail.ends_with("skeleton") ? "_skull" : "_head");  // (kind "wither_skeleton" -> wither_skeleton_skull)
            if (part.special == "banner") name = part.specialDetail + "_banner";  // (the colour)
            if (const auto block = models_.registry().findBlock(name)) {
                const Block state = models_.registry().defaultState(*block);
                const std::string skin = tDrawing() != nullptr ? models_.headPicture(*tDrawing()) : std::string();
                std::vector<ModelQuad> quads = skin.empty() ? models_.iconQuads(state) : models_.posedQuads(state, {.skin = skin});
                // (a banner: no upright pole, which the icon drew over the middle of the cloth; the cloth hangs from its crossbar.
                // ponytail: the pole is told from the bar by its height)
                if (part.special == "banner") {
                    std::erase_if(quads, [](const ModelQuad& q) {
                        const auto [low, high] = std::minmax({q.pos[0][1], q.pos[1][1], q.pos[2][1], q.pos[3][1]});
                        return q.tint < 0 && high - low > 0.5f;
                    });
                }
                if (!quads.empty()) {
                    r.kind = "entity";
                    std::vector<std::uint32_t> blockTints;  // (a banner's flag: the dye)
                    if (models_.render(state).tintSource == static_cast<std::uint8_t>(TintSource::Constant)) blockTints.push_back(models_.render(state).tintConstant);
                    if (part.special == "banner" && tDrawing() != nullptr && !blockTints.empty()) {  // its patterns, each in its dye (BannerRenderer.renderPatterns)
                        for (const auto& [pattern, color] : bannerPatterns(*tDrawing())) {
                            for (ExtraQuad& e : models_.bannerPatternQuads(state, {{pattern, 0xFFFFFF}})) {
                                e.quad.tint = static_cast<std::int8_t>(blockTints.size());
                                quads.push_back(e.quad);
                            }
                            blockTints.push_back(dyeDiffuseColor(color));
                        }
                    }
                    r.image = rasterize(models_, quads, info->display.count("gui") != 0 ? info->display.at("gui") : defaultGui(), true, blockTints, size);
                    return r;
                }
            }
        }
        // A model the game draws with code (or one without any geometry): a stand-in picture.
        r.kind = "stand-in";
        if (part.special == "banner") {
            r.image = bannerStandIn(size, part.specialDetail);
            return r;
        }
        if (part.special == "shield") {
            Image front;  // the shield's front face: pixels [1,13) x [1,23) of the 64x64 shield texture (iron rim + wood grain)
            if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/entity/shield/shield_base_nopattern.png"))) {
                if (auto decoded = decodePng(*bytes); decoded && !decoded->empty()) front = cropImage(*decoded, 1, 1, 12, 22);
            }
            r.image = shieldStandIn(size, front);
            return r;
        }
        std::uint16_t layer = info->particle.empty() ? std::uint16_t{0} : models_.layerFor(info->particle);
        if (layer == 0) {  // nothing to take a picture from
            missingCube();
            return r;
        }
        r.image = rasterize(models_, cubeQuads(layer), defaultGui(), true, tints, size);
        return r;
    }
    r.kind = "block";
    const DisplayTransform gui = info->display.count("gui") != 0 ? info->display.at("gui") : DisplayTransform{};
    r.image = rasterize(models_, *info->quads, gui, info->guiLight != "front", tints, size);
    return r;
}

// What a picture is kept under: the item model, and the colour of the stack when it has one of its own (so dyed leather of two colours are two pictures).
std::string ItemIcons::iconKey(const ItemStack& stack) {
    const std::string& model = stack.type().itemModel;
    const int tint = stackTint(stack);
    std::string key = tint >= 0 ? model + "#" + std::to_string(tint) : model;
    if (stack.components.find("banner_patterns") != std::string::npos) {  // (a banner of other patterns is another picture)
        for (const auto& [pattern, color] : bannerPatterns(stack)) key += "|" + pattern + "/" + color;
    }
    if (const std::size_t at = stack.components.find("base_color"); at != std::string::npos) key += "|" + stack.components.substr(at, 24);  // (a shield's)
    if (stack.charged) key += stack.components.find("firework_rocket") != std::string::npos ? "|rocket" : "|arrow";  // (items/crossbow.json: charge_type)
    if (const std::string trim = armorTrim(stack); !trim.empty()) key += "|" + trim.substr(trim.find('/') + 1);  // (the icon shows the material alone)
    return key;
}

std::string ItemIcons::keyOf(const ItemStack& stack) const {
    const std::string skin = models_.headPicture(stack);
    return skin.empty() ? iconKey(stack) : iconKey(stack) + "|" + skin;
}

Image ItemIcons::render(const ItemStack& stack, int size) {
    if (stack.isEmpty()) return blankImage(size);
    if (stack.charged && stack.type().name == "crossbow") {  // items/crossbow.json: the charge_type cases
        Image out = blankImage(size);
        std::lock_guard<std::mutex> lock(renderMutex_);
        IconPart part;
        part.model = stack.components.find("firework_rocket") != std::string::npos ? "item/crossbow_firework" : "item/crossbow_arrow";
        drawOver(out, renderPart(part, size).image);
        return out;
    }
    tDrawing() = &stack;
    Image out = renderModel(stack.type().itemModel, size, stackTint(stack));
    tDrawing() = nullptr;
    // A trimmed piece of armour has its trim over the icon (items/<armour>.json selects on trim_material: one more layer, trims/items/<slot>_trim).
    if (const std::string trim = armorTrim(stack); !trim.empty()) {
        const std::string& item = stack.type().name;
        const std::size_t cut = item.rfind('_');
        std::string armour = item.substr(0, cut);
        if (armour == "golden") armour = "gold";
        if (cut != std::string::npos) {
            const auto layer = entity_draw::trimRecolored(models_.resources(), "trims/items/" + item.substr(cut + 1) + "_trim", trim.substr(trim.find('/') + 1), armour);
            if (layer) drawOver(out, resizeNearest(*layer, size));
        }
    }
    return out;
}

Image ItemIcons::renderModel(const std::string& itemModel, int size, int stackColor) {
    Image out = blankImage(size);
    std::lock_guard<std::mutex> lock(renderMutex_);
    const ResolvedItemModel& model = resolvedLocked(itemModel);
    if (model.missing) {
        IconPart part;
        part.model = "builtin/missing";
        return renderPart(part, size).image;
    }
    for (const IconPart& part : model.parts) drawOver(out, renderPart(part, size, stackColor).image);
    return out;
}

std::string ItemIcons::kindOf(const ItemStack& stack) {
    if (stack.isEmpty()) return "empty";
    return kindOfModel(stack.type().itemModel);
}

std::string ItemIcons::kindOfModel(const std::string& itemModel) {
    std::lock_guard<std::mutex> lock(renderMutex_);
    const ResolvedItemModel& model = resolvedLocked(itemModel);
    if (model.missing) return "missing";
    if (model.parts.empty()) return "empty";
    std::string kind;
    for (const IconPart& part : model.parts) {
        const std::string k = renderPart(part, 8).kind;
        if (kind.empty() || k == "missing" || (k == "stand-in" && kind != "missing")) kind = k;
    }
    return kind;
}

void ItemIcons::setScale(int guiScale) {
    const int s = std::clamp(16 * guiScale, 16, kMaxSize);
    if (s == iconPixels_.load(std::memory_order_relaxed)) return;
    iconPixels_.store(s, std::memory_order_relaxed);
    // The icons were made at the old size; drop them so they are re-made at the new one (crisp at 1:1 again).
    cell_.clear();
    next_ = 0;
    std::lock_guard<std::mutex> lock(queueMutex_);
    ready_.clear();
    queued_.clear();
    queue_.clear();
    onScreen_.clear();
}

void ItemIcons::reload() {
    {
        const std::lock_guard<std::mutex> lock(renderMutex_);
        resolved_.clear();
        textures_.clear();
    }
    usePackIcons_ = !models_.resources().packs().empty();
    cell_.clear();
    next_ = 0;
    const std::lock_guard<std::mutex> lock(queueMutex_);
    ready_.clear();
    queued_.clear();
    queue_.clear();
    onScreen_.clear();
}

void ItemIcons::makeAtlas() {
    if (atlas_.id() != 0) return;
    atlas_ = Texture2D::empty(kMaxSize * kColumns, kMaxSize * kRows, FilterMode::Nearest);
    readBakedIndex();  // (~36 KB of the card: while the world opens, not at its first frame)
}

int ItemIcons::putInAtlas(const std::string& key, const Image& picture) {
    int index = next_;
    if (next_ < kColumns * kRows) {
        ++next_;
    } else {  // the cell drawn longest ago (not the one filled first: the hotbar's would go blank while its picture is read again)
        index = static_cast<int>(std::min_element(used_.begin(), used_.end()) - used_.begin());
        std::erase_if(cell_, [&](const auto& e) { return e.second == index; });
    }
    atlas_.upload((index % kColumns) * kMaxSize, (index / kColumns) * kMaxSize, picture);
    cell_.emplace(key, index);
    used_[static_cast<std::size_t>(index)] = ++uses_;
    return index;
}

ItemIcons::Slot ItemIcons::slotAt(int index) { return {static_cast<float>((index % kColumns) * kMaxSize), static_cast<float>((index / kColumns) * kMaxSize)}; }

std::optional<ItemIcons::Slot> ItemIcons::cell(const std::string& key) {
    const auto it = cell_.find(key);
    if (it == cell_.end()) return std::nullopt;
    used_[static_cast<std::size_t>(it->second)] = ++uses_;
    return slotAt(it->second);
}

// The pictures made since go into the atlas together, twenty times a second at most: on the Wii the first draw after a change waits for the GPU
// and copies all 512 KB of it (Texture::block in gx_gl.cpp), whether one picture came or ten.
void ItemIcons::putReadyInAtlas() {
    const auto now = std::chrono::steady_clock::now();
    if (now - lastPut_ < kPutEvery) return;
    std::unordered_map<std::string, Image> ready;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        for (int n = 0; n < 16 && !ready_.empty(); ++n) ready.insert(ready_.extract(ready_.begin()));  // (0.3 ms each in Dolphin)
    }
    if (ready.empty()) return;
    wake_.notify_one();
    lastPut_ = now;
    for (const auto& [key, picture] : ready) {
        if (picture.width == iconPixels_.load(std::memory_order_relaxed) && cell_.count(key) == 0) putInAtlas(key, picture);
    }
}

std::optional<ItemIcons::Slot> ItemIcons::pictureSlot(const std::string& key) {
    makeAtlas();
    if (inBackground) putReadyInAtlas();
    if (const auto at = cell(key)) return at;
    if (inBackground && ask(key, ItemStack())) return std::nullopt;
    Image picture;
    if (!baked(key, &picture)) return std::nullopt;
    return slotAt(putInAtlas(key, picture));
}

std::optional<ItemIcons::Slot> ItemIcons::slot(const ItemStack& stack, int seed) {
    makeAtlas();
    if (inBackground) putReadyInAtlas();
    const std::string dial = dials.model(stack, nullptr, seed);  // (a compass or clock: one picture of its 32 or 64, each kept in a cell of its own)
    const std::string key = dial.empty() ? keyOf(stack) : keyOf(stack) + "#" + dial;
    const auto at = cell(key);
    if (at) {
        if (inBackground && !dial.empty()) lastDial_[stack.type().name] = key;
        return at;
    }
    if (inBackground && ask(key, stack, dial)) {
        // (a needle that turns shows where it was until its next picture is there)
        const auto last = dial.empty() ? lastDial_.end() : lastDial_.find(stack.type().name);
        return last == lastDial_.end() ? std::nullopt : cell(last->second);
    }
    std::optional<Image> picture = takeReady(key);  // (made in the background already)
    if (!picture) picture = make({key, stack, dial});
    return slotAt(putInAtlas(key, *picture));
}

}  // namespace falcon
