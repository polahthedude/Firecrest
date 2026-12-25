#include "falcon/render/block_entity_quads.hpp"
#include "falcon/render/hand_renderer.hpp"

#include "falcon/render/world_renderer.hpp"
#include "falcon/world/brewing.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/maps.hpp"

#include "entity_draw.hpp"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <cmath>

namespace falcon {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

// A 4x4 matrix (column-major like Matrix4f) in doubles, for the chain of translations and rotations of the first-person hand.
struct M4 {
    std::array<double, 16> m{};
    static M4 id() {
        M4 r;
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0;
        return r;
    }
    M4 operator*(const M4& b) const {
        M4 r;
        for (int c = 0; c < 4; ++c) {
            for (int row = 0; row < 4; ++row) {
                double s = 0.0;
                for (int k = 0; k < 4; ++k) s += m[static_cast<std::size_t>(k * 4 + row)] * b.m[static_cast<std::size_t>(c * 4 + k)];
                r.m[static_cast<std::size_t>(c * 4 + row)] = s;
            }
        }
        return r;
    }
    [[nodiscard]] std::array<double, 3> point(double x, double y, double z) const {
        return {m[0] * x + m[4] * y + m[8] * z + m[12], m[1] * x + m[5] * y + m[9] * z + m[13], m[2] * x + m[6] * y + m[10] * z + m[14]};
    }
    [[nodiscard]] std::array<double, 3> direction(double x, double y, double z) const {
        return {m[0] * x + m[4] * y + m[8] * z, m[1] * x + m[5] * y + m[9] * z, m[2] * x + m[6] * y + m[10] * z};
    }
    [[nodiscard]] Matrix4f toFloat() const {
        Matrix4f r;
        for (std::size_t i = 0; i < 16; ++i) r.m[i] = static_cast<float>(m[i]);
        return r;
    }
};
M4 translate(double x, double y, double z) {
    M4 r = M4::id();
    r.m[12] = x;
    r.m[13] = y;
    r.m[14] = z;
    return r;
}
M4 scaleBy(double x, double y, double z) {
    M4 r = M4::id();
    r.m[0] = x;
    r.m[5] = y;
    r.m[10] = z;
    return r;
}
M4 rotX(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[5] = c;
    r.m[6] = s;
    r.m[9] = -s;
    r.m[10] = c;
    return r;
}
M4 rotY(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[0] = c;
    r.m[2] = -s;
    r.m[8] = s;
    r.m[10] = c;
    return r;
}
M4 rotZ(double deg) {
    const double c = std::cos(deg * kDeg), s = std::sin(deg * kDeg);
    M4 r = M4::id();
    r.m[0] = c;
    r.m[1] = s;
    r.m[4] = -s;
    r.m[5] = c;
    return r;
}

// ItemTransform.apply: the model's own placement for a display context (translation in 1/16, rotation X then Y then Z as a
// quaternion rotationXYZ = Rx * Ry * Rz, scale). For the left hand the y and z rotations and the x shift are mirrored.
M4 applyTransform(const DisplayTransform& t, bool leftHand) {
    double rx = t.rotation[0], ry = t.rotation[1], rz = t.rotation[2];
    if (leftHand) {
        ry = -ry;
        rz = -rz;
    }
    const double tx = (leftHand ? -t.translation[0] : t.translation[0]) / 16.0;
    return translate(tx, t.translation[1] / 16.0, t.translation[2] / 16.0) * rotX(rx) * rotY(ry) * rotZ(rz) *
           scaleBy(t.scale[0], t.scale[1], t.scale[2]);
}

// The game's own light map (assets/shaders/core/lightmap.fsh) for a sky and a block light level; the same formula the
// world shader uses, see lightColor() there.
struct EntitySkyLight {
    float factor = 1.0f;
    std::array<float, 3> color{1.0f, 1.0f, 1.0f};
    std::array<float, 3> ambient{0.0f, 0.0f, 0.0f};
    float darkness = 0.0f, darknessBlend = 0.0f, boss = 0.0f;
};
EntitySkyLight g_entitySky;

std::array<float, 3> lightMapColor(int sky, int block, float gamma) {
    const auto curve = [](float l) { return l / (4.0f - 3.0f * l); };
    const float skyLevel = static_cast<float>(sky) / 15.0f;
    const float blockLevel = static_cast<float>(block) / 15.0f;
    const float skyBrightness = curve(skyLevel) * g_entitySky.factor;
    const float blockBrightness = curve(blockLevel) * 1.4f;
    const float parabolic = (2.0f * blockLevel - 1.0f) * (2.0f * blockLevel - 1.0f);
    constexpr std::array<float, 3> kTint = {1.0f, 0.84705883f, 0.54901963f};  // #FFD88C
    std::array<float, 3> c{};
    for (int i = 0; i < 3; ++i) {
        const float tint = kTint[static_cast<std::size_t>(i)] + (1.0f - kTint[static_cast<std::size_t>(i)]) * (0.9f * parabolic);
        const float lit = g_entitySky.ambient[static_cast<std::size_t>(i)] + g_entitySky.color[static_cast<std::size_t>(i)] * skyBrightness + tint * blockBrightness;
        c[static_cast<std::size_t>(i)] = std::clamp(lit * (1.0f - (i == 0 ? 0.3f : 0.4f) * g_entitySky.boss) - g_entitySky.darkness, 0.0f, 1.0f);
    }
    gamma = std::max(0.0f, gamma - g_entitySky.darknessBlend);
    const float m = std::max({c[0], c[1], c[2]});
    if (m > 0.0f) {
        const float inverted = 1.0f - m;
        const float scaled = (1.0f - inverted * inverted * inverted * inverted) / m;
        for (float& v : c) v += (v * scaled - v) * gamma;
    }
    return c;
}

constexpr char kArmVertex[] = R"(// vk: arm.vert
#version 330 core
layout(location = 0) in vec3 aPos;   // camera space
layout(location = 1) in vec2 aUv;    // 0..1 on the 64x64 skin
layout(location = 2) in float aShade;
uniform mat4 uProj;
out vec2 vUv;
out float vShade;
void main() {
    gl_Position = uProj * vec4(aPos, 1.0);
    vUv = aUv;
    vShade = aShade;
}
)";

constexpr char kArmFragment[] = R"(// vk: arm.frag
#version 330 core
in vec2 vUv;
in float vShade;
uniform sampler2D uSkin;
uniform vec3 uLight;
out vec4 frag;
void main() {
    vec4 c = texture(uSkin, vUv);
    if (c.a < 0.1) discard;
    frag = vec4(c.rgb * vShade * uLight, 1.0);
}
)";

struct ArmVertex {
    float x, y, z, u, v, shade;
};

// One face of a cuboid of the player model: its four corners (top-left, top-right, bottom-left, bottom-right as seen from
// outside with the model's "up"), its skin rectangle, and the direction it faces.
struct BoxFace {
    std::array<double, 3> tl, tr, bl, br;
    double u0, v0, u1, v1;  // skin pixels
    std::array<double, 3> normal;
};

// The six faces of ModelPart.Cube: `texOffs` (u, v), the box at (x, y, z) of size (w, h, d), inflated. Model space has y pointing
// down, the front of the model is -z.
std::vector<BoxFace> boxFaces(double u, double v, double x, double y, double z, double w, double h, double d, double inflate) {
    const double x0 = x - inflate, x1 = x + w + inflate, y0 = y - inflate, y1 = y + h + inflate, z0 = z - inflate, z1 = z + d + inflate;
    std::vector<BoxFace> f;
    // -z, the front: u grows with +x.
    f.push_back({{x0, y0, z0}, {x1, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, u + d, v + d, u + d + w, v + d + h, {0, 0, -1}});
    // +z, the back: u grows with -x.
    f.push_back({{x1, y0, z1}, {x0, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, u + d + w + d, v + d, u + d + w + d + w, v + d + h, {0, 0, 1}});
    // -x: u grows toward the front (-z).
    f.push_back({{x0, y0, z1}, {x0, y0, z0}, {x0, y1, z1}, {x0, y1, z0}, u, v + d, u + d, v + d + h, {-1, 0, 0}});
    // +x: u grows toward the back (+z).
    f.push_back({{x1, y0, z0}, {x1, y0, z1}, {x1, y1, z0}, {x1, y1, z1}, u + d + w, v + d, u + d + w + d, v + d + h, {1, 0, 0}});
    // y min (the shoulder end): v grows toward the front (-z), u with +x.
    f.push_back({{x0, y0, z1}, {x1, y0, z1}, {x0, y0, z0}, {x1, y0, z0}, u + d, v, u + d + w, v + d, {0, -1, 0}});
    // y max (the hand end): v grows toward the back (+z).
    f.push_back({{x0, y1, z0}, {x1, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, u + d + w, v, u + d + w + w, v + d, {0, 1, 0}});
    return f;
}

}  // namespace

HandRenderer::HandRenderer(const ResourceManager& resources, BlockModels& models, ItemIcons& icons)
    : models_(models), icons_(icons), armShader_("hand", kArmVertex, kArmFragment) {
    uProj_ = armShader_.uniform("uProj");
    uLight_ = armShader_.uniform("uLight");
    uSkin_ = armShader_.uniform("uSkin");
    // The skin: the default Steve (wide arms). The assets hold the other default skins as well.
    Image skin;
    if (const auto bytes = resources.readBytes(ResourceLocation("minecraft", "textures/entity/player/wide/steve.png"))) {
        if (auto image = decodePng(*bytes); image && image->width == 64 && image->height >= 32) skin = std::move(*image);
    }
    if (skin.empty()) {  // no skin file: a plain skin-coloured arm
        skin.width = 64;
        skin.height = 64;
        skin.rgba.assign(64 * 64 * 4, 0);
        for (std::size_t i = 0; i < skin.rgba.size(); i += 4) {
            skin.rgba[i] = 0xC6;
            skin.rgba[i + 1] = 0x92;
            skin.rgba[i + 2] = 0x6E;
            skin.rgba[i + 3] = 255;
        }
    }
    skin_ = Texture2D(skin, FilterMode::Nearest);
    gl::GenVertexArrays(1, &armVao_);
    gl::GenBuffers(1, &armVbo_);
    gl::BindVertexArray(armVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, armVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(ArmVertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(ArmVertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(ArmVertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
}

HandRenderer::~HandRenderer() {
    if (armVao_ != 0) gl::DeleteVertexArrays(1, &armVao_);
    if (armVbo_ != 0) gl::DeleteBuffers(1, &armVbo_);
}

// ---------------------------------------------------------------------------------------------------------------
// Animation

void HandRenderer::swing(bool offhand) {
    if (!swinging_ || swingTime_ >= 3 || swingTime_ < 0) {  // (a swing past its middle starts over)
        swingTime_ = -1;
        swinging_ = true;
        swingOff_ = offhand;
    }
}

void HandRenderer::tick(const ItemStack& held, const ItemStack& offhand, float yaw, float pitch) {
    held_ = held;
    if (!started_) {
        started_ = true;
        xBob_ = xBobO_ = pitch;
        yBob_ = yBobO_ = yaw;
    }
    // The swing: six ticks.
    constexpr int kSwingTicks = 6;
    oAttackAnim_ = attackAnim_;
    if (swinging_) {
        ++swingTime_;
        if (swingTime_ >= kSwingTicks) {
            swingTime_ = 0;
            swinging_ = false;
        }
    } else {
        swingTime_ = 0;
    }
    attackAnim_ = static_cast<float>(swingTime_) / static_cast<float>(kSwingTicks);
    // The arm follows the view slowly, so it sways when the player turns.
    xBobO_ = xBob_;
    yBobO_ = yBob_;
    xBob_ += (pitch - xBob_) * 0.5f;
    yBob_ += (yaw - yBob_) * 0.5f;
    ++attackTicker_;
    // The equip animation: the hand rises to the height the attack cooldown allows, or sinks when the item changed.
    oMainHandHeight_ = mainHandHeight_;
    const bool same = (shown_.isEmpty() && held.isEmpty()) || (!shown_.isEmpty() && !held.isEmpty() && shown_.item == held.item);
    const float speed = held.isEmpty() ? 4.0f : std::max(0.1f, held.type().attackSpeed());
    const float strength = std::clamp((static_cast<float>(attackTicker_) + 0.5f) / (20.0f / speed), 0.0f, 1.0f);
    const float target = same ? strength * strength * strength : 0.0f;
    mainHandHeight_ += std::clamp(target - mainHandHeight_, -0.4f, 0.4f);
    if (same || mainHandHeight_ < 0.1f) shown_ = held;  // (the same item changed, say enchanted: shown at once, as shouldInstantlyReplaceVisibleItem)
    // The off hand: no attack cooldown, it rises all the way.
    oOffHandHeight_ = offHandHeight_;
    const bool offSame = (offShown_.isEmpty() && offhand.isEmpty()) || (!offShown_.isEmpty() && !offhand.isEmpty() && offShown_.item == offhand.item);
    offHandHeight_ += std::clamp((offSame ? 1.0f : 0.0f) - offHandHeight_, -0.4f, 0.4f);
    if (offSame || offHandHeight_ < 0.1f) offShown_ = offhand;
}

float HandRenderer::swingProgress(double partialTick) const {
    float f = attackAnim_ - oAttackAnim_;
    if (f < 0.0f) f += 1.0f;
    return oAttackAnim_ + f * static_cast<float>(partialTick);
}

float HandRenderer::equipProgress(double partialTick) const {
    return 1.0f - (oMainHandHeight_ + (mainHandHeight_ - oMainHandHeight_) * static_cast<float>(partialTick));
}

// ---------------------------------------------------------------------------------------------------------------
// Held items

HandRenderer::HeldModel HandRenderer::buildHeldModel(const ItemStack& stack, const std::string& variant) {
    HeldModel model;
    // Resolve the item for the hand, not the menu: a spear then gives its 3D in-hand model (with its own texture and transform)
    // instead of its flat icon. The in-hand model is the same for either hand; only its display transform differs (read below).
    const ResolvedItemModel& resolved = icons_.resolved(stack.type().itemModel, "firstperson_righthand");
    if (resolved.empty || resolved.parts.empty()) return model;
    const auto push = [&](std::vector<MeshVertex>& out, const std::array<std::array<float, 3>, 4>& pos, const std::array<std::array<float, 2>, 4>& uv,
                          int layer, std::uint32_t rgb, float shade) {
        for (int i = 0; i < 4; ++i) {
            MeshVertex v{};
            v.x = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][0] * kMeshScale));
            v.y = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][1] * kMeshScale));
            v.z = static_cast<std::int16_t>(std::lround(pos[static_cast<std::size_t>(i)][2] * kMeshScale));
            v.layer = static_cast<std::int16_t>(layer);
            v.u = static_cast<std::int16_t>(std::lround(uv[static_cast<std::size_t>(i)][0] * kMeshScale));
            v.v = static_cast<std::int16_t>(std::lround(uv[static_cast<std::size_t>(i)][1] * kMeshScale));
            v.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
            v.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
            v.b = static_cast<std::uint8_t>(rgb & 0xFF);
            v.shade = static_cast<std::uint8_t>(std::lround(std::clamp(shade, 0.0f, 1.0f) * 255.0f));
            out.push_back(v);
        }
    };
    bool first = true;
    for (IconPart part : resolved.parts) {
        if (!variant.empty() && part.special.empty()) part.model = variant;
        const auto info = models_.itemModelInfo(part.model);
        if (!info) continue;
        // A model the game draws with code (a special renderer): the shield and the trident from their entity models (ShieldSpecialRenderer /
        // TridentSpecialRenderer: y and z turned over), a chest as it stands; shulker boxes, heads, pots and banners as their blocks. The base
        // model gives the display transforms. A shield with a base colour or patterns (from a banner) is shield_base with the banner's layers
        // over it (BannerRenderer.renderPatterns with the shield's pattern pictures).
        std::vector<ModelQuad> special;
        std::vector<std::uint32_t> specialRgb;  // (a banner's: its flag in its dye, then its patterns' layers in theirs)
        if (!part.special.empty()) {
            const std::array<double, 12> flip{1, 0, 0, 0, 0, -1, 0, 0, 0, 0, -1, 0}, same{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            QuadList quads;
            std::string shieldBase = componentValue(stack.components, "base_color");
            const auto shieldPatterns = bannerPatterns(stack);
            if (!shieldBase.empty() && shieldBase.front() == '"') shieldBase = shieldBase.substr(1, shieldBase.size() - 2);
            if (shieldBase.starts_with("minecraft:")) shieldBase.erase(0, 10);
            const bool decorated = part.special == "shield" && (!shieldBase.empty() || !shieldPatterns.empty());
            if (part.special == "shield") quads = models_.entityQuads("minecraft:shield#main", decorated ? "entity/shield/shield_base" : "entity/shield/shield_base_nopattern", flip);
            if (decorated && quads) {  // (the plate's layers: the base in its colour, then each pattern; the pictures are clear off the plate)
                special = *quads;
                specialRgb.assign(special.size(), 0xFFFFFFu);
                std::vector<std::pair<std::string, std::uint32_t>> layers = {{"base", dyeDiffuseColor(shieldBase.empty() ? "white" : shieldBase)}};
                for (const auto& [pattern, dye] : shieldPatterns) layers.emplace_back(pattern, dyeDiffuseColor(dye));
                for (const auto& [pattern, rgb] : layers) {
                    if (const auto layer = models_.entityQuads("minecraft:shield#main", "entity/shield/" + pattern, flip)) {
                        special.insert(special.end(), layer->begin(), layer->end());
                        specialRgb.insert(specialRgb.end(), layer->size(), rgb);
                    }
                }
                quads.reset();
            }
            else if (part.special == "trident") quads = models_.entityQuads("minecraft:trident#main", "entity/trident/trident", flip);
            else if (part.special == "chest") quads = models_.entityQuads("minecraft:chest#main", "entity/chest/" + (part.specialTexture.empty() ? std::string("normal") : part.specialTexture), same);
            if (quads) special = *quads;
            if (part.special == "shulker_box" || part.special == "head" || part.special == "decorated_pot" || part.special == "banner") {
                std::string name = part.model.substr(part.model.find(':') == std::string::npos ? 0 : part.model.find(':') + 1);
                if (name.rfind("item/", 0) == 0) name.erase(0, 5);
                if (part.special == "head") name = part.specialDetail + (part.specialDetail.ends_with("skeleton") ? "_skull" : "_head");
                if (part.special == "banner") name = part.specialDetail + "_banner";
                if (const auto block = models_.registry().findBlock(name)) {
                    const Block state = models_.registry().defaultState(*block);
                    const std::string skin = models_.headPicture(stack);
                    special = skin.empty() ? models_.iconQuads(state) : models_.posedQuads(state, {.skin = skin});
                    if (part.special == "banner") {  // BannerSpecialRenderer: the flag in the banner's own dye, then each pattern of the stack's banner_patterns
                        const std::uint32_t base = dyeDiffuseColor(part.specialDetail);
                        for (const ModelQuad& q : special) specialRgb.push_back(q.tint == 0 ? base : 0xFFFFFFu);
                        std::vector<std::pair<std::string, std::uint32_t>> layers;
                        for (const auto& [pattern, dye] : bannerPatterns(stack)) layers.emplace_back(pattern, dyeDiffuseColor(dye));
                        for (const ExtraQuad& e : models_.bannerPatternQuads(state, layers)) {
                            special.push_back(e.quad);
                            specialRgb.push_back(e.rgb);
                        }
                    }
                }
            }
            if (special.empty()) continue;
        }
        const std::vector<std::uint32_t> tints = part.tintsFor(stackTint(stack));  // (dyed leather, a potion with a colour: the stack's own)
        if (first) {
            model.firstRight = info->transform("firstperson_righthand");
            model.firstLeft = info->transform("firstperson_lefthand");
            if (!model.firstLeft.present) model.firstLeft = model.firstRight;  // the game's fallback
            model.ground = info->transform("ground");
            model.fixed = info->transform("fixed");
            model.onShelf = info->transform("on_shelf");
            model.thirdRight = info->transform("thirdperson_righthand");
            model.thirdLeft = info->transform("thirdperson_lefthand");
            model.head = info->transform("head");
            if (!model.thirdLeft.present) model.thirdLeft = model.thirdRight;
            first = false;
        }
        if (info->generated) {
            // A flat item is its picture pushed out one pixel (ItemModelGenerator): a front and a back face, and a thin face
            // at every pixel edge next to a transparent pixel.
            constexpr float z0 = 7.5f / 16.0f, z1 = 8.5f / 16.0f;
            for (std::size_t li = 0; li < info->layers.size(); ++li) {
                const int layer = models_.layerFor(info->layers[li]);
                const Image tile = models_.layerImage(static_cast<std::uint16_t>(layer));
                const std::uint32_t rgb = li < tints.size() ? tints[li] : 0xFFFFFFu;
                const int n = tile.width;
                const float step = 1.0f / static_cast<float>(n);
                push(model.vertices, {{{0, 1, z1}, {0, 0, z1}, {1, 0, z1}, {1, 1, z1}}}, {{{0, 0}, {0, 1}, {1, 1}, {1, 0}}}, layer, rgb, 0.9f);
                // (the back: the same pixel at the same place as the front, so its outline is the edges' from behind; it had the
                // picture mirrored, and a sword's back crossed its front)
                push(model.vertices, {{{1, 1, z0}, {1, 0, z0}, {0, 0, z0}, {0, 1, z0}}}, {{{1, 0}, {1, 1}, {0, 1}, {0, 0}}}, layer, rgb, 0.9f);
                const auto opaque = [&](int x, int y) { return x >= 0 && y >= 0 && x < n && y < tile.height && tile.alphaAt(x, y) > 25; };
                for (int py = 0; py < tile.height; ++py) {
                    for (int px = 0; px < n; ++px) {
                        if (!opaque(px, py)) continue;
                        const float x0 = static_cast<float>(px) * step, x1 = x0 + step;
                        const float yTop = 1.0f - static_cast<float>(py) * step, yBottom = yTop - step;
                        const float cu = (static_cast<float>(px) + 0.5f) * step, cv = (static_cast<float>(py) + 0.5f) * step;
                        const std::array<std::array<float, 2>, 4> centre = {{{cu, cv}, {cu, cv}, {cu, cv}, {cu, cv}}};
                        const auto edge = [&](const std::array<std::array<float, 3>, 4>& pos, float shade) {
                            push(model.vertices, pos, centre, layer, rgb, shade);
                            push(model.glint, pos, centre, layer, rgb, shade);
                        };
                        if (!opaque(px - 1, py)) edge({{{x0, yTop, z0}, {x0, yBottom, z0}, {x0, yBottom, z1}, {x0, yTop, z1}}}, 0.7f);
                        if (!opaque(px + 1, py)) edge({{{x1, yTop, z1}, {x1, yBottom, z1}, {x1, yBottom, z0}, {x1, yTop, z0}}}, 0.7f);
                        if (!opaque(px, py - 1)) edge({{{x0, yTop, z0}, {x0, yTop, z1}, {x1, yTop, z1}, {x1, yTop, z0}}}, 1.0f);
                        if (!opaque(px, py + 1)) edge({{{x0, yBottom, z1}, {x0, yBottom, z0}, {x1, yBottom, z0}, {x1, yBottom, z1}}}, 0.5f);
                        // The glint's front and back are this pixel's own square (the item's faces are whole squares cut out by alpha, which the
                        // glint pass cannot see).
                        const float v0 = 1.0f - yTop, v1 = 1.0f - yBottom;
                        push(model.glint, {{{x0, yTop, z1}, {x0, yBottom, z1}, {x1, yBottom, z1}, {x1, yTop, z1}}}, {{{x0, v0}, {x0, v1}, {x1, v1}, {x1, v0}}}, layer, rgb, 0.9f);
                        push(model.glint, {{{x1, yTop, z0}, {x1, yBottom, z0}, {x0, yBottom, z0}, {x0, yTop, z0}}}, {{{x1, v0}, {x1, v1}, {x0, v1}, {x0, v0}}}, layer, rgb, 0.9f);
                    }
                }
            }
        } else if (info->quads || !special.empty()) {
            const std::vector<ModelQuad>& drawn = special.empty() ? *info->quads : special;
            for (std::size_t qi = 0; qi < drawn.size(); ++qi) {
                const ModelQuad& q = drawn[qi];
                const std::uint32_t rgb = qi < specialRgb.size() ? specialRgb[qi]
                                          : q.tint >= 0 && static_cast<std::size_t>(q.tint) < tints.size() ? tints[static_cast<std::size_t>(q.tint)] : 0xFFFFFFu;
                push(model.vertices, q.pos, q.uv, q.layer, rgb, q.shade ? faceShade(q.face) : 1.0f);
                push(model.glint, q.pos, q.uv, q.layer, rgb, 1.0f);  // ponytail: a cutout model's glint covers its see-through pixels too
            }
        }
    }
    model.empty = model.vertices.empty();
    if (!model.empty) {  // (the shelf's centring: the item's own y-extent, worked out here once and not per frame)
        const M4 onShelf = applyTransform(model.onShelf, false) * translate(-0.5, -0.5, -0.5);
        double lo = 1e9, hi = -1e9;
        for (const MeshVertex& v : model.vertices) {
            const double y = onShelf.point(v.x / static_cast<double>(kMeshScale), v.y / static_cast<double>(kMeshScale), v.z / static_cast<double>(kMeshScale))[1];
            lo = std::min(lo, y);
            hi = std::max(hi, y);
        }
        model.shelfMinY = static_cast<float>(lo);
        model.shelfMaxY = static_cast<float>(hi);
    }
    return model;
}

const HandRenderer::HeldModel& HandRenderer::modelFor(const ItemStack& stack, const std::string& wanted) {
    // A compass or clock shows the player's current picture (ponytail: also on a mob's head or in another's hand, where the game would turn
    // it with that entity; frames and dropped ones pass theirs).
    const std::string variant = wanted.empty() ? icons_.dials.model(stack) : wanted;
    const std::string key = icons_.keyOf(stack) + (variant.empty() ? "" : "#" + variant);  // (a stack with a colour of its own is a model of its own)
    // A compass or clock picture is one of up to 64, each 31 to 39 KB of mesh with its glint: a few are kept, not all (MEM2 on the Wii).
    const bool dial = variant.find("compass_") != std::string::npos || variant.find("clock_") != std::string::npos;
    auto& cache = dial ? dialModels_ : heldModels_;
    const auto now = std::chrono::steady_clock::now();
    auto it = cache.find(key);
    if (it == cache.end()) {
        if (dial && cache.size() >= 8) cache.clear();  // ponytail: all dropped at once, not the oldest; a spinning one is rebuilt each tick (a flat 16 x 16 item)
        // The others go when long out of sight: a vault turns through some thirty things, one a second (0.7 MB on the Wii in 90 s, all kept).
        while (!dial && cache.size() >= 16) {
            const auto oldest = std::min_element(cache.begin(), cache.end(), [](const auto& a, const auto& b) { return a.second.used < b.second.used; });
            if (now - oldest->second.used < std::chrono::seconds(5)) break;  // (all in sight)
            cache.erase(oldest);
        }
        it = cache.emplace(key, buildHeldModel(stack, variant)).first;
        it->second.id = ++modelsBuilt_;
    }
    it->second.used = now;
    return it->second;
}

// ---------------------------------------------------------------------------------------------------------------
// Drawing

void HandRenderer::drawArm(const HandFrame& frame, float side, float swing, float equip, float swayX, float swayY, const std::array<double, 16>* pre) {
    const double f = side;
    const double g = std::sqrt(static_cast<double>(swing));
    const double h = -0.3 * std::sin(g * kPi);
    const double i = 0.4 * std::sin(g * kPi * 2.0);
    const double j = -0.4 * std::sin(static_cast<double>(swing) * kPi);
    const double k = std::sin(static_cast<double>(swing) * static_cast<double>(swing) * kPi);
    const double l = std::sin(g * kPi);
    M4 before = M4::id();
    if (pre != nullptr) before.m = *pre;
    const M4 pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * before * translate(f * (h + 0.64000005), i - 0.6 + static_cast<double>(equip) * -0.6, j - 0.71999997) *
                    rotY(f * 45.0) * rotY(f * l * 70.0) * rotZ(f * k * -20.0) * translate(f * -1.0, 3.6, 3.5) * rotZ(f * 120.0) * rotX(200.0) *
                    rotY(f * -135.0) * translate(f * 5.6, 0.0, 0.0);
    drawHand(frame, side > 0.0f, pose.m);
}

void HandRenderer::drawHand(const HandFrame& frame, bool right, const std::array<double, 16>& placed) {
    M4 pose;
    pose.m = placed;
    // The arm and its sleeve, from the player model: pivot (+-5, 2, 0), arm 4 (3 slim) wide, 12 tall, 4 deep.
    const double w = slim_ ? 3.0 : 4.0;
    const double pivotY = 2.0;
    const double px = right ? -5.0 : 5.0;
    const double bx = right ? (slim_ ? -2.0 : -3.0) : -1.0;
    std::vector<BoxFace> faces = boxFaces(right ? 40 : 32, right ? 16 : 48, bx, -2.0, -2.0, w, 12.0, 4.0, 0.0);
    if (right == frame.rightHanded ? frame.sleeve : frame.offSleeve) {
        const auto sleeve = boxFaces(right ? 40 : 48, right ? 32 : 48, bx, -2.0, -2.0, w, 12.0, 4.0, 0.25);
        faces.insert(faces.end(), sleeve.begin(), sleeve.end());
    }
    const M4 model = pose * translate(px / 16.0, pivotY / 16.0, 0.0);
    const std::array<double, 3> l0 = {0.2, 1.0, -0.7}, l1 = {-0.2, 1.0, 0.7};
    const auto norm = [](std::array<double, 3> v) {
        const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        return std::array<double, 3>{v[0] / len, v[1] / len, v[2] / len};
    };
    const auto L0 = norm(l0), L1 = norm(l1);
    std::vector<ArmVertex> out;
    out.reserve(faces.size() * 6);
    for (const BoxFace& face : faces) {
        const auto place = [&](const std::array<double, 3>& p) { return model.point(p[0] / 16.0, p[1] / 16.0, p[2] / 16.0); };
        const auto a = place(face.tl), b = place(face.tr), c = place(face.bl), d = place(face.br);
        auto n = model.direction(face.normal[0], face.normal[1], face.normal[2]);
        n = norm(n);
        const double lit = std::min(1.0, 0.4 + 0.6 * (std::max(0.0, n[0] * L0[0] + n[1] * L0[1] + n[2] * L0[2]) + std::max(0.0, n[0] * L1[0] + n[1] * L1[1] + n[2] * L1[2])));
        const float shade = static_cast<float>(lit);
        const float u0 = static_cast<float>(face.u0 / 64.0), u1 = static_cast<float>(face.u1 / 64.0);
        const float v0 = static_cast<float>(face.v0 / 64.0), v1 = static_cast<float>(face.v1 / 64.0);
        const auto vert = [&](const std::array<double, 3>& p, float u, float v) {
            return ArmVertex{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), u, v, shade};
        };
        // Two triangles per face; the arm is drawn with culling off, so the winding does not matter.
        out.push_back(vert(a, u0, v0));
        out.push_back(vert(c, u0, v1));
        out.push_back(vert(d, u1, v1));
        out.push_back(vert(a, u0, v0));
        out.push_back(vert(d, u1, v1));
        out.push_back(vert(b, u1, v0));
    }

    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    const Matrix4f proj = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob;
    gl::Disable(gl::CULL_FACE);  // (the arm's faces are not all wound the same way)
    armShader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, proj.m.data());
    const auto color = lightMapColor(frame.sky, frame.block, frame.brightness);
    gl::Uniform3f(uLight_, color[0], color[1], color[2]);
    (ownSkin_ != nullptr ? *ownSkin_ : skin_).bind(0);
    gl::Uniform1i(uSkin_, 0);
    gl::BindVertexArray(armVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, armVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(out.size() * sizeof(ArmVertex)), out.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(out.size()));
    gl::BindVertexArray(0);
}

void HandRenderer::render(WorldRenderer& world, const HandFrame& frame) {
    const float swingBoth = swingProgress(frame.partialTick);
    const float swing = swingOff_ ? 0.0f : swingBoth, offSwing = swingOff_ ? swingBoth : 0.0f;
    const float equip = equipProgress(frame.partialTick);
    const float offEquip = 1.0f - (oOffHandHeight_ + (offHandHeight_ - oOffHandHeight_) * static_cast<float>(frame.partialTick));
    const float swayX = frame.pitch - (xBobO_ + (xBob_ - xBobO_) * static_cast<float>(frame.partialTick));
    const float swayY = frame.yaw - (yBobO_ + (yBob_ - yBobO_) * static_cast<float>(frame.partialTick));
    const float side = frame.rightHanded ? 1.0f : -1.0f;

    gl::Clear(gl::DEPTH_BUFFER_BIT);  // the hand is always in front of the world
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::BLEND);
    // renderHandsWithItems: the main hand (the bare arm when empty), then the off hand (nothing when empty). A filled map is
    // held up in both hands when it is in the main hand and the off hand is empty, else in its own hand beside the arm (renderOneHandedMap).
    // evaluateWhichHandsToRender: with a bow or crossbow in either hand, only the hand using a bow or crossbow is drawn, and a charged
    // crossbow in the main hand hides the off hand (also while the main hand eats).
    const auto isMap = [&](const ItemStack& s) { return mapTexture && !s.isEmpty() && isFilledMapItem(s.type().name); };
    const auto bowLike = [](const ItemStack& s) { return !s.isEmpty() && (s.type().name == "bow" || s.type().name == "crossbow"); };
    const auto charged = [](const ItemStack& s) { return !s.isEmpty() && s.type().name == "crossbow" && s.charged; };
    bool drawMain = true, drawOff = true;
    if (bowLike(shown_) || bowLike(offShown_)) {
        const bool usingAny = frame.useDuration > 0 || frame.bowDrawn >= 0.0f || frame.crossbowDrawn >= 0.0f;
        const bool offUsing = (frame.useDuration > 0 && frame.useOffhand) || (frame.crossbowDrawn >= 0.0f && frame.crossbowOffhand) || (frame.bowDrawn >= 0.0f && frame.bowOffhand);
        if (usingAny && bowLike(offUsing ? offShown_ : shown_)) {
            if (offUsing) drawMain = false;
            else drawOff = false;
        } else if (usingAny) {
            drawOff = offUsing || !charged(offShown_);
        } else {
            drawOff = !charged(shown_);
        }
    }
    if (drawMain) {
        if (shown_.isEmpty()) drawArm(frame, side, swing, equip, swayX, swayY);
        else if (isMap(shown_)) drawMap(frame, shown_, side, offShown_.isEmpty(), swing, equip, swayX, swayY);
        else drawHeldItem(world, frame, shown_, side, swing, equip, swayX, swayY, true);
    }
    if (!drawOff) return;
    if (isMap(offShown_)) drawMap(frame, offShown_, -side, false, offSwing, offEquip, swayX, swayY);
    else if (!offShown_.isEmpty()) drawHeldItem(world, frame, offShown_, -side, offSwing, offEquip, swayX, swayY, false);
}

void HandRenderer::drawHeldItem(WorldRenderer& world, const HandFrame& frame, const ItemStack& stack, float side, float swing, float equip, float swayX, float swayY, bool mainHand) {
    // items/bow.json and crossbow.json: the pulled-back pictures while drawn or charged (use_duration x 0.05 past 0.65 and 0.9; crossbow/pull
    // past 0.58 and 1), and a loaded crossbow with its arrow or rocket.
    const std::string& itemName = stack.type().name;
    const bool charging = itemName == "crossbow" && frame.crossbowDrawn >= 0.0f && frame.crossbowOffhand != mainHand && !stack.charged;
    std::string variant;
    if (itemName == "crossbow" && stack.charged) {
        variant = stack.components.find("firework_rocket") != std::string::npos ? "item/crossbow_firework" : "item/crossbow_arrow";
    } else if (charging) {
        const float pull = frame.crossbowDrawn / static_cast<float>(std::max(1, frame.crossbowCharge));
        variant = pull < 0.58f ? "item/crossbow_pulling_0" : pull < 1.0f ? "item/crossbow_pulling_1" : "item/crossbow_pulling_2";
    } else if (itemName == "fishing_rod" && frame.rodCast == (mainHand ? 1 : 2)) {  // (items/fishing_rod.json: fishing_rod/cast)
        variant = "item/fishing_rod_cast";
    } else if (itemName == "bow" && mainHand != frame.bowOffhand && frame.bowDrawn >= 0.0f) {
        const float drawn = frame.bowDrawn * 0.05f;
        variant = drawn < 0.65f ? "item/bow_pulling_0" : drawn < 0.9f ? "item/bow_pulling_1" : "item/bow_pulling_2";
    }
    const HeldModel& model = modelFor(stack, variant);
    if (model.empty) return;
    // A held item is drawn with its back faces culled, as the game does. A flat item (a pickaxe, a sword) is a front face, a back face and a
    // ring of edge faces; with both sides drawn the back face showed beside the front one, so the tool looked like two sprites on top of each
    // other.
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    const double s = side;
    const double sq = std::sqrt(static_cast<double>(swing));
    // renderArmWithItem for an item that is just held: the attack moves it, then applyItemArmTransform and the attack rotation.
    const double a = -0.4 * std::sin(sq * kPi), b = 0.2 * std::sin(sq * kPi * 2.0), c = -0.2 * std::sin(static_cast<double>(swing) * kPi);
    const double f1 = std::sin(static_cast<double>(swing) * static_cast<double>(swing) * kPi);
    const double g1 = std::sin(sq * kPi);
    M4 pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * translate(s * a, b, c) * translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72) *
              rotY(s * (45.0 + f1 * -20.0)) * rotZ(s * g1 * -20.0) * rotX(g1 * -80.0) * rotY(s * -45.0);
    if (mainHand != frame.useOffhand && frame.useDuration > 0) {
        // FirstPersonHandsAndItemsRenderer.applyEatTransform, then applyItemArmTransform (no attack swing while something is eaten): the item bobs while it is chewed and is
        // brought to the middle, turned toward the mouth, as the use runs out.
        const double remaining = static_cast<double>(frame.useRemaining);
        const double fraction = remaining / static_cast<double>(frame.useDuration);
        M4 eat = translate(0.0, 0.0, 0.0);
        if (fraction < 0.8) eat = eat * translate(0.0, std::abs(std::cos(remaining / 4.0 * kPi) * 0.1), 0.0);
        const double power = 1.0 - std::pow(fraction, 27.0);
        eat = eat * translate(power * 0.6 * s, power * -0.5, 0.0) * rotY(s * power * 90.0) * rotX(power * 10.0) * rotZ(s * power * 30.0);
        pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * eat * translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72);
    }
    if (mainHand != frame.bowOffhand && frame.bowDrawn >= 0.0f) {  // ItemInHandRenderer, BOW: held across and pulled back, shaking at full draw
        const double l = static_cast<double>(frame.bowDrawn);
        double m = l / 20.0;
        m = std::min(1.0, (m * m + m * 2.0) / 3.0);
        pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72) * translate(s * -0.2785682, 0.18344387, 0.15731531) *
               rotX(-13.935) * rotY(s * 35.3) * rotZ(s * -9.785);
        if (m > 0.1) pose = pose * translate(0.0, std::sin((l - 0.1) * 1.3) * (m - 0.1) * 0.004, 0.0);
        pose = pose * translate(0.0, 0.0, m * 0.04) * scaleBy(1.0, 1.0, 1.0 + m * 0.2) * rotY(s * -45.0);
    }
    if (charging) {  // FirstPersonHandsAndItemsRenderer, CROSSBOW being charged: turned in and pulled back, shaking once past a tenth
        const double g = static_cast<double>(frame.crossbowDrawn), h = std::min(1.0, g / static_cast<double>(std::max(1, frame.crossbowCharge)));
        pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72) * translate(s * -0.4785682, -0.094387, 0.05731531) *
               rotX(-11.935) * rotY(s * 65.3) * rotZ(s * -9.785);
        if (h > 0.1) pose = pose * translate(0.0, std::sin((g - 0.1) * 1.3) * (h - 0.1) * 0.004, 0.0);
        pose = pose * translate(0.0, 0.0, h * 0.04) * scaleBy(1.0, 1.0, 1.0 + h * 0.2) * rotY(s * -45.0);
    } else if (itemName == "trident" && frame.tridentDrawn >= 0.0f && frame.tridentOffhand != mainHand) {  // TRIDENT: raised over the shoulder, pulled back over 10 ticks
        const double g = static_cast<double>(frame.tridentDrawn), h = std::min(1.0, g / 10.0);
        pose = rotX(swayX * 0.1) * rotY(swayY * 0.1) * translate(s * 0.56, -0.52 + static_cast<double>(equip) * -0.6, -0.72) * translate(s * -0.5, 0.7, 0.1) * rotX(-55.0) *
               rotY(s * 35.3) * rotZ(s * -9.785);
        if (h > 0.1) pose = pose * translate(0.0, std::sin((g - 0.1) * 1.3) * (h - 0.1) * 0.004, 0.0);
        pose = pose * translate(0.0, 0.0, h * 0.2) * scaleBy(1.0, 1.0, 1.0 + h * 0.2) * rotY(s * -45.0);
    } else if (itemName == "crossbow" && stack.charged && mainHand && swing < 0.001f) {  // a loaded one is held across, aimed
        pose = pose * translate(s * -0.641864, 0.0, 0.0) * rotY(s * 10.0);
    }
    DisplayTransform display = side > 0.0f ? model.firstRight : model.firstLeft;
    if (itemName == "trident" && frame.tridentDrawn >= 0.0f && frame.tridentOffhand != mainHand) {  // (items/trident.json: using_item -> item/trident_throwing)
        if (const auto throwing = models_.itemModelInfo("minecraft:item/trident_throwing")) {
            const DisplayTransform raised = throwing->transform(side > 0.0f ? "firstperson_righthand" : "firstperson_lefthand");
            if (raised.present) display = raised;
        }
    }
    if (frame.blocking == (mainHand ? 1 : 2) && stack.type().name == "shield") {  // (items/shield.json: using_item -> the item/shield_blocking base)
        if (const auto blocking = models_.itemModelInfo("minecraft:item/shield_blocking")) {
            const DisplayTransform raised = blocking->transform(side > 0.0f ? "firstperson_righthand" : "firstperson_lefthand");
            if (raised.present) display = raised;
        }
    }
    pose = pose * applyTransform(display, side < 0.0f) * translate(-0.5, -0.5, -0.5);

    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    const Matrix4f view = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob;
    world.drawHeldKept(view * pose.toFloat(), model.id, model.vertices, frame.sky, frame.block);
    if (hasFoil(stack)) drawGlint(view * (scaleBy(entity_draw::kGlintZ, entity_draw::kGlintZ, entity_draw::kGlintZ) * pose).toFloat(), model.glint);
}

// ItemInHandRenderer.renderTwoHandedMap / renderOneHandedMap and renderMap: two-handed, the map raised in front of the view, tilted down to the player
// as they look down (calculateMapTilt), both hands holding it from below (renderMapHand); one-handed, a smaller map off to its side over the arm.
// The map is on its paper background (map/map_background, 7 pixels round the 128).
void HandRenderer::drawMap(const HandFrame& frame, const ItemStack& stack, float side, bool twoHanded, float swing, float equip, float swayX, float swayY) {
    if (!mapBackgroundTried_) {
        mapBackgroundTried_ = true;
        if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/map/map_background.png"))) {
            if (auto image = decodePng(*bytes)) mapBackground_ = Texture2D(*image, FilterMode::Nearest);
        }
    }
    const double f = std::sqrt(static_cast<double>(swing));
    const double e = static_cast<double>(equip);
    const double s = side;
    const M4 sway = rotX(swayX * 0.1) * rotY(swayY * 0.1);
    M4 pose;
    if (twoHanded) {
        const double g = -0.2 * std::sin(static_cast<double>(swing) * kPi), h = -0.4 * std::sin(f * kPi);
        double tiltIn = 1.0 - static_cast<double>(frame.pitch) / 45.0 + 0.1;
        tiltIn = std::clamp(tiltIn, 0.0, 1.0);
        const double tilt = -std::cos(tiltIn * kPi) * 0.5 + 0.5;
        const M4 held = sway * translate(0.0, -g / 2.0, h) * translate(0.0, 0.04 + e * -1.2 + tilt * -0.5, -0.72) * rotX(tilt * -85.0);
        for (const double hand : {1.0, -1.0}) {  // renderMapHand, right then left
            drawHand(frame, hand > 0.0, (held * rotY(90.0) * rotY(92.0) * rotX(45.0) * rotZ(hand * -41.0) * translate(hand * 0.3, -1.1, 0.45)).m);
        }
        pose = held * rotX(std::sin(f * kPi) * 20.0) * scaleBy(2.0, 2.0, 2.0);
    } else {
        const M4 pre = translate(s * 0.125, -0.125, 0.0);
        const M4 arm = pre * rotZ(s * 10.0);
        drawArm(frame, side, swing, equip, swayX, swayY, &arm.m);
        const double h = std::sin(f * kPi);
        pose = sway * pre * translate(s * 0.51, -0.08 + e * -1.2, -0.75) * translate(s * -0.5 * h, 0.4 * std::sin(f * kPi * 2.0) - 0.3 * h, -0.3 * std::sin(static_cast<double>(swing) * kPi)) *
               rotX(h * -45.0) * rotY(s * h * -30.0);
    }
    pose = pose * rotY(180.0) * rotZ(180.0) * scaleBy(0.38, 0.38, 0.38) * translate(-0.5, -0.5, 0.0) * scaleBy(1.0 / 128.0, 1.0 / 128.0, 1.0 / 128.0);
    const auto quad = [&](double x0, double y0, double x1, double y1, double z) {  // (two triangles: (x0, y1) (x1, y1) (x1, y0) (x0, y0) with v up the map)
        std::vector<ArmVertex> out;
        const auto vert = [&](double x, double y, float u, float v) {
            const auto p = pose.point(x, y, z);
            return ArmVertex{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), u, v, 1.0f};
        };
        const ArmVertex a = vert(x0, y1, 0.0f, 1.0f), b = vert(x1, y1, 1.0f, 1.0f), c = vert(x1, y0, 1.0f, 0.0f), d = vert(x0, y0, 0.0f, 0.0f);
        out = {a, b, c, a, c, d};
        return out;
    };
    const float aspect = static_cast<float>(frame.width) / static_cast<float>(std::max(1, frame.height));
    const Matrix4f proj = perspective(70.0f, aspect, 0.05f, 128.0f) * frame.bob;
    gl::Disable(gl::CULL_FACE);
    armShader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, proj.m.data());
    const auto color = lightMapColor(frame.sky, frame.block, frame.brightness);
    gl::Uniform3f(uLight_, color[0], color[1], color[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::BindVertexArray(armVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, armVbo_);
    const auto draw = [&](const std::vector<ArmVertex>& v, const Texture2D& t) {
        t.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(v.size() * sizeof(ArmVertex)), v.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(v.size()));
    };
    if (mapBackground_.id() != 0) draw(quad(-7.0, -7.0, 135.0, 135.0, 0.0), mapBackground_);
    if (const Texture2D* picture = mapTexture(stack)) draw(quad(0.0, 0.0, 128.0, 128.0, -0.01), *picture);
    gl::BindVertexArray(0);
}

// The foil pass of ItemRenderer (glint render type): enchanted_glint_item at GLINT_TEXTURING's uv of each corner, added as its colour squared at
// glintStrength, unlit, over the model's own front faces (drawn a little nearer the camera: `mvp` carries VIEW_OFFSET_Z_LAYERING's scale).
void HandRenderer::drawGlint(const Matrix4f& mvp, const std::vector<MeshVertex>& vertices) {
    if (!glintTried_) glint_ = entity_draw::loadGlint(models_.resources(), "enchanted_glint_item");
    glintTried_ = true;
    if (glint_.id() == 0 || vertices.size() < 4) return;
    const double millis = entity_draw::glintMillis();
    constexpr float k = 1.0f / static_cast<float>(kMeshScale);
    std::vector<ArmVertex> out;
    out.reserve(vertices.size() / 4 * 6);
    for (std::size_t q = 0; q + 3 < vertices.size(); q += 4) {
        for (const std::size_t i : {0u, 1u, 2u, 0u, 2u, 3u}) {
            const MeshVertex& v = vertices[q + i];
            // ponytail: each texture layer counts as a 16-pixel sprite of a 512-pixel atlas at its place (as the icons' glint does); the game's
            // items atlas is laid out otherwise, so the phase differs. Scale 0.5 for items in the world, as Horizon has it (ENTITY_GLINT_TEXTURING).
            const float au = (static_cast<float>(v.layer % 32) + static_cast<float>(v.u) * k) / 32.0f;
            const float av = (static_cast<float>(v.layer / 32) + static_cast<float>(v.v) * k) / 32.0f;
            const auto uv = glintUv(au, av, 0.5f, millis, entity_draw::glintState.speed);
            out.push_back({static_cast<float>(v.x) * k, static_cast<float>(v.y) * k, static_cast<float>(v.z) * k, uv[0], uv[1], 1.0f});
        }
    }
    const float s = std::clamp(entity_draw::glintState.strength, 0.0f, 1.0f);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_COLOR, gl::ONE, gl::ZERO, gl::ONE);
    gl::DepthMask(0);
    armShader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, mvp.m.data());
    gl::Uniform3f(uLight_, s, s, s);
    glint_.bind(0);
    gl::Uniform1i(uSkin_, 0);
    gl::BindVertexArray(armVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, armVbo_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(out.size() * sizeof(ArmVertex)), out.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(out.size()));
    gl::BindVertexArray(0);
    gl::DepthMask(1);
    gl::Disable(gl::BLEND);
}

// ---------------------------------------------------------------------------------------------------------------
// Items lying in the world (ItemEntityRenderer)

namespace {
float hashUnit(int id, int salt) {  // a repeatable number in [0, 1) for an item and a copy of it
    std::uint32_t x = static_cast<std::uint32_t>(id) * 0x9E3779B1u + static_cast<std::uint32_t>(salt + 1) * 0x85EBCA6Bu;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 12;
    x *= 0x297A2D39u;
    x ^= x >> 15;
    return static_cast<float>(x & 0xFFFFFFu) / 16777216.0f;
}
}  // namespace

void HandRenderer::renderGroundItems(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<ItemEntity>& items, double partialTick, double reach) {
    if (items.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    for (const ItemEntity& e : items) {
        if (e.stack.isEmpty()) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
        if (!world.isChunkRendered(cx, cz)) continue;
        const double px = e.xo + (e.x - e.xo) * partialTick - cam[0];
        const double py = e.yo + (e.y - e.yo) * partialTick - cam[1];
        const double pz = e.zo + (e.z - e.zo) * partialTick - cam[2];
        if (px * px + py * py + pz * pz > reach * reach) continue;
        const ItemDials::At at{e.x, e.z, e.yaw};
        const HeldModel& model = modelFor(e.stack, icons_.dials.model(e.stack, &at, e.id));
        if (model.empty) continue;
        const DisplayTransform ground = model.ground.present ? model.ground : DisplayTransform{{0.0f, 0.0f, 0.0f}, {0.0f, 3.0f, 0.0f}, {0.25f, 0.25f, 0.25f}, true};
        if (e.thrownScale > 0.0f) {  // ThrownItemRenderer: its size, turned to the camera (its front to the eye), the GROUND transform; no bob, no spin
            int sky = 15, block = 0;
            world.lightAtWithCarried(static_cast<int>(std::floor(e.x)), static_cast<int>(std::floor(e.y)), static_cast<int>(std::floor(e.z)), sky, block);
            const double flat = std::sqrt(px * px + pz * pz), s = static_cast<double>(e.thrownScale);
            const M4 pose = translate(px, py, pz) * rotY(std::atan2(-px, -pz) / kDeg) * rotX(std::atan2(py, flat) / kDeg) * scaleBy(s, s, s) *
                            applyTransform(ground, false) * translate(-0.5, -0.5, -0.5);
            world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
            continue;
        }
        // The bobbing and the spin of ItemEntityRenderer: up and down 0.1 blocks over about 63 ticks, a full turn every 125.
        const double age = static_cast<double>(e.age) + partialTick;
        const double bob = std::sin(age / 10.0 + static_cast<double>(e.bobOffset)) * 0.1 + 0.1;
        const double spinDegrees = (age / 20.0 + static_cast<double>(e.bobOffset)) / kDeg;
        const M4 base = translate(px, py + bob + 0.25 * static_cast<double>(ground.scale[1]), pz) * rotY(spinDegrees) * scaleBy(static_cast<double>(e.grown), static_cast<double>(e.grown), static_cast<double>(e.grown));
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(e.x)), static_cast<int>(std::floor(e.y + 0.1)), static_cast<int>(std::floor(e.z)), sky, block);
        const int copies = ItemEntities::renderedAmount(e.stack.count);
        const bool foil = hasFoil(e.stack);
        for (int i = 0; i < copies; ++i) {  // a bigger stack is a little heap: the copies sit a few pixels apart
            const double ox = i == 0 ? 0.0 : (static_cast<double>(hashUnit(e.id, i * 3)) * 2.0 - 1.0) * 0.15;
            const double oy = i == 0 ? 0.0 : (static_cast<double>(hashUnit(e.id, i * 3 + 1)) * 2.0 - 1.0) * 0.05;
            const double oz = i == 0 ? 0.0 : (static_cast<double>(hashUnit(e.id, i * 3 + 2)) * 2.0 - 1.0) * 0.15;
            const M4 pose = base * translate(ox, oy, oz) * applyTransform(ground, false) * translate(-0.5, -0.5, -0.5);
            world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
            if (foil) drawGlint(viewProj * (scaleBy(entity_draw::kGlintZ, entity_draw::kGlintZ, entity_draw::kGlintZ) * pose).toFloat(), model.glint);
        }
    }
}

void HandRenderer::renderItemInHand(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& arm, bool left, int sky, int block,
                                    const std::string& variant) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack, variant);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 armPlace;
    armPlace.m = arm;
    const DisplayTransform& display = left ? model.thirdLeft : model.thirdRight;
    // ItemInHandLayer.renderArmWithItem: on the arm, X -90, Y 180, to the hand (a sixteenth sideways, an eighth down, ten sixteenths forward); then the item's own display transform
    // and its 0..1 model centred.
    const M4 pose = armPlace * rotX(-90.0) * rotY(180.0) * translate(left ? -1.0 / 16.0 : 1.0 / 16.0, 0.125, -0.625) * applyTransform(display, left) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
    if (hasFoil(stack)) drawGlint(viewProj * (scaleBy(entity_draw::kGlintZ, entity_draw::kGlintZ, entity_draw::kGlintZ) * pose).toFloat(), model.glint);
}

void HandRenderer::renderOnHead(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& head, int sky, int block) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 headPlace;
    headPlace.m = head;
    // CustomHeadLayer: a skull is the head's own shape, a little bigger (SkullBlockRenderer's model, which stands turned over in its cell). Anything else
    // (translateToHead): a quarter block up the head, turned round, at 0.625 with y and z turned over; then the HEAD transform.
    const std::string& name = stack.type().name;
    const bool skull = name.ends_with("_head") || name.ends_with("_skull");
    const M4 pose = skull ? headPlace * scaleBy(1.1875, -1.1875, -1.1875) * translate(-0.5, 0.0, -0.5) : headPlace * translate(0.0, -0.25, 0.0) * rotY(180.0) * scaleBy(0.625, -0.625, -0.625) * applyTransform(model.head, false) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
}

void HandRenderer::renderGroundAt(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& place, double x, double y, double z, int sky, int block) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 at;
    at.m = place;
    const M4 pose = at * translate(x, y, z) * applyTransform(model.ground, false) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
}

void HandRenderer::renderInMouth(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& head, bool sleeping, bool baby, int sky, int block) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    M4 headPlace;
    headPlace.m = head;
    const M4 mouth = baby ? (sleeping ? translate(0.4, 0.26, 0.15) : translate(0.06, 0.26, -0.5)) : (sleeping ? translate(0.46, 0.26, 0.22) : translate(0.06, 0.27, -0.5));
    M4 pose = headPlace * mouth * rotX(90.0);
    if (sleeping) pose = pose * rotZ(90.0);
    pose = pose * applyTransform(model.ground, false) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
}

void HandRenderer::renderFramed(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 3>& middle, const std::array<double, 3>& out, float yaw,
                                float pitch, int rotation, int sky, int block, const std::string& variant) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack, variant);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const M4 pose = translate(middle[0] + out[0] * 0.46875, middle[1] + out[1] * 0.46875, middle[2] + out[2] * 0.46875) * rotX(static_cast<double>(pitch)) *
                    rotY(180.0 - static_cast<double>(yaw)) * translate(0.0, 0.0, 0.4375) * rotZ(static_cast<double>(rotation & 7) * 45.0) * scaleBy(0.5, 0.5, 0.5) *
                    applyTransform(model.fixed, false) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
    if (hasFoil(stack)) drawGlint(viewProj * (scaleBy(entity_draw::kGlintZ, entity_draw::kGlintZ, entity_draw::kGlintZ) * pose).toFloat(), model.glint);
}

void HandRenderer::renderLying(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 3>& at, float yaw, int sky, int block) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const M4 pose = translate(at[0], at[1], at[2]) * rotY(-static_cast<double>(yaw)) * rotX(90.0) * scaleBy(0.375, 0.375, 0.375) * applyTransform(model.fixed, false) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
    if (hasFoil(stack)) drawGlint(viewProj * (scaleBy(entity_draw::kGlintZ, entity_draw::kGlintZ, entity_draw::kGlintZ) * pose).toFloat(), model.glint);
}

// ShelfRenderer: an item on a shelf, a quarter size with its ON_SHELF transform, centred on its own height (align_items_to_bottom is always false).
void HandRenderer::renderOnShelf(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 3>& middle, float yaw, int sky, int block) {
    if (stack.isEmpty()) return;
    const HeldModel& model = modelFor(stack);
    if (model.empty) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const double offY = -(static_cast<double>(model.shelfMinY) + static_cast<double>(model.shelfMaxY)) / 2.0;
    const M4 pose = translate(middle[0], middle[1], middle[2]) * rotY(-static_cast<double>(yaw)) * scaleBy(0.25, 0.25, 0.25) * translate(0.0, offY, 0.0) *
                    applyTransform(model.onShelf, false) * translate(-0.5, -0.5, -0.5);
    world.drawHeldKept(viewProj * pose.toFloat(), model.id, model.vertices, sky, block);
    if (hasFoil(stack)) drawGlint(viewProj * (scaleBy(entity_draw::kGlintZ, entity_draw::kGlintZ, entity_draw::kGlintZ) * pose).toFloat(), model.glint);
}

void HandRenderer::renderBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<FallingBlock>& falling, const std::vector<PrimedTnt>& tnt,
                                       const std::array<double, 3>& cam, double partialTick) {
    if (falling.empty() && tnt.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const BlockRegistry& registry = blockRegistry();
    const auto lit = [&](std::vector<MeshVertex> vertices, double x, double y, double z) {
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y + 0.5)), static_cast<int>(std::floor(z)), sky, block);
        for (MeshVertex& v : vertices) {
            v.sky = static_cast<std::uint8_t>(sky * 17);
            v.block = static_cast<std::uint8_t>(block * 17);
        }
        return vertices;
    };
    for (const FallingBlock& e : falling) {
        if (e.id < 0) continue;
        const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
        if (!world.isChunkRendered(cx, cz)) continue;
        const Item item = itemRegistry().itemOfBlock(registry.state(e.block).block);
        if (item == Item::Air) continue;
        const double px = e.xo + (e.x - e.xo) * partialTick, py = e.yo + (e.y - e.yo) * partialTick, pz = e.zo + (e.z - e.zo) * partialTick;
        if ((px - cam[0]) * (px - cam[0]) + (py - cam[1]) * (py - cam[1]) + (pz - cam[2]) * (pz - cam[2]) > 96.0 * 96.0) continue;
        const HeldModel& model = modelFor(ItemStack(item, 1));
        if (model.empty) continue;
        const M4 pose = translate(px - 0.5 - cam[0], py - cam[1], pz - 0.5 - cam[2]);
        world.drawHeld(viewProj * pose.toFloat(), lit(model.vertices, px, py, pz));
    }
    static const auto tntItem = itemRegistry().find("tnt");
    if (!tnt.empty() && tntItem) {
        const HeldModel& model = modelFor(ItemStack(*tntItem, 1));
        const std::uint16_t whiteLayer = models_.layerFor("minecraft:block/white_concrete");
        for (const PrimedTnt& e : tnt) {
            if (e.id < 0 || model.empty) continue;
            const int cx = chunkOf(static_cast<int>(std::floor(e.x)));
            const int cz = chunkOf(static_cast<int>(std::floor(e.z)));
            if (!world.isChunkRendered(cx, cz)) continue;
            const double px = e.xo + (e.x - e.xo) * partialTick, py = e.yo + (e.y - e.yo) * partialTick, pz = e.zo + (e.z - e.zo) * partialTick;
            if ((px - cam[0]) * (px - cam[0]) + (py - cam[1]) * (py - cam[1]) + (pz - cam[2]) * (pz - cam[2]) > 96.0 * 96.0) continue;
            // PrimedTntRenderer: it swells in the last half second, and every five ticks it is a white block.
            const double left = static_cast<double>(e.fuse) - partialTick + 1.0;
            double scale = 1.0;
            if (left < 10.0) {
                double g = std::clamp(1.0 - left / 10.0, 0.0, 1.0);
                g = g * g;
                g = g * g;
                scale = 1.0 + g * 0.3;
            }
            std::vector<MeshVertex> vertices = lit(model.vertices, px, py, pz);
            if ((e.fuse / 5) % 2 == 0) {
                for (MeshVertex& v : vertices) {
                    v.layer = static_cast<std::int16_t>(whiteLayer);
                    v.r = v.g = v.b = 255;
                    v.shade = 255;
                    v.sky = v.block = 255;
                }
            }
            const M4 pose = translate(px - cam[0], py + 0.5 - cam[1], pz - cam[2]) * scaleBy(scale, scale, scale) * translate(-0.5, -0.5, -0.5);
            world.drawHeld(viewProj * pose.toFloat(), vertices);
        }
    }
}

void HandRenderer::renderMovingBlocks(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<std::pair<Block, std::array<double, 3>>>& blocks,
                                      const std::array<double, 3>& cam, const std::vector<std::vector<ModelQuad>>* quads, const std::vector<std::vector<std::uint32_t>>* colours) {
    if (blocks.empty()) return;
    const bool smooth = world.smoothLighting();
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    std::vector<MeshVertex> vertices;
    for (std::size_t n = 0; n < blocks.size(); ++n) {
        const auto& [state, at] = blocks[n];
        const int bx = static_cast<int>(std::floor(at[0] + 0.5)), by = static_cast<int>(std::floor(at[1] + 0.5)), bz = static_cast<int>(std::floor(at[2] + 0.5));
        if (!world.isChunkRendered(chunkOf(bx), chunkOf(bz))) continue;
        // ModelBlockRenderer's flat light: a face on the block's side takes the light of the cell it looks into, the rest the block's own cell.
        static constexpr int kFx[6] = {1, -1, 0, 0, 0, 0}, kFy[6] = {0, 0, 1, -1, 0, 0}, kFz[6] = {0, 0, 0, 0, 1, -1};
        std::array<std::array<int, 2>, 7> light{};
        std::array<bool, 7> lit{};
        const auto lightFor = [&](int f) -> const std::array<int, 2>& {
            const int i = f < 0 ? 6 : f;
            if (!lit[static_cast<std::size_t>(i)]) {
                int sky = 15, block = 0;
                world.lightAtWithCarried(bx + (f < 0 ? 0 : kFx[f]), by + (f < 0 ? 0 : kFy[f]), bz + (f < 0 ? 0 : kFz[f]), sky, block);
                light[static_cast<std::size_t>(i)] = {sky, block};
                lit[static_cast<std::size_t>(i)] = true;
            }
            return light[static_cast<std::size_t>(i)];
        };
        const std::uint32_t tint = models_.tintColor(models_.render(state), bx, by, bz);
        // Smooth lighting (the block's model lit as a chunk's, with the level's light): each corner is the average of the four cells around it
        // on the face's side (the one in front of the face, the two beside the corner, and the diagonal). ponytail: no ambient occlusion (the
        // game reads its neighbours as air here, so none is cast), and no rule for solid cells.
        const auto cellLight = [&](int dx, int dy, int dz) {
            int sky = 15, block = 0;
            world.lightAtWithCarried(bx + dx, by + dy, bz + dz, sky, block);
            return std::array<int, 2>{sky, block};
        };
        vertices.clear();
        std::size_t k = 0;
        for (const ModelQuad& q : quads != nullptr ? (*quads)[n] : models_.iconQuads(state)) {  // ponytail: built every frame (a few blocks for two ticks)
            const std::uint32_t rgb = colours != nullptr ? (*colours)[n][k++] : q.tint >= 0 ? tint : 0xFFFFFFu;
            const bool smoothQuad = smooth && q.ao;
            const auto [flatSky, flatBlock] = smoothQuad ? std::array<int, 2>{0, 0} : lightFor(q.cullFace);
            const int normal[3] = {kFx[q.face], kFy[q.face], kFz[q.face]};  // (q.face is the Face the quad looks at: the same order as kFx..)
            for (int i = 0; i < 4; ++i) {
                // The light of each corner, in quarter steps (0..60 each), as the mesher's corners are.
                int skyQ = flatSky * 4, blockQ = flatBlock * 4;
                if (smoothQuad) {
                    // The two axes across the face, and which side of each the corner is on (0.5 splits a face's corners).
                    int across[2] = {0, 0}, side[2] = {0, 0}, m = 0;
                    for (int a = 0; a < 3; ++a) {
                        if (normal[a] != 0) continue;
                        across[m] = a;
                        side[m++] = q.pos[static_cast<std::size_t>(i)][static_cast<std::size_t>(a)] >= 0.5f ? 1 : -1;
                    }
                    int front[3] = {normal[0], normal[1], normal[2]};
                    int beside0[3] = {front[0], front[1], front[2]}, beside1[3] = {front[0], front[1], front[2]}, diagonal[3] = {front[0], front[1], front[2]};
                    beside0[across[0]] += side[0];
                    beside1[across[1]] += side[1];
                    diagonal[across[0]] += side[0];
                    diagonal[across[1]] += side[1];
                    // (a side or diagonal cell with no light at all takes the light in front of the face: the mesher's rule)
                    const std::array<int, 2> centre = cellLight(front[0], front[1], front[2]);
                    const std::array<int, 2> cells[4] = {centre, cellLight(beside0[0], beside0[1], beside0[2]), cellLight(beside1[0], beside1[1], beside1[2]),
                                                         cellLight(diagonal[0], diagonal[1], diagonal[2])};
                    skyQ = 0;
                    blockQ = 0;
                    for (const auto& c : cells) {
                        const bool dark = c[0] == 0 && c[1] == 0;
                        skyQ += dark ? centre[0] : c[0];
                        blockQ += dark ? centre[1] : c[1];
                    }
                }
                MeshVertex v{};
                v.x = static_cast<std::int16_t>(std::lround(q.pos[static_cast<std::size_t>(i)][0] * kMeshScale));
                v.y = static_cast<std::int16_t>(std::lround(q.pos[static_cast<std::size_t>(i)][1] * kMeshScale));
                v.z = static_cast<std::int16_t>(std::lround(q.pos[static_cast<std::size_t>(i)][2] * kMeshScale));
                v.layer = static_cast<std::int16_t>(q.layer);
                v.u = static_cast<std::int16_t>(std::lround(q.uv[static_cast<std::size_t>(i)][0] * kMeshScale));
                v.v = static_cast<std::int16_t>(std::lround(q.uv[static_cast<std::size_t>(i)][1] * kMeshScale));
                v.r = static_cast<std::uint8_t>((rgb >> 16) & 0xFF);
                v.g = static_cast<std::uint8_t>((rgb >> 8) & 0xFF);
                v.b = static_cast<std::uint8_t>(rgb & 0xFF);
                v.shade = static_cast<std::uint8_t>(std::lround((q.shade ? faceShade(q.shadeFace >= 0 ? q.shadeFace : q.face) : 1.0f) * 255.0f));
                v.sky = static_cast<std::uint8_t>((skyQ * 17 + 2) / 4);  // (sums of four cells, in quarters; the flat ones are x4)
                v.block = static_cast<std::uint8_t>((blockQ * 17 + 2) / 4);
                vertices.push_back(v);
            }
        }
        if (!vertices.empty()) world.drawHeld(viewProj * translate(at[0] - cam[0], at[1] - cam[1], at[2] - cam[2]).toFloat(), vertices);
    }
}

// A block's model as it stands in no world (no neighbours, one light), white all over when `white`.
std::vector<MeshVertex> HandRenderer::looseBlock(Block block, bool white, int sky, int blockLight) const {
    const std::uint16_t whiteLayer = white ? models_.layerFor("minecraft:block/white_concrete") : 0;
    std::vector<MeshVertex> vertices;
    const std::uint32_t tint = models_.tintColor(models_.render(block), 0, 0, 0);  // (the plains' green)
    for (const ModelPart& part : models_.render(block).parts) {
        if (part.variants.empty() || !part.variants[0].quads) continue;
        for (const ModelQuad& q : *part.variants[0].quads) {
            for (int i = 0; i < 4; ++i) {
                MeshVertex v{};
                v.x = static_cast<std::int16_t>(std::lround(q.pos[static_cast<std::size_t>(i)][0] * kMeshScale));
                v.y = static_cast<std::int16_t>(std::lround(q.pos[static_cast<std::size_t>(i)][1] * kMeshScale));
                v.z = static_cast<std::int16_t>(std::lround(q.pos[static_cast<std::size_t>(i)][2] * kMeshScale));
                v.layer = static_cast<std::int16_t>(white ? whiteLayer : q.layer);
                v.u = static_cast<std::int16_t>(std::lround(q.uv[static_cast<std::size_t>(i)][0] * kMeshScale));
                v.v = static_cast<std::int16_t>(std::lround(q.uv[static_cast<std::size_t>(i)][1] * kMeshScale));
                const std::uint32_t rgb = q.tint >= 0 && !white ? tint : 0xFFFFFFu;
                v.r = static_cast<std::uint8_t>(rgb >> 16), v.g = static_cast<std::uint8_t>(rgb >> 8), v.b = static_cast<std::uint8_t>(rgb);
                v.shade = white ? 255 : static_cast<std::uint8_t>(std::lround((q.shade ? faceShade(q.face) : 1.0f) * 255.0f));
                v.sky = static_cast<std::uint8_t>(white ? 255 : sky * 17);
                v.block = static_cast<std::uint8_t>(white ? 255 : blockLight * 17);
                vertices.push_back(v);
            }
        }
    }
    return vertices;
}

void HandRenderer::renderCarriedBlock(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, Block block, const std::array<double, 3>& position, float yaw, int sky,
                                      int blockLight) {
    const std::vector<MeshVertex> vertices = looseBlock(block, false, sky, blockLight);
    if (vertices.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const M4 pose = translate(position[0] - cam[0], position[1] - cam[1], position[2] - cam[2]) * rotY(180.0 - static_cast<double>(yaw)) * scaleBy(-1.0, -1.0, 1.0) *
                    translate(0.0, -1.501, 0.0) * translate(0.0, 0.6875, -0.75) * rotX(20.0) * rotY(45.0) * translate(0.25, 0.1875, 0.25) * scaleBy(-0.5, -0.5, 0.5) * rotY(90.0);
    world.drawHeld(viewProj * pose.toFloat(), vertices);
}

void HandRenderer::renderCubeBlock(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, Block block, const std::array<double, 3>& position, float yaw,
                                   double scale, double fuse, int sky, int blockLight) {
    const std::vector<MeshVertex> vertices = looseBlock(block, fuse >= 0.0 && static_cast<int>(fuse) / 5 % 2 == 0, sky, blockLight);
    if (vertices.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const M4 pose = translate(position[0] - cam[0], position[1] - cam[1], position[2] - cam[2]) * rotY(180.0 - static_cast<double>(yaw)) * scaleBy(scale, scale, scale) *
                    translate(-0.5, 0.0655, -0.5);
    world.drawHeld(viewProj * pose.toFloat(), vertices);
}

void HandRenderer::renderCartBlock(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, Block block, const std::array<double, 3>& position, float yaw,
                                   float pitch, int offset, double fuse, int sky, int blockLight) {
    const std::vector<MeshVertex> vertices =
        looseBlock(block, fuse >= 0.0 && static_cast<int>(fuse) / 5 % 2 == 0, sky, blockLight);  // (TntMinecartRenderer: white every other five ticks)
    if (vertices.empty()) return;
    double swell = 1.0;
    if (fuse >= 0.0 && fuse + 1.0 < 10.0) {
        double g = std::clamp(1.0 - (fuse + 1.0) / 10.0, 0.0, 1.0);
        g = g * g;
        swell = 1.0 + g * g * 0.3;
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Enable(gl::CULL_FACE);
    gl::CullFace(gl::BACK);
    gl::FrontFace(gl::CCW);
    gl::Disable(gl::BLEND);
    const M4 pose = translate(position[0] - cam[0], position[1] + 0.375 - cam[1], position[2] - cam[2]) * rotY(180.0 - static_cast<double>(yaw)) * rotZ(-static_cast<double>(pitch)) *
                    scaleBy(0.75, 0.75, 0.75) * translate(-0.5, (offset - 8) / 16.0, 0.5) * rotY(90.0) * translate(0.5, 0.5, 0.5) * scaleBy(swell, swell, swell) *
                    translate(-0.5, -0.5, -0.5);
    world.drawHeld(viewProj * pose.toFloat(), vertices);
}

std::array<float, 3> entityLightColor(int sky, int block, float gamma) { return lightMapColor(sky, block, gamma); }

void setGlintOptions(float speed, float strength) { entity_draw::glintState = {speed, strength}; }

void setEntityDarkness(float scale, float blend) {
    g_entitySky.darkness = scale;
    g_entitySky.darknessBlend = blend;
}

void setEntityBossDarkness(float amount) { g_entitySky.boss = amount; }

void setEntitySkyLight(float factor, const std::array<float, 3>& color, const std::array<float, 3>& ambient) {
    g_entitySky.factor = factor;
    g_entitySky.color = color;
    g_entitySky.ambient = ambient;
}

}  // namespace falcon
