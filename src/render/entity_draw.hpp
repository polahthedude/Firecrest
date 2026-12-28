#pragma once

// What the renderers of models have in common (internal to src/render): the shader, the vertex, the affine maps the model parts are posed with, and the walk down a model's parts
// that turns their boxes into triangles in the game's lighting. The player's body and the mobs both draw with it.
#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/enchantments.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace falcon::entity_draw {

// The enchantment glint in the world: the Glint Speed and Strength options (setGlintOptions), the clock it scrolls by (Util.getMillis), and the glint
// picture (textures/misc/<name>.png) with the game's GlintSampler (linear, repeating).
struct GlintState {
    float speed = 0.5f, strength = 0.75f;
};
inline GlintState glintState;
inline double glintMillis() { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
// VIEW_OFFSET_Z_LAYERING: the glint pass is drawn this much nearer the camera, so it passes the depth test over the surface it lies on.
inline constexpr float kGlintZ = 0.99975977f;
inline Texture2D loadGlint(const ResourceManager& resources, const char* name) {
    Texture2D t;
    if (const auto bytes = resources.readBytes(ResourceLocation("minecraft", std::string("textures/misc/") + name + ".png"))) {
        if (auto image = decodePng(*bytes); image && !image->empty()) {
            t = Texture2D(*image, FilterMode::Linear);
            t.bind(0);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        }
    }
    return t;
}

// A trim's greys (textures/<pattern>.png, recoloured from textures/palettes/trim_base.png) in a trim material's colours, darker ones on
// armour of the same material. Null when a pack has none.
inline std::optional<Image> trimRecolored(const ResourceManager& resources, const std::string& pattern, std::string material, const std::string& armour) {
    if (material == armour && (armour == "iron" || armour == "gold" || armour == "diamond" || armour == "netherite" || armour == "copper")) material += "_darker";
    const auto read = [&](const std::string& path) {
        const ResourceLocation from = ResourceLocation::parse(path);
        const auto bytes = resources.readBytes(ResourceLocation(from.ns, "textures/" + from.path + ".png"));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    // A data pack's material names its palette, and the armour it is put on may name another (equipment's trim_overrides).
    std::string palette = "minecraft:trim/" + material;
    if (const auto own = trimMaterial(material.ends_with("_darker") ? material.substr(0, material.size() - 7) : material); own && !own->asset.empty() && !material.ends_with("_darker")) palette = own->asset;
    if (material.find(':') != std::string::npos) {
        const std::string worn = armour == "turtle" ? "turtle_scute" : armour;
        if (const auto text = resources.readText(ResourceLocation("minecraft", "equipment/" + worn + ".json"))) {
            const nlohmann::json j = nlohmann::json::parse(*text, nullptr, false);
            for (const auto& o : j.is_object() ? j.value("trim_overrides", nlohmann::json::array()) : nlohmann::json::array()) {
                if (o.is_object() && o.contains("when") && o["when"].value("material", std::string()) == material) palette = o.value("palette", palette);
            }
        }
    }
    const ResourceLocation at = ResourceLocation::parse(palette);
    auto image = read(pattern);
    const auto from = read("palettes/trim_base");
    const auto colours = resources.readBytes(ResourceLocation(at.ns, "textures/palettes/" + at.path + ".png"));
    const auto to = colours ? decodePng(*colours) : std::nullopt;
    if (!image || !from || !to || from->rgba.size() != to->rgba.size()) return std::nullopt;
    for (std::size_t i = 0; i + 3 < image->rgba.size(); i += 4) {
        for (std::size_t k = 0; k + 3 < from->rgba.size() && image->rgba[i + 3] != 0; k += 4) {
            if (!std::equal(&from->rgba[k], &from->rgba[k] + 3, &image->rgba[i])) continue;
            std::copy(&to->rgba[k], &to->rgba[k] + 3, &image->rgba[i]);
            break;
        }
    }
    return image;
}

// The picture of an armour trim ("coast/gold") for a layer ("humanoid", "humanoid_leggings") on armour of a material.
inline std::optional<Image> trimImage(const ResourceManager& resources, const std::string& layer, const std::string& trim, const std::string& armour) {
    const std::size_t cut = trim.find('/');
    const std::string pattern = trim.substr(0, cut);
    const auto own = trimPattern(pattern);
    const ResourceLocation asset = ResourceLocation::parse(own && !own->asset.empty() ? own->asset : pattern);
    return trimRecolored(resources, asset.ns + ":trims/entity/" + layer + "/" + asset.path, trim.substr(cut + 1), armour);
}

template <class Cache>
const Texture2D* trimTexture(Cache& cache, const ResourceManager& resources, const std::string& layer, const std::string& trim, const std::string& armour) {
    const std::string key = "trim/" + layer + "/" + trim + "/" + armour;
    auto it = cache.find(key);
    if (it == cache.end()) {
        const auto image = trimImage(resources, layer, trim, armour);
        it = cache.emplace(key, image ? std::make_unique<Texture2D>(*image, FilterMode::Nearest) : nullptr).first;
    }
    return it->second.get();
}

// The world's fog this frame (set by WorldRenderer::render): models drawn in the world fade into it as the blocks do, by the render
// distance's haze and by the fog of what the eyes are in (water, lava, blindness, darkness). end 0: none.
struct FogState {
    std::array<float, 3> color{0.0f, 0.0f, 0.0f};
    float start = 0.0f, end = 0.0f, envStart = 0.0f, envEnd = 0.0f;
};
inline FogState fogState;
// Models drawn in a screen (Lighting.Entry.ENTITY_IN_UI): the lights stand before them, not in the world.
inline bool uiLight = false;

inline constexpr float kPi = 3.14159265358979f;
inline constexpr float kDegrees = kPi / 180.0f;

inline constexpr char kVertex[] = R"(// vk: entity.vert
#version 330 core
layout(location = 0) in vec3 aPos;   // relative to the camera
layout(location = 1) in vec2 aUv;    // 0..1 on the 64x64 skin
layout(location = 2) in float aShade;
uniform mat4 uProj;
uniform vec3 uOffset;  // added to every position (the clouds' buffer is kept and moved with this; 0 for everything else)
out vec2 vUv;
out float vShade;
out float vDist;
void main() {
    vec3 p = aPos + uOffset;
    gl_Position = uProj * vec4(p, 1.0);
    vUv = aUv;
    vShade = aShade;
    vDist = length(p);
}
)";

inline constexpr char kFragment[] = R"(// vk: entity.frag
#version 330 core
in vec2 vUv;
in float vShade;
in float vDist;
uniform vec3 uFogColor;
uniform vec4 uFog;    // the haze's start and end, the medium's start and end (an end not past its start: none)
uniform sampler2D uSkin;
uniform vec3 uLight;
uniform vec3 uTint;
uniform float uHurt;  // 1 while the red flash of a hit shows (the game mixes 30% red into what is lit, before the light map)
uniform float uShadeIsAlpha;  // 1: the vertex shade is a see-through amount instead (the rain's fade with distance)
out vec4 frag;
void main() {
    vec4 c = texture(uSkin, vUv);
    if (c.a < 0.1) discard;
    if (uShadeIsAlpha > 0.5) c.a *= vShade;
    vec3 lit = c.rgb * uTint * (uShadeIsAlpha > 0.5 ? 1.0 : vShade);
    lit = mix(vec3(1.0, 0.0, 0.0), lit, 1.0 - 0.3 * uHurt);
    float fog = 0.0;
    if (uFog.y > uFog.x) fog = clamp((vDist - uFog.x) / (uFog.y - uFog.x), 0.0, 1.0);
    if (uFog.w > uFog.z) fog = max(fog, clamp((vDist - uFog.z) / (uFog.w - uFog.z), 0.0, 1.0));
    frag = vec4(mix(lit * uLight, uFogColor, fog), c.a);  // (the picture's alpha: only a blended layer uses it, a slime's jelly)
}
)";

struct Vertex {
    float x, y, z, u, v, shade;
    Vertex() {}  // (left as it is: collect grows a list and then writes all of it; the zeros in between showed in a crowd)
    Vertex(float x_, float y_, float z_, float u_, float v_, float shade_) : x(x_), y(y_), z(z_), u(u_), v(v_), shade(shade_) {}
};

// The armour's glint (armorEntityGlint) over a worn layer's triangles: enchanted_glint_armor at the layer's own uvs (ARMOR_ENTITY_GLINT_TEXTURING,
// scale 0.16), added as its colour squared at glintStrength (GLINT_TRANSPARENCY), unlit, a little nearer the camera (VIEW_OFFSET_Z_LAYERING).
// `draw(list, texture, r, g, b)` is the caller's; its light and hurt uniforms are set back to `light` and `hurt` after.
template <class Draw>
inline void drawArmorGlint(std::vector<Vertex> list, const Texture2D& glint, gl::GLint uLight, gl::GLint uHurt, const std::array<float, 3>& light, float hurt, const Draw& draw) {
    if (glint.id() == 0) return;
    const double millis = glintMillis();
    for (Vertex& v : list) {
        const auto uv = glintUv(v.u, v.v, 0.16f, millis, glintState.speed);
        v = {v.x * kGlintZ, v.y * kGlintZ, v.z * kGlintZ, uv[0], uv[1], 1.0f};
    }
    const float s = std::clamp(glintState.strength, 0.0f, 1.0f);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_COLOR, gl::ONE, gl::ZERO, gl::ONE);
    gl::DepthMask(0);
    gl::Uniform3f(uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt, 0.0f);
    draw(list, glint, s, s, s);
    gl::Uniform3f(uLight, light[0], light[1], light[2]);
    gl::Uniform1f(uHurt, hurt);
    gl::DepthMask(1);
    gl::Disable(gl::BLEND);
}

// The numbers models are posed with. The New 3DS's CPU works out a double's product in twice a float's time and its sine in many times that, and a
// crowd took 5 ms of every frame (2026-12-25); places are relative to the camera, where a float is good to a thousandth of a pixel.
#if defined(__3DS__) || defined(__wii__)
using Real = float;
#else
using Real = double;
#endif
// An affine map p -> M p + t (the same arithmetic as the inventory preview; mul(a, b) applies b first).
struct V3 {
    Real x = 0, y = 0, z = 0;
    constexpr V3() = default;
    template <class X, class Y, class Z> constexpr V3(X x_, Y y_, Z z_) : x(static_cast<Real>(x_)), y(static_cast<Real>(y_)), z(static_cast<Real>(z_)) {}
};
struct Xf {
    Real m[3][3];
    V3 t;
    Xf() : m{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}} {}
    struct Unset {};
    explicit Xf(Unset) {}  // (all of m is written next)
};
inline Xf mul(const Xf& a, const Xf& b) {
    Xf r{Xf::Unset{}};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r.m[i][j] = a.m[i][0] * b.m[0][j] + a.m[i][1] * b.m[1][j] + a.m[i][2] * b.m[2][j];
    }
    r.t = {a.m[0][0] * b.t.x + a.m[0][1] * b.t.y + a.m[0][2] * b.t.z + a.t.x, a.m[1][0] * b.t.x + a.m[1][1] * b.t.y + a.m[1][2] * b.t.z + a.t.y,
           a.m[2][0] * b.t.x + a.m[2][1] * b.t.y + a.m[2][2] * b.t.z + a.t.z};
    return r;
}
inline V3 apply(const Xf& f, V3 p) {
    return {f.m[0][0] * p.x + f.m[0][1] * p.y + f.m[0][2] * p.z + f.t.x, f.m[1][0] * p.x + f.m[1][1] * p.y + f.m[1][2] * p.z + f.t.y,
            f.m[2][0] * p.x + f.m[2][1] * p.y + f.m[2][2] * p.z + f.t.z};
}
inline V3 applyLinear(const Xf& f, V3 p) {
    return {f.m[0][0] * p.x + f.m[0][1] * p.y + f.m[0][2] * p.z, f.m[1][0] * p.x + f.m[1][1] * p.y + f.m[1][2] * p.z, f.m[2][0] * p.x + f.m[2][1] * p.y + f.m[2][2] * p.z};
}
inline Xf translation(V3 t) {
    Xf f;
    f.t = t;
    return f;
}
inline Xf scaling(V3 s) {
    Xf f;
    f.m[0][0] = s.x;
    f.m[1][1] = s.y;
    f.m[2][2] = s.z;
    return f;
}
inline Xf rotX(Real a) {
    Xf f;
    const Real c = std::cos(a), s = std::sin(a);
    f.m[1][1] = c;
    f.m[1][2] = -s;
    f.m[2][1] = s;
    f.m[2][2] = c;
    return f;
}
inline Xf rotY(Real a) {
    Xf f;
    const Real c = std::cos(a), s = std::sin(a);
    f.m[0][0] = c;
    f.m[0][2] = s;
    f.m[2][0] = -s;
    f.m[2][2] = c;
    return f;
}
inline Xf rotZ(Real a) {
    Xf f;
    const Real c = std::cos(a), s = std::sin(a);
    f.m[0][0] = c;
    f.m[0][1] = -s;
    f.m[1][0] = s;
    f.m[1][1] = c;
    return f;
}
// ModelPart.translateAndRotate: the part's offset, then Quaternionf.rotationZYX(z, y, x) (x first), then its scale.
// (The three turns' product Rz * Ry * Rx written out: three matrices and their products for every part of a crowd were a tenth of its time. A turn of 0 costs no sines.)
inline Xf partTransform(const EntityPart& p) {
    const auto turn = [](float angle, Real& s, Real& c) {
        s = 0, c = 1;
        if (angle != 0.0f) s = std::sin(static_cast<Real>(angle)), c = std::cos(static_cast<Real>(angle));
    };
    Real sx, cx, sy, cy, sz, cz;
    turn(p.rotation[0], sx, cx);
    turn(p.rotation[1], sy, cy);
    turn(p.rotation[2], sz, cz);
    const Real kx = static_cast<Real>(p.scale[0]), ky = static_cast<Real>(p.scale[1]), kz = static_cast<Real>(p.scale[2]);
    Xf f{Xf::Unset{}};
    f.m[0][0] = cz * cy * kx, f.m[0][1] = (cz * sy * sx - sz * cx) * ky, f.m[0][2] = (cz * sy * cx + sz * sx) * kz;
    f.m[1][0] = sz * cy * kx, f.m[1][1] = (sz * sy * sx + cz * cx) * ky, f.m[1][2] = (sz * sy * cx - cz * sx) * kz;
    f.m[2][0] = -sy * kx, f.m[2][1] = cy * sx * ky, f.m[2][2] = cy * cx * kz;
    f.t = {p.offset[0] * 0.0625f, p.offset[1] * 0.0625f, p.offset[2] * 0.0625f};
    return f;
}

// A square root for shading. The Wii's CPU has no square root instruction and newlib's works bit by bit (slow enough to show in a
// crowd of mobs): there, the CPU's reciprocal estimate refined three times (about 40 bits, plenty for a shade).
inline Real shadeSqrt(Real x) {
#if defined(__PPC__) || defined(__powerpc__)
    if (!(x > 0.0)) return 0.0;
    double r;
    __asm__("frsqrte %0,%1" : "=f"(r) : "f"(x));
    for (int i = 0; i < 3; ++i) r = r * (1.5 - 0.5 * x * r * r);
    return x * r;
#else
    return std::sqrt(x);
#endif
}

// Mth.rotLerp for radians (ModelPart: HumanoidModel.rotlerpRad): the short way round.
inline float rotlerp(float a, float from, float to) {
    float f = std::fmod(to - from, 2.0f * kPi);
    if (f < -kPi) f += 2.0f * kPi;
    if (f >= kPi) f -= 2.0f * kPi;
    return from + a * f;
}
// The triangles of a part and all in it, `parent` being where its parent stands in the world. Every face is 6 corners in the order 0 1 2, 0 2 3 (kFaces).
inline void collect(const EntityPart& part, const Xf& parent, const std::array<bool, 7>& parts, std::vector<Vertex>& out) {
    using namespace std::string_view_literals;  // (compared by length first: a crowd's parts come here thousands of times a frame)
    const std::string_view name = part.name;
    if (!parts[1] && name == "jacket"sv) return;
    if (!parts[2] && name == "left_sleeve"sv) return;
    if (!parts[3] && name == "right_sleeve"sv) return;
    if (!parts[4] && name == "left_pants"sv) return;
    if (!parts[5] && name == "right_pants"sv) return;
    if (!parts[6] && name == "hat"sv) return;
    const Xf full = mul(parent, partTransform(part));
    constexpr Real k16th = static_cast<Real>(1.0 / 16.0);
    float m[3][3], t[3] = {static_cast<float>(full.t.x), static_cast<float>(full.t.y), static_cast<float>(full.t.z)};  // (from sixteenths of a block)
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) m[i][j] = static_cast<float>(full.m[i][j] * k16th);
    std::size_t at = out.size();
    out.resize(at + part.polygons.size() * 6);
    for (const EntityPolygon& poly : part.polygons) {
        // The game's entity lighting (two lights from above, 0.4 of ambient), with the normal turned like the face, in the world's orientation.
        float shade = 1.0f;
        const V3 n = applyLinear(full, {poly.normal[0], poly.normal[1], poly.normal[2]});
        if (const Real len = shadeSqrt(n.x * n.x + n.y * n.y + n.z * n.z); len > static_cast<Real>(1e-6)) {
            constexpr Real k0 = static_cast<Real>(1.0 / 1.42828568), k1 = static_cast<Real>(1.0 / 1.01980390), kNone = 0, kWhole = 1;
            constexpr Real kSide = static_cast<Real>(0.2), kFront = static_cast<Real>(0.7), kLights = static_cast<Real>(0.6), kAmbient = static_cast<Real>(0.4);
            const Real inv = kWhole / len, x = n.x * inv, y = n.y * inv, z = n.z * inv;
            const Real d0 = std::max(kNone, (uiLight ? y - kSide * x - z : kSide * x + y - kFront * z) * k0);
            const Real d1 = std::max(kNone, (uiLight ? kSide * x + y : y - kSide * x + kFront * z) * k1);
            shade = static_cast<float>(std::min(kWhole, (d0 + d1) * kLights + kAmbient));
        }
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const std::array<float, 5>& c = poly.vertex[i];
            v[i] = {m[0][0] * c[0] + m[0][1] * c[1] + m[0][2] * c[2] + t[0], m[1][0] * c[0] + m[1][1] * c[1] + m[1][2] * c[2] + t[1],
                    m[2][0] * c[0] + m[2][1] * c[1] + m[2][2] * c[2] + t[2], c[3], c[4], shade};
        }
        Vertex* to = &out[at];
        to[0] = v[0], to[1] = v[1], to[2] = v[2], to[3] = v[0], to[4] = v[2], to[5] = v[3];
        at += 6;
    }
    for (const EntityPart& child : part.children) collect(child, full, parts, out);
}
inline void collect(const EntityPart& part, const Xf& parent, const Xf& toWorld, const std::array<bool, 7>& parts, std::vector<Vertex>& out) { collect(part, mul(toWorld, parent), parts, out); }
// Set to 1 by a renderer all of whose draws are such faces: the Wii then sends each as one quad of 4 corners (gx_gl.cpp). The shaders have no such uniform, so it does nothing elsewhere.
inline constexpr char kFaces[] = "uFaces";

}  // namespace falcon::entity_draw
