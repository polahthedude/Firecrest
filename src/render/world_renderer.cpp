#include "falcon/game/game_options.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/util/frame_parts.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/slow_part.hpp"
#include "world_renderer_internal.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_position.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <optional>
#include <string>

namespace falcon {
namespace {

// The world's shaders. The #version line and a few #define lines in front of them are added when they are built (worldShaderSource), so
// the same text serves the variants that are compared with each other: LIGHT_LUT (the light map as a 16 x 16 picture instead of
// arithmetic on every pixel) and FLAT_NORMAL (a face's direction from the vertex instead of from screen derivatives).
constexpr char kWorldVertexBody[] = R"(// vk: world.vert
layout(location = 0) in vec4 aPos;    // x, y, z inside the section (1/1024 block), and u (1/1024 of a texture repeat)
layout(location = 1) in vec2 aExtra;  // v, and the texture layer | the low 4 bits of the sky light << 12 (a signed short: see PackedVertex)
layout(location = 2) in vec4 aColor;  // the tint times the shade, and (as a byte) the top 2 bits of the sky light | the block light << 2
layout(location = 4) in vec4 aSectionOffset;  // when drawing many sections in one call: where the section's corner is and how far it has faded in (one per command)
uniform mat4 uViewProj;
uniform vec3 uOffset;                 // where the section's corner is, relative to the camera (one section per call)
uniform float uInstanced;             // 1: the corner comes from aSectionOffset
uniform float uFade;                  // how far the section has faded in, 0..1 (Chunk Fade)
flat out float vFade;
out vec2 vUv;
flat out float vLayer;
flat out float vFace;
out vec3 vTint;    // the tint colour times the shade of the face's direction (and of its ambient occlusion)
out vec2 vLight;   // sky light, block light: interpolated as levels, turned into a colour per pixel (as the game's light map is)
out vec3 vPos;     // where this is, relative to the camera
out float vDist;
void main() {
    vFace = 0.0;  // (not kept in the vertex: the carried light takes the face from screen derivatives)
    vec3 p = aPos.xyz * (1.0 / 1024.0) + (uInstanced > 0.5 ? aSectionOffset.xyz : uOffset);
    vFade = uInstanced > 0.5 ? aSectionOffset.w : uFade;
    gl_Position = uViewProj * vec4(p, 1.0);
    float extra = aExtra.y < 0.0 ? aExtra.y + 65536.0 : aExtra.y;
    float high = floor(aColor.a * 255.0 + 0.5);
    vUv = vec2(aPos.w, aExtra.x) * (1.0 / 1024.0);
    vLayer = mod(extra, 4096.0);
    vTint = aColor.rgb;
    vLight = vec2(floor(extra / 4096.0) + mod(high, 4.0) * 16.0, floor(high / 4.0)) * (1.0 / 60.0);
    vPos = p;
    vDist = length(p);
}
)";

constexpr char kWorldFragmentBody[] = R"(// vk: world.frag
in vec2 vUv;
flat in float vLayer;
flat in float vFace;
in vec3 vTint;
in vec2 vLight;
in vec3 vPos;
in float vDist;
flat in float vFade;
uniform sampler2DArray uTex;
uniform float uRgss;                  // Texture Filtering RGSS: four samples a pixel
uniform vec4 uFogSky;                 // Improved Fog: the sky's colour overhead (its horizon is uFogColor), and 1 when it is on
uniform vec4 uFogGlow;                // and the sunrise or sunset in it: colour, strength
uniform vec3 uFogSun;                 // towards the sun, level
uniform vec3 uFogColor;
uniform vec2 uFogRange;               // the render distance's fog: start, end (distance from the camera)
uniform vec2 uEnvFog;                 // the fog of the medium the eyes are in (water): start, end; far away when there is none
uniform float uAlphaCut;
uniform float uGamma;                 // the Brightness option, 0..1
// The light the player carries (a torch in the hand): the light level of every block of a 32 x 32 x 32 volume around them, flooded
// round walls like the block light is. uHeldOrigin is the volume's corner relative to the camera; uHeldOn is 0 with nothing held.
uniform sampler3D uHeldLight;
uniform vec3 uHeldOrigin;
uniform float uHeldOn;
uniform sampler2D uLightmap;          // LIGHT_LUT: the light map, sky light across and block light down, one texel per level
// The game's own light map (assets/shaders/core/lightmap.fsh), with the values the overworld has by day:
// ambient black, sky light white at factor 1, block light tinted #FFD88C at factor 1.4 (its flicker averages 0), and
// "notGamma" (which lifts the dark end without changing the hue) mixed in by the Brightness option.
#ifdef LIGHT_LUT
vec3 lightColor(float sky, float blk) {
    // (The texture holds exactly that, per level, and the filter blends the levels between: as the game's own 16 x 16 light map does.)
    return texture(uLightmap, vec2(sky, blk) * (15.0 / 16.0) + vec2(0.5 / 16.0)).rgb;
}
#else
vec3 lightColor(float sky, float blk) {
    float block_brightness = (blk / (4.0 - 3.0 * blk)) * 1.4;
    float sky_brightness = sky / (4.0 - 3.0 * sky);
    float parabolic = (2.0 * blk - 1.0) * (2.0 * blk - 1.0);
    vec3 color = vec3(sky_brightness) + mix(vec3(1.0, 0.84705883, 0.54901963), vec3(1.0), 0.9 * parabolic) * block_brightness;
    color = clamp(color, 0.0, 1.0);
    float m = max(max(color.r, color.g), color.b);
    if (m > 0.0) {
        float inverted = 1.0 - m;
        vec3 notGamma = color * ((1.0 - inverted * inverted * inverted * inverted) / m);
        color = mix(color, notGamma, uGamma);
    }
    return color;
}
#endif
#ifdef FLAT_NORMAL
// East, west, up, down, south, north (the mesher's Face order): the even ones point the positive way.
vec3 faceNormal(int f) {
    float s = (f & 1) == 0 ? 1.0 : -1.0;
    return f < 2 ? vec3(s, 0.0, 0.0) : (f < 4 ? vec3(0.0, s, 0.0) : vec3(0.0, 0.0, s));
}
#endif
out vec4 frag;
// The sky behind this pixel (kSkyFragment's gradient and glow: what the terrain fades into without a seam).
vec3 skyBehind() {
    vec3 d = normalize(vPos);
    vec3 sky = mix(uFogColor, uFogSky.rgb, pow(clamp(d.y, 0.0, 1.0), 0.55));
    float ds = dot(d, uFogSun);
    if (uFogGlow.a > 0.0 && ds > 0.05) {
        vec2 q = vec2(dot(d, cross(vec3(0.0, 1.0, 0.0), uFogSun)), d.y) * (100.0 / ds);
        sky = mix(sky, uFogGlow.rgb, uFogGlow.a * clamp(1.0 - length(q) / 120.0, 0.0, 1.0));
    }
    return sky;
}
void main() {
    vec4 c;
    if (uRgss > 0.5) {  // four points of a turned square inside the pixel, each from a sharper mip level
        vec2 dx = dFdx(vUv), dy = dFdy(vUv);
        c = 0.25 * (textureGrad(uTex, vec3(vUv + 0.125 * dx + 0.375 * dy, vLayer), 0.5 * dx, 0.5 * dy) + textureGrad(uTex, vec3(vUv - 0.125 * dx - 0.375 * dy, vLayer), 0.5 * dx, 0.5 * dy) +
                    textureGrad(uTex, vec3(vUv + 0.375 * dx - 0.125 * dy, vLayer), 0.5 * dx, 0.5 * dy) + textureGrad(uTex, vec3(vUv - 0.375 * dx + 0.125 * dy, vLayer), 0.5 * dx, 0.5 * dy));
    } else {
        c = texture(uTex, vec3(vUv, vLayer));
    }
    if (c.a < uAlphaCut) discard;
    float blockLight = vLight.y;
    if (uHeldOn > 0.5) {
        // The light a face receives is the light of the cell in FRONT of it: step half a block out along the face's normal (known from the
        // mesher, or else from the screen derivatives; turned towards the viewer) and read the volume there.
#ifdef FLAT_NORMAL
        vec3 n = vFace > 0.5 ? faceNormal(int(vFace + 0.5) - 1) : normalize(cross(dFdx(vPos), dFdy(vPos)));
#else
        vec3 n = normalize(cross(dFdx(vPos), dFdy(vPos)));
#endif
        if (dot(n, vPos) > 0.0) n = -n;
        blockLight = max(blockLight, texture(uHeldLight, (vPos + n * 0.5 - uHeldOrigin) * (1.0 / 32.0)).r);
    }
    // The game's fog is the larger of the render distance's and the medium's (water's: it starts at the eyes and ends 24 to 96 blocks on).
    float haze = clamp((vDist - uFogRange.x) / (uFogRange.y - uFogRange.x), 0.0, 1.0), medium = clamp((vDist - uEnvFog.x) / (uEnvFog.y - uEnvFog.x), 0.0, 1.0);
    vec3 behind = uFogColor, target = uFogColor;
    if (uFogSky.a > 0.5) {  // (terrain.fsh: the medium's own colour until it hides nearly all, the sky's from there on)
        behind = skyBehind();
        target = mix(uFogColor, behind, max(smoothstep(0.9, 1.0, medium), haze));
    }
    vec3 fogged = mix(c.rgb * (vTint * lightColor(vLight.x, blockLight)), target, max(haze, medium));
    frag = vec4(mix(behind, fogged, vFade), c.a);
}
)";

std::string worldShaderSource(const char* body) {
    std::string source = "#version 330 core\n";
    if (!optionOff("FALCON_NO_LIGHTLUT")) source += "#define LIGHT_LUT\n";
    if (!optionOff("FALCON_NO_FLATNORMAL")) source += "#define FLAT_NORMAL\n";
    source += body;
    return source;
}

constexpr char kSkyVertex[] = R"(// vk: sky.vert
#version 330 core
out vec2 vNdc;
void main() {
    vec2 p = vec2(float((gl_VertexID << 1) & 2), float(gl_VertexID & 2));
    vNdc = p * 2.0 - 1.0;
    gl_Position = vec4(vNdc, 1.0, 1.0);
}
)";

constexpr char kSkyFragment[] = R"(// vk: sky.frag
#version 330 core
in vec2 vNdc;
uniform vec3 uForward;
uniform vec3 uRight;
uniform vec3 uUp;
uniform vec2 uTan;
uniform vec3 uHorizon;
uniform vec3 uZenith;
uniform vec3 uSunDir;                  // towards the sun, the moon is opposite; (0, 0, 0): neither
uniform vec2 uAngle;                   // sin and cos of the sun's angle: the stars turn with it
uniform float uStars;                  // how bright the stars are, 0..1
uniform vec4 uGlow;                    // the sunrise or sunset at the horizon: colour, strength
uniform float uMoon;                   // phase: 0 full ... 4 new
uniform sampler2D uCelestial;          // the sun (slot 0) and the moon's eight faces (slots 1..8, by phase), 32 x 32 each, one under another
uniform float uEnd;                   // 1 in the End: its picture replaces the gradient
uniform sampler2D uEndSky;            // the End's sky picture (end_sky.png), on unit 1
uniform vec3 uFlashX;                 // the End's flash (end_flash.png, on unit 3): its square's axes, and how bright it is (0: none)
uniform vec3 uFlashZ;
uniform float uFlash;
uniform sampler2D uEndFlash;
out vec4 frag;
float hash13(vec3 p) {
    p = fract(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return fract((p.x + p.y) * p.z);
}
void main() {
    vec3 d = normalize(uForward + uRight * (vNdc.x * uTan.x) + uUp * (vNdc.y * uTan.y));
    float t = clamp(d.y, 0.0, 1.0);
    vec3 color = mix(uHorizon, uZenith, pow(t, 0.55));
    if (uEnd > 0.5) {  // SkyRenderer.renderEndSky: end_sky.png on the six faces of a cube 200 across, 16 copies a face, times 0x282828
        vec3 a = abs(d);
        vec3 p = d / max(a.x, max(a.y, a.z)) * 100.0;  // where the view ray meets the cube
        vec2 uv;
        if (a.y >= a.x && a.y >= a.z) uv = vec2(p.x, d.y > 0.0 ? -p.z : p.z);
        else if (a.z >= a.x) uv = vec2(p.x, d.z < 0.0 ? -p.y : p.y);
        else uv = vec2(d.x > 0.0 ? p.y : -p.y, p.z);
        color = textureLod(uEndSky, fract(uv * 0.08), 0.0).rgb * 0.157;
    }
    if (uFlash > 0.0) {  // SkyRenderer.renderEndFlash: a square 120 across, 100 blocks off, added by its alpha
        float toFlash = dot(d, cross(uFlashZ, uFlashX));
        if (toFlash > 0.0) {
            vec2 q = vec2(dot(d, uFlashX), dot(d, uFlashZ)) * (100.0 / toFlash) / 60.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                vec4 t = textureLod(uEndFlash, q * 0.5 + 0.5, 0.0);
                color += t.rgb * t.a * uFlash;
            }
        }
    }
    // The stars turn with the sun round the east-west line.
    if (uStars > 0.0 && d.y > -0.02) {
        vec3 dr = vec3(d.x * uAngle.y + d.y * uAngle.x, -d.x * uAngle.x + d.y * uAngle.y, d.z);
        vec3 cell = floor(dr * 160.0);
        float h = hash13(cell);
        if (h > 0.9955) color += vec3(clamp(uStars * 2.0 * (0.7 + 0.3 * fract(h * 531.0)), 0.0, 1.0));
    }
    float sunLength = length(uSunDir);
    if (sunLength > 0.5) {  // (no sun or moon where there is no day: under water, in the Nether)
        // The glow of the sunrise or the sunset: a disc 120 blocks across seen 100 blocks off, standing on the horizon towards the sun, fading out from its middle.
        vec3 hs = vec3(uSunDir.x, 0.0, uSunDir.z);
        float hl = length(hs);
        if (uGlow.a > 0.0 && hl > 1.0e-4) {
            vec3 s = hs / hl;
            float ds = dot(d, s);
            if (ds > 0.05) {
                vec3 p = cross(vec3(0.0, 1.0, 0.0), s);
                vec2 q = vec2(dot(d, p), d.y) * (100.0 / ds);
                float k = clamp(1.0 - length(q) / 120.0, 0.0, 1.0);
                color = mix(color, uGlow.rgb, uGlow.a * k);
            }
        }
        // The sun and the moon are the game's own pictures (SkyRenderer): a square in the sky a hundred blocks off, the sun 60 blocks wide (it spans -30..30), the moon 40 wide with the
        // face of its phase, each added to the sky by its alpha (the game's OVERLAY blend). The squares lie across the east-west turn of the sky: their x axis is world z, their z axis
        // is x cross y with y towards the body, and the moon's picture is turned half round (so is its uv).
        vec3 across = vec3(0.0, 0.0, 1.0);
        float toSun = dot(d, uSunDir);
        if (toSun > 0.0) {
            vec2 q = vec2(dot(d, across), dot(d, cross(across, uSunDir))) * (100.0 / toSun) / 30.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                vec4 t = textureLod(uCelestial, vec2(q.x * 0.5 + 0.5, (q.y * 0.5 + 0.5) / 9.0), 0.0);  // (inside an if: no derivatives wanted)
                color += t.rgb * t.a;
            }
        }
        float toMoon = -toSun;
        if (toMoon > 0.0) {
            vec2 q = vec2(dot(d, across), dot(d, cross(across, -uSunDir))) * (100.0 / toMoon) / 20.0;
            if (abs(q.x) < 1.0 && abs(q.y) < 1.0) {
                vec4 t = textureLod(uCelestial, vec2(0.5 - q.x * 0.5, (0.5 - q.y * 0.5 + 1.0 + uMoon) / 9.0), 0.0);
                color += t.rgb * t.a;
            }
        }
    }
    frag = vec4(color, 1.0);
}
)";

constexpr char kLineVertex[] = R"(// vk: lines.vert
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec4 aColor;
uniform mat4 uViewProj;
out vec4 vColor;
void main() {
    gl_Position = uViewProj * vec4(aPos, 1.0);
    vColor = aColor;
}
)";

constexpr char kLineFragment[] = R"(// vk: lines.frag
#version 330 core
in vec4 vColor;
out vec4 frag;
void main() { frag = vColor; }
)";

// The cracks of a block being dug: the picture alone, multiplied into what is already there by the blend (see drawBreakOverlay).
constexpr char kCrackVertex[] = R"(// vk: cracks.vert
#version 330 core
layout(location = 0) in vec3 aPos;
layout(location = 1) in vec2 aUv;
uniform mat4 uViewProj;
out vec2 vUv;
void main() { vUv = aUv; gl_Position = uViewProj * vec4(aPos, 1.0); }
)";

constexpr char kCrackFragment[] = R"(// vk: cracks.frag
#version 330 core
in vec2 vUv;
uniform sampler2D uTex;
out vec4 frag;
void main() {
    vec4 c = texture(uTex, vUv);
    if (c.a < 0.01) discard;
    frag = c;
}
)";

struct Offset {
    int dx, dz, d2;
};
// Every (dx, dz) within 48 chunks, nearest first.
const std::vector<Offset>& offsetsByDistance() {
    static const std::vector<Offset> offsets = [] {
        std::vector<Offset> all;
        constexpr int kMax = 48;
        for (int dz = -kMax; dz <= kMax; ++dz) {
            for (int dx = -kMax; dx <= kMax; ++dx) {
                if (dx * dx + dz * dz <= kMax * kMax) all.push_back({dx, dz, dx * dx + dz * dz});
            }
        }
        std::sort(all.begin(), all.end(), [](const Offset& a, const Offset& b) { return a.d2 < b.d2; });
        return all;
    }();
    return offsets;
}

}  // namespace

namespace {

// The sun and the eight faces of the moon (the game's own pictures, environment/celestial/sun.png and moon/*.png), one under another in a texture: slot 0 the sun, slot 1 + the phase
// the moon (0 full, then waning gibbous, third quarter, waning crescent, new, waxing crescent, first quarter, waxing gibbous). A picture that is missing leaves its slot clear.
Texture2D makeCelestialAtlas(const ResourceManager& resources) {
    static constexpr const char* kMoonFaces[8] = {"full_moon", "waning_gibbous", "third_quarter", "waning_crescent", "new_moon", "waxing_crescent", "first_quarter", "waxing_gibbous"};
    const auto load = [&](const std::string& path) -> std::optional<Image> {
        const auto bytes = resources.readBytes(ResourceLocation("minecraft", path));
        return bytes ? decodePng(*bytes) : std::nullopt;
    };
    std::vector<std::optional<Image>> pictures;
    pictures.push_back(load("textures/environment/celestial/sun.png"));
    for (const char* face : kMoonFaces) pictures.push_back(load(std::string("textures/environment/celestial/moon/") + face + ".png"));
    const int size = pictures[0] ? std::max(1, pictures[0]->width) : 32;
    Image atlas;
    atlas.width = size;
    atlas.height = size * 9;
    atlas.rgba.assign(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 9u * 4u, 0);
    for (std::size_t slot = 0; slot < pictures.size(); ++slot) {
        if (!pictures[slot] || pictures[slot]->width != size || pictures[slot]->height != size) continue;
        std::copy(pictures[slot]->rgba.begin(), pictures[slot]->rgba.end(), atlas.rgba.begin() + static_cast<std::ptrdiff_t>(slot * static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4u));
    }
    return Texture2D(atlas, FilterMode::Nearest);
}

Texture2D makeEndSkyTexture(const ResourceManager& resources, const char* path) {
    const auto bytes = resources.readBytes(ResourceLocation("minecraft", path));
    const auto image = bytes ? decodePng(*bytes) : std::nullopt;
    return image ? Texture2D(*image, FilterMode::Nearest) : Texture2D();
}

}  // namespace

// FALCON_LOW_MEM's mesh buffer, in vertices: where it starts (6 MB: render distance 3 keeps up to ~5 MB of meshes, and growing on the Wii
// needs the old and the new buffer at once, which is not there in play), and the steps it grows and shrinks by (1 MB). (16-byte vertices)
constexpr std::size_t kLowMemArena = 384u * 1024u;
constexpr std::size_t kLowMemArenaStep = 64u * 1024u;

// The biggest piece the heap still has, to 64 KB (for the log).
std::size_t largestHole() {
    std::size_t least = 0, most = 4u << 20;
    while (most - least > 64 * 1024) {
        const std::size_t half = (least + most) / 2;
        void* volatile p = std::malloc(half);
        (p != nullptr ? least : most) = half;
        std::free(p);
    }
    return least;
}

// Whether `vertices` fit in one piece with another hole of `hole` left. Asked of malloc, which only says no: finding out by an allocation that
// throws was 183 of the 188 failed ones in 19 minutes on Ty's Wii at render distance 6.
bool roomFor(std::size_t vertices, std::size_t hole) {
    void* volatile a = std::malloc(vertices * sizeof(PackedVertex));  // (volatile: the compiler drops a malloc that is only freed)
    void* volatile b = a != nullptr ? std::malloc(hole * sizeof(PackedVertex)) : nullptr;
    const bool both = b != nullptr;
    std::free(b);
    std::free(a);
    return both;
}

void WorldRenderer::reloadSkyPictures() {
    celestial_ = makeCelestialAtlas(models_.resources());
    endSky_ = makeEndSkyTexture(models_.resources(), "textures/environment/end_sky.png");
    endFlash_ = makeEndSkyTexture(models_.resources(), "textures/environment/celestial/end_flash.png");
}

WorldRenderer::WorldRenderer(BlockModels& models, std::int64_t seed, TerrainStyle style, unsigned workerThreads,
                             std::shared_ptr<const worldgen::OverworldGenerator> overworld, const FlatSettings* flat, std::shared_ptr<const BiomeGrid> flatBiomes)
    : models_(models),
      generator_(seed, style, flat, std::move(flatBiomes)),
      overworld_(std::move(overworld)),
      decorator_(overworld_ ? std::make_shared<Decorator>(*overworld_, models.registry(), seed) : nullptr),
      world_("world", worldShaderSource(kWorldVertexBody).c_str(), worldShaderSource(kWorldFragmentBody).c_str()),
      sky_("sky", kSkyVertex, kSkyFragment),
      lines_("lines", kLineVertex, kLineFragment),
      cracks_("cracks", kCrackVertex, kCrackFragment),
      pool_(workerThreads),
      meshPool_(lowMemory_ ? std::make_unique<PriorityPool>(1, true) : nullptr) {
    setGroundFirst(true);
    uViewProj_ = world_.uniform("uViewProj");
    uOffset_ = world_.uniform("uOffset");
    uFogColor_ = world_.uniform("uFogColor");
    uFogRange_ = world_.uniform("uFogRange");
    uAlphaCut_ = world_.uniform("uAlphaCut");
    uGamma_ = world_.uniform("uGamma");
    uFade_ = world_.uniform("uFade");
    uRgss_ = world_.uniform("uRgss");
    uFogSky_ = world_.uniform("uFogSky");
    uFogGlow_ = world_.uniform("uFogGlow");
    uFogSun_ = world_.uniform("uFogSun");
    world_.use();
    gl::Uniform1f(uFade_, 1.0f);  // (what else is drawn with this program is there at once)
    uTex_ = world_.uniform("uTex");
    uEnvFog_ = world_.uniform("uEnvFog");
    uHeldLight_ = world_.uniform("uHeldLight");
    uHeldOrigin_ = world_.uniform("uHeldOrigin");
    uHeldOn_ = world_.uniform("uHeldOn");
    uInstanced_ = world_.uniform("uInstanced");
    uLightmap_ = world_.uniform("uLightmap");
    skyForward_ = sky_.uniform("uForward");
    skyRight_ = sky_.uniform("uRight");
    skyUp_ = sky_.uniform("uUp");
    skyTan_ = sky_.uniform("uTan");
    skyHorizon_ = sky_.uniform("uHorizon");
    skyZenith_ = sky_.uniform("uZenith");
    skySunDir_ = sky_.uniform("uSunDir");
    skyAngle_ = sky_.uniform("uAngle");
    skyStars_ = sky_.uniform("uStars");
    skyGlow_ = sky_.uniform("uGlow");
    skyMoon_ = sky_.uniform("uMoon");
    skyCelestial_ = sky_.uniform("uCelestial");
    skyEnd_ = sky_.uniform("uEnd");
    skyEndSky_ = sky_.uniform("uEndSky");
    skyFlashX_ = sky_.uniform("uFlashX");
    skyFlashZ_ = sky_.uniform("uFlashZ");
    skyFlash_ = sky_.uniform("uFlash");
    skyEndFlash_ = sky_.uniform("uEndFlash");
    reloadSkyPictures();
    lineViewProj_ = lines_.uniform("uViewProj");
    crackViewProj_ = cracks_.uniform("uViewProj");
    crackTex_ = cracks_.uniform("uTex");

    // The one index list every section shares: quad n is vertices 4n..4n+3, drawn as two triangles.
    std::vector<std::uint32_t> indices;
    indices.reserve(kMaxQuadsPerSection * 6);
    for (std::uint32_t q = 0; q < kMaxQuadsPerSection; ++q) {
        const std::uint32_t v = q * 4;
        for (const std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(v + i);
    }
    gl::GenBuffers(1, &indexBuffer_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
    // (A section's own VAO remembers this buffer, so bind it with a throwaway VAO active.)
    gl::GenVertexArrays(1, &emptyVao_);
    gl::BindVertexArray(emptyVao_);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
    gl::BufferData(gl::ELEMENT_ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(indices.size() * sizeof(std::uint32_t)), indices.data(), gl::STATIC_DRAW);
    gl::BindVertexArray(0);

    // The shared vertex arena: one buffer, one vertex array. Start at 8M vertices (160 MB) so low and medium render distances
    // never have to grow it (growing copies the whole buffer, a brief stall); high ones grow a few times during the first load.
    if (lowMemory_) leafDetail_ = leafDetailMargin_ = 1;
    if (const char* v = std::getenv("FALCON_LEAF_DETAIL")) leafDetail_ = std::atoi(v);
    arenaCapacity_ = lowMemory_ ? 0 : 8u * 1024u * 1024u;  // (FALCON_LOW_MEM: reserveMeshes, or the first update, makes it)
    gl::GenBuffers(1, &arenaBuffer_);
    gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(arenaCapacity_ * sizeof(PackedVertex)), nullptr, gl::DYNAMIC_DRAW);
    gl::GenVertexArrays(1, &arenaVao_);
    setupArenaVao();

    gl::GenVertexArrays(1, &lineVao_);
    gl::GenBuffers(1, &lineVbo_);
    gl::BindVertexArray(lineVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, lineVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, 7 * sizeof(float), nullptr);  // (a position, then the colour: the outline is black, the debug lines are not)
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 4, gl::FLOAT, 0, 7 * sizeof(float), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::BindVertexArray(0);

    gl::GenVertexArrays(1, &crackVao_);
    gl::GenBuffers(1, &crackVbo_);
    gl::BindVertexArray(crackVao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, crackVbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, 5 * sizeof(float), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, 5 * sizeof(float), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::BindVertexArray(0);

    // The light the player carries: a 32 x 32 x 32 volume of light levels, one byte (level * 17) per block.
    heldLightVolume_.assign(static_cast<std::size_t>(kHeldLightSize) * kHeldLightSize * kHeldLightSize, 0);
    gl::GenTextures(1, &heldLightTex_);
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_3D, heldLightTex_);
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_3D, gl::TEXTURE_WRAP_R, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexImage3D(gl::TEXTURE_3D, 0, static_cast<gl::GLint>(gl::R8), kHeldLightSize, kHeldLightSize, kHeldLightSize, 0, gl::RED, gl::UNSIGNED_BYTE,
                   heldLightVolume_.data());
    gl::ActiveTexture(gl::TEXTURE0);

    gl::GenQueries(3, queries_);

    // The light map as a picture (texture unit 2): sky light across, block light down.
    gl::GenTextures(1, &lightmapTex_);
    gl::ActiveTexture(gl::TEXTURE0 + 2);
    gl::BindTexture(gl::TEXTURE_2D, lightmapTex_);
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MIN_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_MAG_FILTER, static_cast<gl::GLint>(gl::LINEAR));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::CLAMP_TO_EDGE));
    gl::ActiveTexture(gl::TEXTURE0);
    updateLightmap();

    // The grid of sections for occlusion culling (everything unknown, so open), and the buffers for drawing many sections in one call.
    const std::size_t cells = static_cast<std::size_t>(gridSize_) * static_cast<std::size_t>(gridSize_) * kSectionCount;
    gridSection_.assign(cells, nullptr);
    gridVisibility_.assign(cells, kVisibilityOpen);
    gridStamp_.assign(cells, 0);
    useOcclusion_ = !optionOff("FALCON_NO_OCCLUSION");
    useMultiDraw_ = gl::multiDrawIndirectAvailable();
    if (useMultiDraw_) {
        gl::GenBuffers(1, &commandBuffer_);
        gl::GenBuffers(1, &offsetBuffer_);
        gl::GenVertexArrays(1, &arenaVaoInstanced_);
        setupArenaVao();  // (both vertex arrays)
    }
    falcon::log::line("world drawing: %s, %s, light map %s, face directions %s\n", useMultiDraw_ ? "multi-draw (one call per pass)" : "one draw per section",
                useOcclusion_ ? "occlusion culling" : "frustum culling only", optionOff("FALCON_NO_LIGHTLUT") ? "per pixel" : "from a 16x16 picture",
                optionOff("FALCON_NO_FLATNORMAL") ? "from screen derivatives" : "from the mesh");
}

WorldRenderer::~WorldRenderer() {
    if (lightmapTex_ != 0) gl::DeleteTextures(1, &lightmapTex_);
    if (commandBuffer_ != 0) gl::DeleteBuffers(1, &commandBuffer_);
    if (offsetBuffer_ != 0) gl::DeleteBuffers(1, &offsetBuffer_);
    if (arenaVaoInstanced_ != 0) gl::DeleteVertexArrays(1, &arenaVaoInstanced_);
    if (heldLightTex_ != 0) gl::DeleteTextures(1, &heldLightTex_);
    // The workers must be gone before anything they use is destroyed: pool_ is the last member, so it is destroyed
    // first, but be explicit that queued work is dropped.
    pool_.clear();
    if (meshPool_) meshPool_->clear();
    for (auto& [key, section] : sections_) destroySection(section);  // (and the pages with them)
    gl::DeleteBuffers(1, &arenaBuffer_);
    if (stagingBuffer_ != 0) gl::DeleteBuffers(1, &stagingBuffer_);
    if (sortedBuffer_ != 0) gl::DeleteBuffers(1, &sortedBuffer_);
    gl::DeleteVertexArrays(1, &arenaVao_);
    gl::DeleteBuffers(1, &indexBuffer_);
    gl::DeleteVertexArrays(1, &emptyVao_);
    gl::DeleteVertexArrays(1, &lineVao_);
    gl::DeleteBuffers(1, &lineVbo_);
    gl::DeleteBuffers(1, &crackVbo_);
    gl::DeleteVertexArrays(1, &crackVao_);
    if (heldVao_ != 0) gl::DeleteVertexArrays(1, &heldVao_);
    if (heldVbo_ != 0) gl::DeleteBuffers(1, &heldVbo_);
    for (auto& [key, kept] : keptHeld_) gl::DeleteVertexArrays(1, &kept.vao), gl::DeleteBuffers(1, &kept.vbo);
    gl::DeleteQueries(3, queries_);
}

// The attribute layout of a MeshVertex, pointing at whatever arena buffer is bound. Re-run after the arena grows.
void WorldRenderer::setupArenaVao() {
    const auto layout = [&](gl::GLuint vao, bool instanced) {
        gl::BindVertexArray(vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
        gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
        bindVertexLayout();
        if (instanced) {
            // The section's place, one per command (its base instance picks it): a four-float attribute (the fade last) that advances per instance.
            gl::BindBuffer(gl::ARRAY_BUFFER, offsetBuffer_);
            gl::EnableVertexAttribArray(4);
            gl::VertexAttribPointer(4, 4, gl::FLOAT, 0, 4 * sizeof(float), nullptr);
            gl::VertexAttribDivisor(4, 1);
        }
        gl::BindVertexArray(0);
    };
    layout(arenaVao_, false);
    if (arenaVaoInstanced_ != 0) layout(arenaVaoInstanced_, true);
}

// Packs the live sections to the front of the arena (into a fresh buffer of the same size), reclaiming the dead space left by
// sections that were removed or re-meshed smaller.
std::uint32_t WorldRenderer::packInPlace(std::uint16_t page) {
    const FramePart part(FramePart::kPack);
    std::vector<GpuSection*> live;
    for (auto& [key, section] : sections_) {
        if (section.arenaVerts > 0 && section.page == page) live.push_back(&section);
    }
    std::sort(live.begin(), live.end(), [](const GpuSection* a, const GpuSection* b) { return a->arenaBase < b->arenaBase; });
    gl::BindBuffer(gl::COPY_READ_BUFFER, bufferOf(page));
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, bufferOf(page));
    std::uint32_t at = 0;
    for (GpuSection* s : live) {
        moveDown(s->arenaBase, at, s->arenaVerts);
        s->arenaBase = at;
        at += s->arenaVerts;
    }
    return at;
}

// (FALCON_LOW_MEM) Closes the arena's holes a section at a time, so that it seldom has to be packed at once, which stopped a real Wii for 85 to 108 ms.
void WorldRenderer::arenaTidy() {
    if (!lowMemory_ || useMultiDraw_ || arenaFree_.count() == 0 || arenaDead_ * 16 < arenaCapacity_ || arenaUsed_ * 4 < arenaCapacity_ * 3) return;
    GpuSection *last = nullptr, *after = nullptr;  // the last section, and the one behind the first hole
    const std::uint32_t hole = arenaFree_.firstAt(), size = arenaFree_.firstSize();
    for (auto& [key, section] : sections_) {
        if (section.arenaVerts == 0 || section.page != 0) continue;
        if (last == nullptr || section.arenaBase > last->arenaBase) last = &section;
        if (section.arenaBase == hole + size) after = &section;
    }
    if (last == nullptr) return;
    gl::BindBuffer(gl::COPY_READ_BUFFER, arenaBuffer_);
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, arenaBuffer_);
    const std::uint32_t verts = last->arenaVerts;
    if (const auto at = arenaFree_.take(verts); at && *at < last->arenaBase) {  // the last one fits in a hole: the used part gets shorter
        const std::uint32_t from = last->arenaBase;
        moveDown(from, *at, verts);
        last->arenaBase = *at;
        arenaDead_ -= verts;
        arenaFree(0, from, verts);
        return;
    } else if (at) {
        arenaFree_.give(*at, verts);
    }
    if (after == nullptr) return;
    moveDown(after->arenaBase, hole, after->arenaVerts);
    after->arenaBase = hole;
    arenaFree_.slideFirst(after->arenaVerts);
    const std::uint32_t end = arenaFree_.takeLast(static_cast<std::uint32_t>(arenaUsed_));
    arenaUsed_ -= end, arenaDead_ -= end;
}

void WorldRenderer::arenaCompact(std::size_t newCapacity) {
    if (newCapacity == 0) newCapacity = arenaCapacity_;
    std::vector<GpuSection*> live;
    live.reserve(sections_.size());
    for (auto& [key, section] : sections_) {
        if (section.arenaVerts > 0 && section.page == 0) live.push_back(&section);
    }
    std::sort(live.begin(), live.end(), [](const GpuSection* a, const GpuSection* b) { return a->arenaBase < b->arenaBase; });
    gl::GLuint packed = 0;
    if (lowMemory_ && newCapacity != arenaCapacity_) {  // a smaller buffer beside the old one: when that does not fit, pack in place instead
        gl::GenBuffers(1, &packed);
        g_allocMayFail = true;
        try {
            gl::BindBuffer(gl::COPY_WRITE_BUFFER, packed);
            gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(PackedVertex)), nullptr, gl::DYNAMIC_DRAW);
        } catch (const std::bad_alloc&) {  // (it was fatal: a cave's meshes had filled the heap, and the shrink as the player moved on threw)
            gl::DeleteBuffers(1, &packed);
            packed = 0;
            newCapacity = arenaCapacity_;
        }
        g_allocMayFail = false;
    }
    if (lowMemory_ && newCapacity == arenaCapacity_) {
        arenaFree_.clear();
        arenaUsed_ = packInPlace(0);  // (no second buffer: on the Wii one of a few MB is often not there in one piece, and the game ran out)
        arenaDead_ = 0;
        return;
    }
    if (packed == 0) {
        gl::GenBuffers(1, &packed);
        gl::BindBuffer(gl::COPY_WRITE_BUFFER, packed);
        gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(PackedVertex)), nullptr, gl::DYNAMIC_DRAW);
    }
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, packed);
    arenaCapacity_ = newCapacity;
    gl::BindBuffer(gl::COPY_READ_BUFFER, arenaBuffer_);
    std::uint32_t at = 0;
    for (GpuSection* s : live) {
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, static_cast<gl::GLintptr>(s->arenaBase) * sizeof(PackedVertex),
                              static_cast<gl::GLintptr>(at) * sizeof(PackedVertex), static_cast<gl::GLsizeiptr>(s->arenaVerts) * sizeof(PackedVertex));
        s->arenaBase = at;
        at += s->arenaVerts;
    }
    gl::DeleteBuffers(1, &arenaBuffer_);
    arenaBuffer_ = packed;
    arenaUsed_ = at;
    arenaDead_ = 0;
    arenaFree_.clear();
    setupArenaVao();  // the VAO must point at the new buffer
}

// Gives the memory of the buffer back when the world got much smaller (a lower render distance, or the player moved on): the driver
// keeps the whole buffer in system memory as well, so a buffer that stays at its largest size keeps all that RAM for nothing.
void WorldRenderer::arenaMaybeShrink() {
    const std::size_t kStep = lowMemory_ ? kLowMemArenaStep : 2u * 1024u * 1024u;  // vertices: 32 MB (1 MB with FALCON_LOW_MEM)
    const std::size_t kMinimum = lowMemory_ ? std::max(kLowMemArena, arenaFloor_) : 8u * 1024u * 1024u;
    if (arenaCapacity_ <= kMinimum || arenaUsed_ < arenaDead_) return;
    const std::size_t live = arenaUsed_ - arenaDead_;
    if (live * 2 > arenaCapacity_) return;  // still more than half full: leave it
    std::size_t target = (live + live / 4 + kStep - 1) / kStep * kStep;  // a quarter of room to grow into
    target = std::max(target, kMinimum);
    if (target >= arenaCapacity_) return;
    falcon::log::line("mesh buffer shrunk from %zu MB to %zu MB (%zu MB of meshes in use)\n", arenaCapacity_ * sizeof(PackedVertex) >> 20, target * sizeof(PackedVertex) >> 20,
                live * sizeof(PackedVertex) >> 20);
    arenaCompact(target);
}

bool WorldRenderer::arenaGrow(std::size_t needed) {
    // A quarter more each time (and at least what is needed, in steps of 32 MB), not twice as much: the buffer is a big part of the
    // game's memory and a doubled one is half empty.
    const std::size_t kStep = lowMemory_ ? kLowMemArenaStep : 2u * 1024u * 1024u;
    std::size_t newCapacity = std::max<std::size_t>(arenaCapacity_ + arenaCapacity_ / 4, arenaUsed_ + needed);
    newCapacity = (newCapacity + kStep - 1) / kStep * kStep;
    gl::GLuint bigger = 0;
    gl::GenBuffers(1, &bigger);
    g_allocMayFail = true;
    try {  // (the Wii's buffers are its own memory: the old and the new one at once may not fit)
        gl::BindBuffer(gl::COPY_WRITE_BUFFER, bigger);
        gl::BufferData(gl::COPY_WRITE_BUFFER, static_cast<gl::GLsizeiptr>(newCapacity * sizeof(PackedVertex)), nullptr, gl::DYNAMIC_DRAW);
        gl::BindBuffer(gl::COPY_READ_BUFFER, arenaBuffer_);
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, 0, 0, static_cast<gl::GLsizeiptr>(arenaUsed_ * sizeof(PackedVertex)));
    } catch (const std::bad_alloc&) {
        g_allocMayFail = false;
        gl::DeleteBuffers(1, &bigger);
        return false;
    }
    g_allocMayFail = false;
    gl::DeleteBuffers(1, &arenaBuffer_);
    arenaBuffer_ = bigger;
    arenaCapacity_ = newCapacity;
    setupArenaVao();
    return true;
}

// A bump allocator with compaction: sections are placed at the end; freed space is reclaimed in bulk when enough has piled up.
std::uint32_t WorldRenderer::arenaAllocate(std::uint32_t verts, std::uint16_t& page) {
    page = 0;
    if (lowMemory_ && !useMultiDraw_) {
        // A hole or the end of the arena or of a page; else one made by moving a little; else a new page; else by moving more.
        if (const std::uint32_t at = placeFor(verts, page); at != kNoArenaRoom) return at;
        if (closing_ != 0 && !closingForRoom_) {  // (the page being folded is wanted after all; also, a new page could take its place in the list)
            closing_ = 0;
            noFoldUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            if (const std::uint32_t at = placeFor(verts, page); at != kNoArenaRoom) return at;
        }
        if (makeHole(verts, kLowMemArenaStep / 4) || newPage(verts) || makeHole(verts, kLowMemArenaStep)) return placeFor(verts, page);
        return kNoArenaRoom;
    }
    if (lowMemory_) {
        if (const auto at = arenaFree_.take(verts)) {
            arenaDead_ -= verts;
            return *at;
        }
    }
    if (arenaUsed_ + verts > arenaCapacity_) {
        // Reclaim dead space first if there is a worthwhile amount; only grow if that is still not enough.
        // (FALCON_LOW_MEM: whenever packing makes room: it happens in place there, and growing needs a second buffer the Wii may not have)
        if (arenaDead_ * 3 > arenaCapacity_ || (lowMemory_ && arenaUsed_ - arenaDead_ + verts <= arenaCapacity_)) arenaCompact();
        // (FALCON_LOW_MEM: a grow that failed is not tried again for 10 s; each try asks for one block bigger than the buffer)
        static std::chrono::steady_clock::time_point noGrowUntil{};
        const bool mayGrow = !lowMemory_ || std::chrono::steady_clock::now() >= noGrowUntil;
        if (arenaUsed_ + verts > arenaCapacity_ && (!mayGrow || !arenaGrow(verts))) {
            if (mayGrow && lowMemory_) noGrowUntil = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            static int told = 0;
            if (told++ % 50 == 0) {
                std::size_t live = 0;
                for (const auto& [key, section] : sections_) live += section.arenaVerts;
                falcon::log::line("mesh buffer full: %zu K vertices, %zu used, %zu dead, %zu live in %zu sections, %u wanted; meshes %zu K vertices\n",
                                  arenaCapacity_ >> 10, arenaUsed_ >> 10, arenaDead_ >> 10, live >> 10, sections_.size(), verts, meshBytes_ / sizeof(PackedVertex) >> 10);
            }
            return kNoArenaRoom;
        }
    }
    const std::uint32_t base = static_cast<std::uint32_t>(arenaUsed_);
    arenaUsed_ += verts;
    return base;
}

void WorldRenderer::arenaFree(std::uint16_t page, std::uint32_t base, std::uint32_t verts) {
    if (page == 0) {
        arenaDead_ += verts;
        if (lowMemory_) {
            arenaFree_.give(base, verts);
            const std::uint32_t last = arenaFree_.takeLast(static_cast<std::uint32_t>(arenaUsed_));
            arenaUsed_ -= last, arenaDead_ -= last;
        }
        return;
    }
    ArenaPage& p = pages_[page - 1];
    p.live -= verts;
    p.free.give(base, verts);
    if (p.live == 0) {  // all of it dead: the memory goes back
        gl::DeleteBuffers(1, &p.buffer);
        gl::DeleteVertexArrays(1, &p.vao);
        p = {};
    }
}

// (FALCON_LOW_MEM) A place as it is: a hole or the free end of the arena, then of the pages.
std::uint32_t WorldRenderer::placeFor(std::uint32_t verts, std::uint16_t& page) {
    page = 0;
    if (const auto at = arenaFree_.take(verts)) {
        arenaDead_ -= verts;
        return *at;
    }
    if (arenaUsed_ + verts <= arenaCapacity_) {
        arenaUsed_ += verts;
        return static_cast<std::uint32_t>(arenaUsed_ - verts);
    }
    for (std::size_t i = 0; i < pages_.size(); ++i) {
        ArenaPage& p = pages_[i];
        if (p.buffer == 0 || i + 1 == closing_) continue;
        page = static_cast<std::uint16_t>(i + 1);
        if (const auto at = p.free.take(verts)) {
            p.live += verts;
            return *at;
        }
        if (p.capacity - p.used >= verts) {
            p.used += verts, p.live += verts;
            return p.used - verts;
        }
    }
    page = 0;
    return kNoArenaRoom;
}

// (FALCON_LOW_MEM) Brings holes that lie near each other together into one of `verts`, moving no more than `most` vertices: the cheapest such place of
// the arena and the pages. The whole of one used to be packed for a single section, 50 to 75 ms of a frame on the real Wii with the buffer full.
bool WorldRenderer::makeHole(std::uint32_t verts, std::uint32_t most) {
    const FramePart part(FramePart::kPack);
    std::vector<GpuSection*> live;
    live.reserve(sections_.size());
    for (auto& [key, section] : sections_) {
        if (section.arenaVerts > 0) live.push_back(&section);
    }
    std::sort(live.begin(), live.end(), [](const GpuSection* a, const GpuSection* b) { return a->page != b->page ? a->page < b->page : a->arenaBase < b->arenaBase; });
    std::vector<UsedPiece> used, bestUsed;
    std::optional<HoleRun> best;
    std::size_t bestFrom = 0;
    std::uint16_t bestPage = 0;
    std::size_t from = 0;
    for (std::size_t page = 0; page <= pages_.size(); ++page) {
        const std::size_t first = from;
        used.clear();
        for (; from < live.size() && live[from]->page == page; ++from) used.push_back({live[from]->arenaBase, live[from]->arenaVerts});
        if (page != 0 && page == closing_) continue;
        const std::uint32_t capacity = page == 0 ? static_cast<std::uint32_t>(arenaCapacity_) : pages_[page - 1].capacity;
        const auto run = cheapestHole(used, capacity, verts, best ? best->moved : most);
        if (!run || (best && run->moved >= best->moved)) continue;
        best = run, bestFrom = first, bestPage = static_cast<std::uint16_t>(page);
        bestUsed.swap(used);
    }
    if (!best) return false;
    gl::BindBuffer(gl::COPY_READ_BUFFER, bufferOf(bestPage));
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, bufferOf(bestPage));
    std::uint32_t to = best->to;
    for (std::size_t i = best->first; i < best->last; ++i) {
        moveDown(bestUsed[i].at, to, bestUsed[i].size);
        live[bestFrom + i]->arenaBase = bestUsed[i].at = to;
        to += bestUsed[i].size;
    }
    // The holes as they are now.
    FreeSpans& holes = bestPage == 0 ? arenaFree_ : pages_[bestPage - 1].free;
    holes.clear();
    std::uint32_t end = 0;
    for (const UsedPiece& u : bestUsed) {
        holes.give(end, u.at - end);
        end = u.at + u.size;
    }
    if (bestPage == 0) arenaUsed_ = end, arenaDead_ = holes.total();
    else pages_[bestPage - 1].used = end;
    return true;
}

// (FALCON_LOW_MEM) Another buffer of 1 MB for meshes, or of half, a quarter or an eighth when memory has no such piece: the heap had 5 to 7 MB free in
// small pieces while far sections waited. A small one must leave a hole of 384 KB (more than arenaGiveWay wants), a big one of a megabyte: pages
// took the last one, so the main thread's reserve, once used, never came back and the next big thing it asked for (the inventory's pictures) ended the
// game. A far section not drawn is the smaller loss.
bool WorldRenderer::newPage(std::uint32_t verts) {
    if (std::chrono::steady_clock::now() < noPageUntil_) return false;
    std::size_t capacity = 0;
    for (const std::size_t size : {kLowMemArenaStep, kLowMemArenaStep / 2, kLowMemArenaStep / 4, kLowMemArenaStep / 8}) {
        capacity = std::max<std::size_t>(size, verts);
        if (roomFor(capacity, capacity > kLowMemArenaStep / 4 ? kLowMemArenaStep : kLowMemArenaStep * 3 / 8)) break;
        capacity = 0;
    }
    std::size_t slot = 0;
    while (slot < pages_.size() && pages_[slot].buffer != 0) ++slot;
    if (slot == pages_.size()) pages_.emplace_back();
    ArenaPage& p = pages_[slot];
    if (capacity != 0) {
        gl::GenBuffers(1, &p.buffer);
        g_allocMayFail = true;
        try {
            gl::BindBuffer(gl::ARRAY_BUFFER, p.buffer);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(capacity * sizeof(PackedVertex)), nullptr, gl::DYNAMIC_DRAW);
        } catch (const std::bad_alloc&) {  // (a worker took it meanwhile)
            gl::DeleteBuffers(1, &p.buffer);
            p = {};
            capacity = 0;
        }
        g_allocMayFail = false;
    }
    if (capacity == 0) {
        noPageUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        static int told = 0;
        if (told++ % 50 == 0) falcon::log::line("mesh buffer full: no memory for a page for %u K vertices\n", verts >> 10);
        return false;
    }
    p.capacity = static_cast<std::uint32_t>(capacity);
    gl::GenVertexArrays(1, &p.vao);
    gl::BindVertexArray(p.vao);
    gl::BindBuffer(gl::ELEMENT_ARRAY_BUFFER, indexBuffer_);
    bindVertexLayout();
    gl::BindVertexArray(0);
    return true;
}

// (FALCON_LOW_MEM) The mesh buffer gives way: it took all the heap but a megabyte, and what grew after that (chunks being decorated, mobs, a thread's
// stack) found nothing, 2,603 times in a 4 minute walk at render distance 6. They asked for 24 to 60 KB. With no hole of 256 KB left, a page is emptied (the emptiest
// of the big ones; a small one makes no such hole, so only when there is no other), a few sections a frame, the nearest first: each into a place
// elsewhere, if need be a farther section's.
// Before it comes to that, a page whose sections fit in what is free in the rest, with a megabyte to spare, is folded into it, a section a frame. Behind a
// forest nine pages held four and a half's worth, and the heap was down to 2 MB (render distance 6, 2026-12-23).
void WorldRenderer::arenaGiveWay() {
    if (!lowMemory_ || useMultiDraw_) return;
    if (closing_ != 0 && pages_[closing_ - 1].buffer == 0) closing_ = 0;  // (its last section left: arenaFree)
    if (statTick_ % 30 == 0 && (closing_ == 0 || !closingForRoom_)) {
        void* volatile hole = std::malloc(kLowMemArenaStep * sizeof(PackedVertex) / 4);
        std::free(hole);
        closingForRoom_ = hole == nullptr;
        if (hole != nullptr && std::chrono::steady_clock::now() < noFoldUntil_) return;
    } else if (closing_ == 0) {
        return;
    }
    if (closing_ == 0) {
        std::size_t room = arenaCapacity_ - (arenaUsed_ - arenaDead_);
        for (const ArenaPage& p : pages_) room += p.capacity - p.live;
        for (std::size_t i = 0; i < pages_.size(); ++i) {
            const auto cost = [](const ArenaPage& p) { return std::pair(p.capacity < kLowMemArenaStep / 2, p.live); };
            if (pages_[i].buffer != 0 && (closing_ == 0 || cost(pages_[i]) < cost(pages_[closing_ - 1]))) closing_ = static_cast<std::uint16_t>(i + 1);
        }
        if (closing_ == 0) return;
        const ArenaPage& p = pages_[closing_ - 1];
        if (!closingForRoom_ && !pageToSpare(room, p.capacity, kLowMemArenaStep)) {
            closing_ = 0;
            return;
        }
        falcon::log::line("mesh buffer: %s, a page of %u K vertices goes back (%u K live)\n", closingForRoom_ ? "memory is low" : "room to spare", p.capacity >> 10, p.live >> 10);
    }
    if (!closingForRoom_) {
        const auto s = std::find_if(sections_.begin(), sections_.end(), [&](const auto& e) { return e.second.arenaVerts > 0 && e.second.page == closing_; });
        if (s == sections_.end()) return;
        std::uint16_t page = 0;
        std::uint32_t at = placeFor(s->second.arenaVerts, page);
        if (at == kNoArenaRoom && makeHole(s->second.arenaVerts, kLowMemArenaStep / 8)) at = placeFor(s->second.arenaVerts, page);
        if (at == kNoArenaRoom) {
            closing_ = 0;
            noFoldUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(10);
            return;
        }
        moveSection(s->second, page, at);
        return;
    }
    noPageUntil_ = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    const FramePart part(FramePart::kPack);
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(2);
    do {
        const SectionKey* nearest = nullptr;
        for (const auto& [k, s] : sections_) {
            if (s.arenaVerts > 0 && s.page == closing_ && (nearest == nullptr || distanceTo(k) < distanceTo(*nearest))) nearest = &k;
        }
        if (nearest == nullptr) return;
        const SectionKey key = *nearest;
        const std::uint32_t verts = sections_.find(key)->second.arenaVerts;
        std::uint16_t page = 0;
        std::uint32_t at = arenaAllocate(verts, page);
        if (at == kNoArenaRoom && giveUpFarther(key, verts)) at = arenaAllocate(verts, page);
        if (at == kNoArenaRoom) {
            letSectionGo(key);
            continue;
        }
        moveSection(sections_.find(key)->second, page, at);
    } while (pages_[closing_ - 1].buffer != 0 && std::chrono::steady_clock::now() < until);
}

// To a place that is already taken for it, in another page.
void WorldRenderer::moveSection(GpuSection& s, std::uint16_t page, std::uint32_t at) {
    gl::BindBuffer(gl::COPY_READ_BUFFER, bufferOf(s.page));
    gl::BindBuffer(gl::COPY_WRITE_BUFFER, bufferOf(page));
    constexpr auto kSize = static_cast<gl::GLintptr>(sizeof(PackedVertex));
    gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::COPY_WRITE_BUFFER, s.arenaBase * kSize, at * kSize, static_cast<gl::GLsizeiptr>(s.arenaVerts * kSize));
    arenaFree(s.page, s.arenaBase, s.arenaVerts);
    s.page = page, s.arenaBase = at;
}

int WorldRenderer::distanceTo(const SectionKey& k) const {
    const int dx = k.x - playerChunkX_.load(), dy = k.y - cameraSection_, dz = k.z - playerChunkZ_.load();
    return dx * dx + dy * dy + dz * dz;
}

// Not drawn any more; meshed again when there is room (deferred_).
void WorldRenderer::letSectionGo(const SectionKey key) {
    const auto it = sections_.find(key);
    destroySection(it->second);
    setGrid(key, nullptr, gridVisibility_[gridIndex(key.x, key.y, key.z)]);
    deferred_.insert(key);
    sections_.erase(it);
}

void WorldRenderer::destroySection(GpuSection& section) {
    if (section.arenaVerts > 0) arenaFree(section.page, section.arenaBase, section.arenaVerts);
    meshBytes_ -= static_cast<std::size_t>(section.opaqueVertices + section.cutoutVertices + section.translucentVertices) * sizeof(PackedVertex);
    quadsTotal_ -= static_cast<std::size_t>(section.opaqueVertices + section.cutoutVertices + section.translucentVertices) / 4;
    section = {};
}

std::uint32_t WorldRenderer::stampOf(const SectionKey& key) const {
    const auto it = editStamps_.find(key);
    return it == editStamps_.end() ? 0 : it->second;
}

bool WorldRenderer::neighborsLoaded(ChunkPos pos) const {
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (level_.chunk({pos.x + dx, pos.z + dz}) == nullptr) return false;
        }
    }
    return true;
}

// The order the workers make chunks in: by distance, but a chunk away from where the player looks and walks counts as farther (up to
// 3x the squared distance straight behind, ~1.7x the distance), so what comes into view is made first. The 3 x 3 round the player
// goes first whatever the direction. (The game makes them by distance alone: its server cannot see the camera. Order changes only
// when a chunk appears; what it holds is the same.)
float WorldRenderer::chunkScore(int chunkX, int chunkZ) const {
    const int dx = chunkX - playerChunkX_.load();
    const int dz = chunkZ - playerChunkZ_.load();
    const float d2 = static_cast<float>(dx * dx + dz * dz);
    if (d2 <= 2.0f || (focusX_ == 0.0f && focusZ_ == 0.0f)) return d2;
    const float along = (static_cast<float>(dx) * focusX_ + static_cast<float>(dz) * focusZ_) / std::sqrt(d2);  // cos of the angle, -1..1
    return d2 * (2.0f - along);
}

// The focus: the look on the ground plus the walk, both as unit vectors (walking backwards looks one way and goes the other: half each).
// The waiting jobs are scored again when the player crosses into another chunk or the focus turns by more than ~20 degrees.
void WorldRenderer::updateFocus(double playerX, double playerZ, bool moved) {
    const double stepX = playerX - lastPlayerX_, stepZ = playerZ - lastPlayerZ_;
    lastPlayerX_ = playerX;
    lastPlayerZ_ = playerZ;
    if (stepX * stepX + stepZ * stepZ < 64.0) {  // (not a teleport)
        walkX_ = walkX_ * 0.9 + stepX * 0.1;
        walkZ_ = walkZ_ * 0.9 + stepZ * 0.1;
    }
    float fx = 0.0f, fz = 0.0f;
    const auto& near = lastFrustum_.planes[4];  // the near plane faces the way the camera looks
    const float lookLen = std::sqrt(near[0] * near[0] + near[2] * near[2]);
    if (lookLen > 1e-3f) {
        fx += near[0] / lookLen;
        fz += near[2] / lookLen;
    }
    const double walkLen = std::sqrt(walkX_ * walkX_ + walkZ_ * walkZ_);
    if (walkLen > 0.01) {  // (a slow walk is ~0.07 a frame at 60 fps)
        fx += static_cast<float>(walkX_ / walkLen);
        fz += static_cast<float>(walkZ_ / walkLen);
    }
    const float len = std::sqrt(fx * fx + fz * fz);
    focusX_ = len > 1e-3f ? fx / len : 0.0f;
    focusZ_ = len > 1e-3f ? fz / len : 0.0f;
    const bool turned = (focusX_ != 0.0f || focusZ_ != 0.0f) && focusX_ * scoredFocusX_ + focusZ_ * scoredFocusZ_ < 0.94f;
    if (moved || turned) {
        scoredFocusX_ = focusX_;
        scoredFocusZ_ = focusZ_;
        pool_.reprioritize([this](int x, int z) { return chunkScore(x, z); });
        if (meshPool_) meshPool_->reprioritize([this](int x, int z) { return chunkScore(x, z); });
    }
}

void WorldRenderer::requestChunk(ChunkPos pos, float priority) {
    const AllocMayFail mayFail;
    chunkRequested_.insert(pos);
    ++generating_;
    try {
        pool_.submitAt(pos.x, pos.z, 0.0f, priority, chunkJob(pos));
    } catch (const std::bad_alloc&) {  // (asked for again in a later frame)
        chunkRequested_.erase(pos);
        --generating_;
        chunksHeldBack_ = true;
    }
}

std::function<void()> WorldRenderer::chunkJob(ChunkPos pos) {
    return [this, pos] {
        std::shared_ptr<Chunk> chunk;
        const int dx = pos.x - playerChunkX_.load();
        const int dz = pos.z - playerChunkZ_.load();
        const int far = wantedRadius_.load() + 3;
        if (dx * dx + dz * dz <= far * far || inZoom(pos, true)) try {  // else: the player moved on
            if (std::shared_ptr<Chunk> cached = chunkCache_.take(pos)) {
                chunk = std::move(cached);  // it was here before: its blocks (and anything the player changed) come back from the small copy
            } else if (overworld_) {
                worldgen::ChunkExtras extras;
                auto started = std::chrono::steady_clock::now();
                if (makeChunk_) {
                    chunk = makeChunk_(pos.x, pos.z, extras);  // (terrain and decoration together: counted as decoration)
                    addStageTime(kStageDecorate, started);
                } else {
                    chunk = overworld_->generate(pos.x, pos.z, extras);
                    addStageTime(kStageTerrain, started);
                    started = std::chrono::steady_clock::now();
                    if (decorate_) decorate_(*chunk, pos.x, pos.z, extras);
                    else if (decorator_) decorator_->decorate(*chunk, pos.x, pos.z, extras);
                    addStageTime(kStageDecorate, started);
                }
                auto grid = std::make_shared<BiomeGrid>();
                std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
                chunk->biomes = std::move(grid);
            } else {
                chunk = generator_.generate(pos.x, pos.z);
            }
            if (edits_ && chunk) edits_->applyTo(pos, *chunk);  // what the player changed here comes back (a chunk from the cache has it already)
        } catch (const std::bad_alloc&) {
            chunk = nullptr;  // (out of memory, the Wii: dropped, so it is asked for again later instead of the loading stopping there)
        }
        deliver(chunkResults_, ChunkResult{pos, std::move(chunk)});
        --generating_;
    };
}

void WorldRenderer::runOnWorker(std::function<void()> job) {
    pool_.submit(-1.0f, [job = std::move(job)] {
        const AllocMayFail mayFail;
        job();
    });
}

bool WorldRenderer::neighborsLit(ChunkPos pos) const {
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) {
            const Chunk* c = level_.chunk({pos.x + dx, pos.z + dz});
            if (c == nullptr || !c->light) return false;
        }
    }
    return true;
}

// Light is worked out for a chunk once the 8 chunks around it exist (it reaches 15 blocks); a chunk is meshed once it and
// its neighbours have their light (the faces at its edges read their neighbours' light).
void WorldRenderer::requestLight(ChunkPos pos, bool force) {
    Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr || !neighborsLoaded(pos)) return;
    // A server sends chunks far past the render distance (Hypixel: 13 x 13 around the player, at render distance 2), and its lobby
    // changes blocks all the time: lighting them all kept a slow machine's workers busy for good. Only the drawn ones and the ring
    // their meshes read the light of are lit (so the ring is never meshed); the rest wait (lightLater_) until the player comes near.
    if (remote_ && std::max(std::abs(pos.x - playerChunkX_), std::abs(pos.z - playerChunkZ_)) > wantedRadius_ + 1) {
        if (force || !chunk->light) lightLater_.insert(pos);
        return;
    }
    if (!force && (chunk->light || lightRequested_.contains(pos))) return;
    if (chunk->sentLight) {  // the server's own: nothing to work out (89 ms a chunk on the Wii)
        std::shared_ptr<const ChunkLight> sent = std::move(chunk->sentLight);
        chunk->sentLight = nullptr;
        if (!force) {
            applyLight({pos, ++lightStamps_[pos], std::move(sent)});
            return;
        }
    }
    if (force && lightRequested_.contains(pos)) {  // one job at a time a chunk: a server that changes blocks all the time (Hypixel's lobby)
        relightAgain_.insert(pos);                 // would otherwise queue relights faster than a slow machine works them off
        return;
    }
    lightRequested_.insert(pos);
    const std::uint32_t stamp = ++lightStamps_[pos];
    const float bias = force ? -1.0e6f : -0.5f;  // edits first; light before the meshes at its distance
    ++lighting_;
    const AllocMayFail mayFail;
    try {
        requestLightJob(pos, stamp, bias);
    } catch (const std::bad_alloc&) {  // (the copy of the blocks round it did not fit, on the main thread, where it ended the game: as a job that failed, applyLight)
        --lighting_;
        lightRequested_.erase(pos);
        lightRetry_.push_back(pos);
        pauseRetries();
    }
}

void WorldRenderer::requestLightJob(ChunkPos pos, std::uint32_t stamp, float bias) {
    LightInput snapshot = snapshotLightInput(level_, pos.x, pos.z);
    snapshot.skylight = skylight_;
    pool_.submitAt(pos.x, pos.z, bias, chunkScore(pos.x, pos.z) + bias, [this, pos, stamp, input = std::move(snapshot)] {
        const auto started = std::chrono::steady_clock::now();
        LightResult result{pos, stamp, nullptr};
        try {
            result.light = computeChunkLight(input);
        } catch (const std::bad_alloc&) {  // (no light: the main thread asks again later; a job that just threw left the chunk waiting for good)
        }
        addStageTime(kStageLight, started);
        deliver(lightResults_, std::move(result));
        --lighting_;
    });
}

bool WorldRenderer::leafLodFor(const SectionKey& key) const {
    const int dx = key.x - playerChunkX_.load();
    const int dz = key.z - playerChunkZ_.load();
    return dx * dx + dz * dz > leafDetail_ * leafDetail_;
}

bool WorldRenderer::plainFor(const SectionKey& key) const {
    const int dx = key.x - playerChunkX_.load(), dz = key.z - playerChunkZ_.load();
    return plainDetail_ > 0 && dx * dx + dz * dz > plainDetail_ * plainDetail_;
}

void WorldRenderer::setPlainDistance(bool on) {
    static const char* from = std::getenv("FALCON_PLAIN");
    const int chunks = !on ? 0 : from != nullptr ? std::atoi(from) : 3;  // (a pixel of the 3DS is 0.3 blocks there)
    if (chunks == plainDetail_) return;
    plainDetail_ = chunks;
    remeshAll();
}

void WorldRenderer::setGroundFirst(bool on) {
    static const char* set = std::getenv("FALCON_DRAFTS");
    draftsOn_ = lowMemory_ && on && (set == nullptr || std::atoi(set) != 0);
    while (!draftsOn_ && !drafts_.empty()) dropDraft(drafts_.begin()->first);
}

void WorldRenderer::refreshLeafDetail() {
    if (!cutoutLeaves_ && plainDetail_ == 0) return;  // Fast leaves never have inner faces
    const int pcx = playerChunkX_.load(), pcz = playerChunkZ_.load();
    const int kNear = leafDetail_ * leafDetail_;
    const int kFar = (leafDetail_ + leafDetailMargin_) * (leafDetail_ + leafDetailMargin_);
    for (const auto& [key, section] : sections_) {
        if (meshPending_.contains(key)) continue;
        const int dx = key.x - pcx, dz = key.z - pcz;
        const int d2 = dx * dx + dz * dz;
        // Near sections need their inner leaf faces, far ones do not; in between they stay as they are.
        const bool leaves = cutoutLeaves_ && section.lodMatters && ((section.lodFar && d2 <= kNear) || (!section.lodFar && d2 > kFar));
        const bool pictures = plainDetail_ > 0 && (section.plain ? d2 <= plainDetail_ * plainDetail_ : d2 > (plainDetail_ + 1) * (plainDetail_ + 1));
        if (leaves || pictures) requestSectionMesh(key, static_cast<float>(d2));
    }
}

void WorldRenderer::remeshAll() {
    // The light and leaf shape are baked into the vertices, so every section already on the GPU has to be built again.
    const std::vector<SectionKey> keys(meshRequested_.begin(), meshRequested_.end());
    const int pcx = playerChunkX_.load(), pcz = playerChunkZ_.load();
    for (const SectionKey& key : keys) {
        const int dx = key.x - pcx, dz = key.z - pcz;
        requestSectionMesh(key, static_cast<float>(dx * dx + dz * dz));
    }
}

// ponytail: a chunk that is still packed (FALCON_LOW_MEM) or on its way keeps the biomes it was sent with
void WorldRenderer::setChunkBiomes(ChunkPos pos, std::shared_ptr<const BiomeGrid> biomes) {
    Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return;
    chunk->biomes = std::move(biomes);
    const int pcx = playerChunkX_.load(), pcz = playerChunkZ_.load();
    const std::vector<SectionKey> keys(meshRequested_.begin(), meshRequested_.end());
    for (const SectionKey& key : keys) {  // (the neighbours too: the colours blend across the edge)
        if (std::abs(key.x - pos.x) <= 1 && std::abs(key.z - pos.z) <= 1) requestSectionMesh(key, static_cast<float>((key.x - pcx) * (key.x - pcx) + (key.z - pcz) * (key.z - pcz)));
    }
}

void WorldRenderer::setSmoothLighting(bool on) {
    if (on == smoothLighting_) return;
    smoothLighting_ = on;
    remeshAll();
}

void WorldRenderer::setBiomeBlend(int radius) {
    radius = std::clamp(radius, 0, 7);
    if (radius == biomeBlend_) return;
    biomeBlend_ = radius;
    models_.setBiomeBlend(radius);
    remeshAll();
}

void WorldRenderer::setTextureFiltering(int mode, int anisotropy) {
    if (mode == filtering_ && anisotropy == anisotropy_) return;
    filtering_ = mode, anisotropy_ = anisotropy;
    models_.setAnisotropy(mode == 2 ? anisotropy : 1);
}

void WorldRenderer::setImprovedTransparency(bool on) {
#ifdef __3DS__
    on = false;  // ponytail: c3d_gl draws the world's quads in the buffer's order only; sorted ones were skipped, so water was not there
#endif
    if (on == sortTranslucent_) return;
    sortTranslucent_ = on;
    if (on) return remeshAll();  // (the places of the quads are kept as the meshes come)
    for (auto& [key, s] : sections_) s.sorted.reset();
}

float WorldRenderer::secondsNow() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
}

void WorldRenderer::setCutoutLeaves(bool on) {
    if (on == cutoutLeaves_) return;
    cutoutLeaves_ = on;
    remeshAll();
}

void WorldRenderer::setCarriedLight(int x, int y, int z, int level) {
    level = std::clamp(level, 0, 15);
    if (level == 0) {
        heldLightLevel_ = 0;
        return;
    }
    const bool same = level == heldLightLevel_ && x == heldLightX_ && y == heldLightY_ && z == heldLightZ_ && heldLightEdits_ == blockEdits_;
    if (same && ++heldLightAge_ < 30) return;  // (also redone twice a second or so: chunks load and change around the player)
    heldLightAge_ = 0;
    heldLightLevel_ = level;
    heldLightX_ = x;
    heldLightY_ = y;
    heldLightZ_ = z;
    heldLightEdits_ = blockEdits_;

    // Flood the level out from the player's block the way block light spreads (see computeCarriedLight).
    constexpr int n = kHeldLightSize;
    computeCarriedLight(level_, x, y, z, level, n, heldLightVolume_);
    for (std::uint8_t& v : heldLightVolume_) v = static_cast<std::uint8_t>(v * 17);  // 0..15 -> 0..255: the scale of a vertex's block light
    gl::ActiveTexture(gl::TEXTURE1);
    gl::BindTexture(gl::TEXTURE_3D, heldLightTex_);
    gl::TexSubImage3D(gl::TEXTURE_3D, 0, 0, 0, 0, n, n, n, gl::RED, gl::UNSIGNED_BYTE, heldLightVolume_.data());
    gl::ActiveTexture(gl::TEXTURE0);
}

void WorldRenderer::requestSectionMesh(const SectionKey& key, float priority, bool rescored) {
    const std::uint32_t gen = ++meshGen_[key];
    ++meshing_;
    meshPending_.insert(key);  // until its result is applied (uploadMesh): what sectionReady() looks at
    // (the Wii: the heap full on the main thread, where a bad_alloc ends the game; it is asked for again after the pause, as a failed job is.
    // Every caller comes through here: an edit's meshNow, a new light, a reached section)
    const AllocMayFail mayFail;  // (the main thread's reserve is for what cannot be asked again)
    try {
        requestSectionMeshJob(key, gen, priority, rescored);
    } catch (const std::bad_alloc&) {
        --meshing_;
        meshPending_.erase(key);  // (as a job that failed: uploadMesh)
        deferred_.insert(key);
        pauseRetries();
    }
}

void WorldRenderer::requestSectionMeshJob(const SectionKey& key, std::uint32_t gen, float priority, bool rescored) {
    auto input = std::make_unique<MeshInput>(snapshot(key.x, key.y, key.z), stampOf(key), gen);
    std::shared_ptr<MeshTicket>& ticket = meshTickets_[key];
    if (!ticket) ticket = std::make_shared<MeshTicket>();
    bool waiting = false;
    {
        const std::lock_guard<std::mutex> lock(meshTicketMutex_);
        waiting = ticket->input != nullptr;
        ticket->input.swap(input);  // (the older copy is let go after the lock)
        if (waiting) {
            --meshing_;  // one job for both
            if (priority >= ticket->priority) return;  // (else a second, more urgent task for it; the first finds nothing to do)
        }
        ticket->priority = priority;
    }
    auto job = [this, key, ticket = ticket] {
        std::unique_ptr<MeshInput> taken;
        {
            const std::lock_guard<std::mutex> lock(meshTicketMutex_);
            taken.swap(ticket->input);
        }
        if (!taken) return;  // (a more urgent job for the same section had it)
        const auto& [around, stamp, gen] = *taken;
        MeshResult result{key, stamp, {}, 0, 0, 0, gen};
        const int ddx = key.x - playerChunkX_.load();
        const int ddz = key.z - playerChunkZ_.load();
        const int far = wantedRadius_.load() + 3;
        if (ddx * ddx + ddz * ddz <= far * far || inZoom({key.x, key.z}, true)) try {
            const bool lod = leafLodFor(key), plain = plainFor(key);
            auto started = std::chrono::steady_clock::now();
            SectionMesh mesh = meshSection(around, models_, key.x * 16, kMinY + key.y * 16, key.z * 16, smoothLighting_, cutoutLeaves_, lod, plain);
            addStageTime(kStageMesh, started);
            result.leafInterior = mesh.leafInterior;
            result.visibility = mesh.visibility;
            result.lodFar = lod, result.plain = plain;
            started = std::chrono::steady_clock::now();
            packMesh(result, std::move(mesh), facingHidden(key, 2));
            addStageTime(kStagePack, started);
        } catch (const std::bad_alloc&) {
            // (the Wii: a result must still come back, or the section stays pending and the world never finishes loading)
            result = MeshResult{key, stamp, {}, 0, 0, 0, gen};
            result.failed = true;
        }
        deliver(meshResults_, std::move(result));
        --meshing_;
    };
    try {
        if (rescored) meshers().submitAt(key.x, key.z, 0.0f, priority, std::move(job));
        else meshers().submit(priority, std::move(job));
    } catch (const std::bad_alloc&) {
        if (waiting) return;  // (the job already there does it, later)
        const std::lock_guard<std::mutex> lock(meshTicketMutex_);
        ticket->input.reset();
        throw;
    }
}

void WorldRenderer::requestMeshes(ChunkPos pos) {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return;
    const float priority = chunkScore(pos.x, pos.z);
    const bool drafted = drafts_.erase(pos) > 0;  // (its sections are drawn until these are there)
    for (int sy = 0; sy < kSectionCount; ++sy) {
        const SectionKey key{pos.x, pos.z, sy};
        if (!chunk->sections[static_cast<std::size_t>(sy)]) {  // air
            if (drafted) dropSection(key);
            continue;
        }
        if (!meshRequested_.insert(key).second && !drafted) continue;
        requestSectionMesh(key, priority, true);
    }
}

void WorldRenderer::acceptChunk(ChunkPos pos, std::shared_ptr<Chunk> chunk) {
    level_.putChunk(pos, std::move(chunk));
    // This chunk may complete the surroundings of itself and of its eight neighbours: they can be lit now.
    for (int dz = -1; dz <= 1; ++dz) {
        for (int dx = -1; dx <= 1; ++dx) requestLight({pos.x + dx, pos.z + dz}, false);
    }
}

void WorldRenderer::applyLight(LightResult&& r) {
    lightRequested_.erase(r.pos);
    if (!r.light) {  // the worker ran out of memory: tried again in 2 s (update())
        lightRetry_.push_back(r.pos);
        pauseRetries();
        return;
    }
    const auto stamp = lightStamps_.find(r.pos);
    Chunk* chunk = level_.chunk(r.pos);
    if (chunk == nullptr || stamp == lightStamps_.end() || stamp->second != r.stamp) return;  // gone, or a newer job is on its way
    const std::shared_ptr<const ChunkLight> old = chunk->light;
    chunk->light = r.light;
    lateEditsDue_ = true;
    if (!old) {  // the first light: this chunk and its neighbours may be meshable now
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const ChunkPos p{r.pos.x + dx, r.pos.z + dz};
                if (level_.chunk(p) != nullptr && neighborsLit(p)) requestMeshes(p);
            }
        }
        return;
    }
    // A new light for a chunk that was already drawn (after an edit): redo the sections whose light changed, and the ones
    // beside them (their faces read this section's light).
    const auto same = [&](int sy) {
        const auto s = static_cast<std::size_t>(sy);
        const auto equal = [](const std::shared_ptr<const NibbleArray>& a, std::uint8_t fa, const std::shared_ptr<const NibbleArray>& b, std::uint8_t fb) {
            if (!a && !b) return fa == fb;
            if (a && b) return a->data == b->data;
            return false;
        };
        return equal(old->sky[s], old->skyFill[s], r.light->sky[s], r.light->skyFill[s]) && equal(old->block[s], old->blockFill[s], r.light->block[s], r.light->blockFill[s]);
    };
    for (int sy = 0; sy < kSectionCount; ++sy) {
        if (same(sy)) continue;
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dy = -1; dy <= 1; ++dy) {
                    const SectionKey key{r.pos.x + dx, r.pos.z + dz, sy + dy};
                    if (key.y < 0 || key.y >= kSectionCount || !meshRequested_.contains(key)) continue;
                    meshRequested_.insert(key);
                    requestSectionMesh(key, -1000.0f);
                }
            }
        }
    }
}

void WorldRenderer::dropSection(const SectionKey& key) {
    meshRequested_.erase(key);
    meshPending_.erase(key);
    meshGen_.erase(key);
    meshShown_.erase(key);
    editAsked_.erase(key);
    meshTickets_.erase(key);
    deferred_.erase(key);
    editStamps_.erase(key);
    setGrid(key, nullptr, kVisibilityOpen);  // (unknown again: whatever comes to this place next starts open)
    if (const auto it = sections_.find(key); it != sections_.end()) {
        destroySection(it->second);
        sections_.erase(it);
    }
}

const Chunk* WorldRenderer::chunkOrDraft(ChunkPos pos) const {
    if (const Chunk* chunk = level_.chunk(pos)) return chunk;
    const auto it = drafts_.find(pos);
    return it == drafts_.end() ? nullptr : it->second.chunk.get();
}

void WorldRenderer::dropDraft(ChunkPos pos) {
    for (int sy = 0; sy < kSectionCount; ++sy) dropSection({pos.x, pos.z, sy});
    drafts_.erase(pos);
}

// The ground alone: the sections from its top down to where its sides end, against the chunks beside it.
void WorldRenderer::requestDraftMeshes(ChunkPos pos, Draft& draft) {
    const std::array<const Chunk*, 4> beside = {chunkOrDraft({pos.x - 1, pos.z}), chunkOrDraft({pos.x + 1, pos.z}), chunkOrDraft({pos.x, pos.z - 1}), chunkOrDraft({pos.x, pos.z + 1})};
    if (std::find(beside.begin(), beside.end(), nullptr) != beside.end()) return;  // (later: its sides would be drawn as walls)
    const Chunk& chunk = *draft.chunk;
    const auto topOf = [](const Chunk& c, int x, int z) {
        for (int sy = kSectionCount - 1; sy >= 0; --sy) {
            const SectionPtr& s = c.sections[static_cast<std::size_t>(sy)];
            if (!s) continue;
            for (int y = 15; y >= 0; --y) {
                if (s->at(x, y, z) != Block::Air) return kMinY + sy * 16 + y;
            }
        }
        return kMinY;
    };
    int low = kMaxY;
    for (int z = 0; z < 16; z += 5)  // ponytail: 16 columns of 256; a pit between them is left open until the finished chunk comes
        for (int x = 0; x < 16; x += 5) low = std::min(low, topOf(chunk, x, z));
    for (int i = 0; i < 16; i += 3) low = std::min({low, topOf(*beside[0], 15, i), topOf(*beside[1], 0, i), topOf(*beside[2], i, 15), topOf(*beside[3], i, 0)});
    draft.asked = true;
    ++stats_.draftsMade;
    const float priority = chunkScore(pos.x, pos.z);
    for (int sy = std::max(0, sectionOf(low - 1)); sy < kSectionCount; ++sy) {
        if (!chunk.sections[static_cast<std::size_t>(sy)]) continue;
        const SectionKey key{pos.x, pos.z, sy};
        meshRequested_.insert(key);
        requestSectionMesh(key, priority, true);
    }
}

void WorldRenderer::refreshDrafts(int pcx, int pcz, int renderDistance) {
    if (!lowMemory_ || remote_ || statTick_ % 6 != 0) return;
    ++stats_.missingLooks;
    if (drafts_.empty() && chunkCircleReady(renderDistance) >= renderDistance * renderDistance) return;
    std::vector<ChunkPos> gone;  // (left behind)
    const int reach = (renderDistance + 1) * (renderDistance + 1);  // (a ring more: the drawn ones' sides)
    for (const auto& [pos, draft] : drafts_) {
        const int dx = pos.x - pcx, dz = pos.z - pcz;
        if (dx * dx + dz * dz > reach) gone.push_back(pos);
    }
    for (const ChunkPos& pos : gone) dropDraft(pos);
    int made = 0;
    for (const Offset& o : offsetsByDistance()) {
        if (o.d2 > reach) break;
        const ChunkPos pos{pcx + o.dx, pcz + o.dz};
        auto it = drafts_.find(pos);
        if (it != drafts_.end() && it->second.asked) continue;
        if (const Chunk* chunk = level_.chunk(pos); chunk != nullptr && chunk->light && neighborsLit(pos)) continue;  // (it has, or waits for, its own meshes)
        const bool drawn = o.d2 <= renderDistance * renderDistance;
        stats_.missingChunks += drawn ? 1 : 0;
        if (!draftsOn()) continue;
        if (it == drafts_.end() && made < 2) {
            const AllocMayFail mayFail;
            try {
                std::shared_ptr<Chunk> chunk = farPipeline_->draft(pos.x, pos.z);
                if (!chunk) continue;
                if (edits_) edits_->applyTo(pos, *chunk);  // (what the player built stands on it)
                it = drafts_.emplace(pos, Draft{std::move(chunk)}).first;
                ++made;
            } catch (const std::bad_alloc&) {
                return;
            }
        }
        if (drawn && it != drafts_.end()) requestDraftMeshes(pos, it->second);
    }
}

void WorldRenderer::dropSections(ChunkPos pos) {
    dropDraft(pos);
    lightStamps_.erase(pos);
    lightRequested_.erase(pos);
    relightAgain_.erase(pos);
    lightLater_.erase(pos);
}

// After a job ran out of memory the sections and lights it left are made again 2 s later. A failure while the pause runs does not
// push it further: in the Nether failures came faster than that and nothing was ever retried (a broken block stayed drawn).
void WorldRenderer::pauseRetries() {
    const auto now = std::chrono::steady_clock::now();
    if (now >= meshRetryAfter_) meshRetryAfter_ = now + std::chrono::seconds(2);
    // The far terrain gives way to the chunks: it only let go on a failure of its own, so when the heap filled while it held ~9 MB the chunks'
    // meshes and light failed instead (blocks broken but still drawn, placed ones not drawn) and the game ended on the main thread's next one.
    letFarTerrainGo("the chunks ran out of memory");
}

void WorldRenderer::letFarTerrainGo(const char* why) {
    if (!far_) return;
    far_.reset();
    farBackoff_ = 1800 << std::min(farLetGo_++, 5);
    log::line("far terrain: let go for %d s (%s)\n", farBackoff_ / 60, why);
}

// The mesh buffer is full: the furthest section that is further away than `key` lets its place go, if it is big enough; else as many of the furthest
// as it takes. They are meshed again when there is room (deferred_). An edited section used to lose its own place and not be drawn at all, for
// 2 s or more (Ty's Wii at render distance 6: 575 K of 576 K vertices full, beside a redstone machine).
bool WorldRenderer::giveUpFarther(const SectionKey& key, std::uint32_t verts) {
    const int own = distanceTo(key);
    std::vector<std::pair<int, SectionKey>> further;
    for (const auto& [k, s] : sections_) {
        if (const int d = distanceTo(k); s.arenaVerts > 0 && d > own + 1 && (closing_ == 0 || s.page != closing_)) further.emplace_back(d, k);
    }
    std::sort(further.begin(), further.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    roomRetryAfter_ = std::max(roomRetryAfter_, std::chrono::steady_clock::now());  // (full: see refreshReach)
    for (const auto& [d, k] : further) {
        if (sections_.find(k)->second.arenaVerts < verts) continue;
        letSectionGo(k);
        return true;
    }
    for (const auto& [d, k] : further) {  // (packing the buffer brings the pieces together: arenaAllocate)
        if (arenaCapacity_ - (arenaUsed_ - arenaDead_) >= verts) return true;
        letSectionGo(k);
    }
    return arenaCapacity_ - (arenaUsed_ - arenaDead_) >= verts;
}

void WorldRenderer::uploadMesh(MeshResult&& result) {
    const FramePart part(FramePart::kUpload);
    const ChunkPos pos{result.key.x, result.key.z};
    if (chunkOrDraft(pos) == nullptr || !meshRequested_.contains(result.key)) return;                                // gone
    const auto g = meshGen_.find(result.key);
    const std::uint32_t latest = g == meshGen_.end() ? result.gen : g->second;
    std::uint32_t& shown = meshShown_[result.key];
    if (result.gen > latest || result.gen <= shown) return;  // (of a chunk since dropped, or older than what is drawn)
    // A mesh that something has changed since is still newer than the one drawn, so it is shown and the next one awaited. It was thrown away, and beside a
    // fast redstone clock, which changes something before every mesh is done, nothing new was drawn until the clock stopped.
    const bool current = result.gen == latest && result.stamp == stampOf(result.key);
    if (result.gen == latest && !current) {  // made from blocks an edit has changed since: made again
        if (remote_) {  // (in its turn: a lobby's animated blocks change before any mesh of theirs is done)
            meshPending_.erase(result.key);
            if (std::find(changedLater_.begin(), changedLater_.end(), result.key) == changedLater_.end()) changedLater_.push_back(result.key);
        } else {
            // (as urgent as the edit it is for, meshNow: with a chunk's priority it waited behind the first meshes of every new chunk, and a redstone
            // machine changes its section again before most meshes are done, so what was drawn fell a second and more behind)
            requestSectionMesh(result.key, -1.0e7f);
        }
    }
    if (!current && result.failed) return;
    if (current) meshPending_.erase(result.key);  // the latest request for this section is back (even if it has nothing to draw)
    if (result.failed) {  // (out of memory: what is drawn stays; made again after a pause, not at once: retrying every few frames churned the heap)
        deferred_.insert(result.key);
        pauseRetries();
        return;
    }
    // (Chunk Fade: only what was never drawn since its chunk came, and not what somebody just built)
    const bool fadesIn = fadeSeconds_ > 0.0f && shown == 0 && !editAsked_.contains(result.key);
    shown = result.gen;
    if (const auto e = editAsked_.find(result.key); e != editAsked_.end() && e->second.first <= result.gen) {
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - e->second.second).count();
        ++stats_.editsShown;
        stats_.editMillis += ms;
        stats_.editWorst = std::max(stats_.editWorst, ms);
        editAsked_.erase(e);
    }

    auto existing = sections_.find(result.key);
    if (lowMemory_ && !result.vertices.empty() && !reachedRecently(result.key)) {  // out of the camera's reach: not kept (see refreshReach)
        if (existing != sections_.end()) {
            destroySection(existing->second);
            sections_.erase(existing);
        }
        setGrid(result.key, nullptr, result.visibility);
        deferred_.insert(result.key);
        return;
    }
    if (result.vertices.empty() && result.leftOut == 0) {  // nothing to see here any more
        if (existing != sections_.end()) {
            destroySection(existing->second);
            sections_.erase(existing);
        }
        setGrid(result.key, nullptr, result.visibility);  // (but how its faces connect still matters: air lets the view through, rock stops it)
        return;
    }
    GpuSection& s = existing != sections_.end() ? existing->second : sections_[result.key];
    setGrid(result.key, &s, result.visibility);
    meshBytes_ -= static_cast<std::size_t>(s.opaqueVertices + s.cutoutVertices + s.translucentVertices) * sizeof(PackedVertex);
    quadsTotal_ -= static_cast<std::size_t>(s.opaqueVertices + s.cutoutVertices + s.translucentVertices) / 4;
    const auto verts = static_cast<std::uint32_t>(result.vertices.size());
    // Reuse the section's arena space if it still fits; otherwise free it and take a fresh (bigger) region. A mesh that became much
    // smaller (a section that went far away lost its inner leaf faces) gives the extra room back too.
    if (s.arenaVerts < verts || (s.arenaVerts > 256 && verts + verts / 2 < s.arenaVerts)) {
        if (s.arenaVerts > 0) arenaFree(s.page, s.arenaBase, s.arenaVerts);
        s.arenaVerts = 0;  // (its place is gone: packing for the new one must not move it as if it were live, least of all a page's offset in the arena)
        s.page = 0;
        s.arenaBase = verts == 0 ? 0 : arenaAllocate(verts, s.page);  // (none: all its quads face away, facingHidden)
        if (s.arenaBase == kNoArenaRoom && lowMemory_ && giveUpFarther(result.key, verts)) s.arenaBase = arenaAllocate(verts, s.page);
        if (s.arenaBase == kNoArenaRoom) {  // out of memory: not drawn for now, meshed again when the camera's reach is next looked at
            // (not before 2 s: meshing it again at once, every 10 frames, kept the workers making meshes that had nowhere to go,
            // and that churn wore the Wii's heap down until it ran out, in the Nether at RD3)
            // (its own pause: with pauseRetries the light and the edits near the camera waited too, for as long as the buffer was full)
            roomRetryAfter_ = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            letFarTerrainGo("the mesh buffer is full");
            s = {};
            sections_.erase(result.key);
            setGrid(result.key, nullptr, result.visibility);
            deferred_.insert(result.key);
            return;
        }
        s.arenaVerts = verts;
    }
    // The mesh is written into a staging buffer (new storage each time, so nothing has to wait) and copied into the arena by the GPU, in order after
    // the draws already queued. Writing straight into the arena made the driver wait for every frame in flight that was still drawing from it: with
    // vsync that is one frame, without it (hundreds of fps) a queue of them, and each upload became a stall.
    const auto bytes = static_cast<gl::GLsizeiptr>(verts) * static_cast<gl::GLsizeiptr>(sizeof(PackedVertex));
    const auto write = [&](gl::GLenum target, gl::GLintptr at) {
        for (std::size_t i = 0; i < verts; i += result.vertices.kPage) {
            gl::BufferSubData(target, at + static_cast<gl::GLintptr>(i * sizeof(PackedVertex)),
                              static_cast<gl::GLsizeiptr>(std::min(result.vertices.kPage, verts - i) * sizeof(PackedVertex)), &result.vertices[i]);
        }
    };
    static const bool directUpload = std::getenv("FALCON_DIRECT_UPLOAD") != nullptr;  // (the old way, to compare)
    gl::BindBuffer(gl::ARRAY_BUFFER, bufferOf(s.page));
    // (FALCON_LOW_MEM, the Wii: no GPU queue to wait for, and the staging buffer was a heap block as big as the biggest mesh yet, made again
    // on the main thread when a bigger one came: in a heap of holes it failed, and the edit's mesh with it)
    if (directUpload || lowMemory_) {
        write(gl::ARRAY_BUFFER, static_cast<gl::GLintptr>(s.arenaBase) * static_cast<gl::GLintptr>(sizeof(PackedVertex)));
    } else {
        if (stagingBuffer_ == 0) gl::GenBuffers(1, &stagingBuffer_);
        gl::BindBuffer(gl::COPY_READ_BUFFER, stagingBuffer_);
        gl::BufferData(gl::COPY_READ_BUFFER, bytes, nullptr, gl::STREAM_DRAW);
        write(gl::COPY_READ_BUFFER, 0);
        gl::CopyBufferSubData(gl::COPY_READ_BUFFER, gl::ARRAY_BUFFER, 0, static_cast<gl::GLintptr>(s.arenaBase) * static_cast<gl::GLintptr>(sizeof(PackedVertex)), bytes);
    }
    s.opaqueVertices = result.opaqueVertices;
    s.cutoutVertices = result.cutoutVertices;
    s.translucentVertices = result.translucentVertices;
    s.lodFar = result.lodFar, s.plain = result.plain;
    s.lodMatters = result.leafInterior;
    s.leftOut = result.leftOut;
    s.opaqueGroups = result.opaqueGroups;
    s.cutoutGroups = result.cutoutGroups;
    if (fadesIn) s.born = secondsNow();
    s.sorted.reset();
    if (sortTranslucent_ && s.translucentVertices > 4) {
        const std::size_t at = static_cast<std::size_t>(s.opaqueVertices + s.cutoutVertices), quads = static_cast<std::size_t>(s.translucentVertices) / 4;
        auto sorted = std::make_shared<SortedQuads>();
        sorted->centres.resize(quads);
        bool flat[3] = {true, true, true};  // (all in one plane, a lake: no order to keep)
        for (std::size_t q = 0; q < quads; ++q) {
            const PackedVertex &a = result.vertices[at + q * 4], &c = result.vertices[at + q * 4 + 2], &first = result.vertices[at];
            sorted->centres[q] = {static_cast<float>(a.x + c.x) / 2048.0f, static_cast<float>(a.y + c.y) / 2048.0f, static_cast<float>(a.z + c.z) / 2048.0f};
            flat[0] = flat[0] && a.x == first.x && c.x == first.x, flat[1] = flat[1] && a.y == first.y && c.y == first.y, flat[2] = flat[2] && a.z == first.z && c.z == first.z;
        }
        if (!flat[0] && !flat[1] && !flat[2]) s.sorted = std::move(sorted);
    }
    meshBytes_ += result.vertices.size() * sizeof(PackedVertex);
    quadsTotal_ += result.vertices.size() / 4;
}

void WorldRenderer::setLods(const LodSettings& settings) {
    lodSettings_ = settings;
    lodSettings_.enabled = settings.enabled && overworld_ != nullptr && !remote_ && lodsAllowed_;
    if (lodSettings_.enabled && !lod_) {
        std::vector<worldgen::LodTrees> trees;  // what each biome grows, so that the distant forests can be drawn
        if (decorator_) {
            trees.resize(overworld_->biomes().size());
            for (std::size_t i = 0; i < trees.size(); ++i) trees[i] = decorator_->treeFacts(static_cast<worldgen::BiomeId>(i));
        }
        lod_ = std::make_unique<LodRenderer>(overworld_, std::move(trees), pool_, models_);
    }
    if (lod_) lod_->setSettings(lodSettings_);
}

void WorldRenderer::setFarTerrain(bool on) {
    // (asked every frame: one let go for memory stays away for its time. Its wait was forgotten here, so with the mesh buffer full it was made again
    // and let go for every mesh, 1.7 s of the main thread each time on Ty's Wii: 4 fps with LODs on)
    if (on && farWanted_ && !far_ && farBackoff_ > 0) return;
    farWanted_ = on, farBackoff_ = 0;
    on = on && lowMemory_ && overworld_ != nullptr && !remote_ && lodsAllowed_;
    if (!on) {
        far_.reset();
        return;
    }
    if (far_) return;
    std::vector<worldgen::LodTrees> trees;  // (a forest is drawn as leaves)
    if (decorator_) {
        trees.resize(overworld_->biomes().size());
        for (std::size_t i = 0; i < trees.size(); ++i) trees[i] = decorator_->treeFacts(static_cast<worldgen::BiomeId>(i));
    }
    worldgen::LodTreeBlocks realTrees;  // (the decorator's own trees, block by block, in the fine ring)
    if (decorator_)
        realTrees = [decorator = decorator_](int x0, int z0, int size, const std::function<int(int, int)>& groundAt, const std::function<void(int, int, int, bool, int)>& block) {
            decorator->treeBlocks(x0, z0, size, groundAt, block);
        };
    worldgen::LodPlantBlocks realPlants;  // (and its grass, flowers, ... the near tiles draw)
    if (decorator_)
        realPlants = [decorator = decorator_](int x0, int z0, int size, const std::function<std::pair<int, worldgen::LodGround>(int, int)>& groundAt,
                                              const std::function<void(int, int, int, std::uint16_t)>& block) {
            decorator->plantBlocks(x0, z0, size, groundAt, [&](int x, int y, int z, Block b) { block(x, y, z, static_cast<std::uint16_t>(b)); });
        };
    worldgen::LodStructures structures;  // (the world's structures: their blocks, and the ground they flatten)
    if (farPipeline_) {
        structures.heights = [pipeline = farPipeline_](int cx, int cz, std::array<std::int16_t, 256>& h, std::array<std::int16_t, 256>* bottom, std::array<std::int16_t, 256>* under) {
            pipeline->lodHeights(cx, cz, h, bottom, under);
        };
        structures.blocks = [pipeline = farPipeline_, &models = models_](int cx, int cz, const std::array<std::int16_t, 256>& surface,
                                                                          const std::function<void(int, int, int, std::uint16_t, bool)>& block) {
            pipeline->lodStructureBlocks(cx, cz, surface, [&](int x, int y, int z, Block b) {
                const StateRender& state = models.render(b);
                if (state.kind == RenderKind::Nothing) return;
                // (a column: a full block, or an opaque model such as stairs and slabs; the rest drawn as its model)
                block(x, y, z, static_cast<std::uint16_t>(b), state.kind == RenderKind::Cube || (state.kind == RenderKind::Model && state.type == RenderType::Opaque));
            });
        };
    }
    far_ = std::make_unique<FarTerrain>(overworld_, std::move(trees), std::move(realTrees), std::move(realPlants), std::move(structures), pool_, models_, indexBuffer_);
}

void WorldRenderer::update(double playerX, double playerZ, int renderDistance, double uploadBudgetMs) {
    const FramePart part(FramePart::kChunks);
    SlowSteps steps;
    if (lod_ && lodSettings_.enabled) lod_->update(playerX, playerZ, renderDistance, uploadBudgetMs * 0.5);
    const int pcx = chunkOf(static_cast<int>(std::floor(playerX)));
    const int pcz = chunkOf(static_cast<int>(std::floor(playerZ)));
    playerChunkX_ = pcx;
    playerChunkZ_ = pcz;
    wantedRadius_ = renderDistance;
    if (far_) {
        bool settled = true;  // (the 3 x 3 chunks round the player are there)
        for (int dz = -1; dz <= 1 && settled; ++dz)
            for (int dx = -1; dx <= 1 && settled; ++dx) settled = level_.chunk({pcx + dx, pcz + dz}) != nullptr;
        // Out of memory in it (the heap full of chunks when walking fast): its tiles go, ~6 MB the game needs more, and it comes back
        // 30 s later (the Wii's main thread otherwise ends the game on a bad_alloc). ponytail: all tiles at once, not the farthest.
        g_allocMayFail = true;
        try {
            far_->update(pcx, pcz, renderDistance, [this](int cx, int cz) { return drawable(cx, cz) && chunkMeshed({cx, cz}); }, pool_.waiting() == 0, settled);
        } catch (const std::bad_alloc&) {
            letFarTerrainGo("out of memory");
        }
        g_allocMayFail = false;
    } else if (farWanted_ && farBackoff_ > 0 && --farBackoff_ == 0) {
        setFarTerrain(true);
    }
    const bool zoomChanged = refreshZoom(pcx, pcz, renderDistance);
    const bool moved = pcx != lastChunkX_ || pcz != lastChunkZ_ || renderDistance != lastRadius_ || zoomChanged;
    lastChunkX_ = pcx;
    lastChunkZ_ = pcz;
    lastRadius_ = renderDistance;
    if (lowMemory_ && sections_.empty() && arenaUsed_ == 0) arenaPresize(renderDistance);
    if (lowMemory_) {  // (how full the mesh buffer gets: what its size for each render distance is set from)
        static auto lastTold = std::chrono::steady_clock::now();
        static std::size_t most = 0;
        most = std::max(most, arenaUsed_ - arenaDead_);
        if (std::chrono::steady_clock::now() - lastTold > std::chrono::seconds(30)) {
            lastTold = std::chrono::steady_clock::now();
            std::size_t pages = 0, pageLive = 0;
            for (const ArenaPage& p : pages_) pages += p.buffer != 0, pageLive += p.live;
            falcon::log::line("mesh buffer: %zu K of %zu K vertices live (most %zu K), %zu sections; %zu pages, %zu K vertices live in them; %zu sections in reach wait for room; largest hole %zu KB\n", (arenaUsed_ - arenaDead_) >> 10,
                              arenaCapacity_ >> 10, most >> 10, sections_.size(), pages, pageLive >> 10,
                              static_cast<std::size_t>(std::count_if(deferred_.begin(), deferred_.end(), [this](const SectionKey& k) { return reachedRecently(k); })), largestHole() >> 10);
        }
    }
    if (!remote_) updateFocus(playerX, playerZ, moved);

    steps.done("update: mesh buffer");
    // Chunks the workers finished.
    std::vector<ChunkResult> done;
    {
        std::lock_guard<std::mutex> lock(resultsMutex_);
        done.swap(chunkResults_);
    }
    for (ChunkResult& r : done) {
        chunkRequested_.erase(r.pos);
        if (r.chunk == nullptr) continue;  // dropped: the player went elsewhere
        const int dx = r.pos.x - pcx;
        const int dz = r.pos.z - pcz;
        const int stream = streamRadius(renderDistance);
        if (dx * dx + dz * dz <= stream * stream || inZoom(r.pos, true)) acceptChunk(r.pos, std::move(r.chunk));
    }

    // A server's chunks that came (and the ones it says to forget).
    if (remote_) {
        std::vector<ChunkPos> forgotten;
        forgotten.swap(remoteForgets_);
        if (remoteForgetAll_) {  // the old world is gone
            remoteForgetAll_ = false;
            forgotten.clear();
            for (const auto& [loaded, held] : level_.chunks()) forgotten.push_back(loaded);
        }
        for (const ChunkPos& pos : forgotten) {  // (before what comes: a chunk can be sent again right after it was forgotten)
            dropSections(pos);
            level_.removeChunk(pos);
        }
        unpackNearChunks();
        if (moved && !lightLater_.empty()) {  // the player came nearer to chunks left unlit
            std::vector<ChunkPos> waiting(lightLater_.begin(), lightLater_.end());
            lightLater_.clear();
            for (const ChunkPos& pos : waiting) {
                const Chunk* c = level_.chunk(pos);
                requestLight(pos, c != nullptr && c->light != nullptr);  // (already lit once: lit again, its blocks changed since)
            }
        }
    }

    steps.done("update: new chunks");
    refreshDrafts(pcx, pcz, renderDistance);
    steps.done("update: drafts");

    meshRelit();

    // Light the workers finished.
    std::vector<LightResult> lit;
    {
        std::lock_guard<std::mutex> lock(resultsMutex_);
        lit.swap(lightResults_);
    }
    for (LightResult& r : lit) {
        const ChunkPos pos = r.pos;
        applyLight(std::move(r));
        if (relightAgain_.erase(pos) > 0) requestLight(pos, true);
    }
    if (!lightRetry_.empty() && std::chrono::steady_clock::now() >= meshRetryAfter_) {
        std::vector<ChunkPos> again;
        again.swap(lightRetry_);
        for (const ChunkPos pos : again) requestLight(pos, true);
    }

    steps.done("update: light");
    if ((moved || chunksHeldBack_) && !remote_) {
        // A console asks for no more while 16 jobs are out: each light and mesh job holds a copy of the blocks round it (and the chunks it reads
        // alive), so walking faster than the Wii makes chunks filled the heap with queued jobs, and the meshes then failed (chunks there but not
        // drawn). The rest are asked for in a later frame, nearest first as ever. (16 for each worker, 32 at most.)
        const int kMaxJobs = lowMemory_ ? static_cast<int>(std::min(16u * pool_.threadCount(), 32u)) : std::numeric_limits<int>::max();
        chunksHeldBack_ = false;
        // Ask for every missing chunk in range (a ring wider than the drawn one, so the drawn chunks have their
        // neighbours), nearest first; the pool keeps them in that order.
        // Light needs the ring around the drawn chunks, and meshing the ring after that: see streamRadius() for why this is
        // R + 3 (R + 2 left the loading area unfinishable at small render distances).
        const int generateRadius = streamRadius(renderDistance);
        for (const Offset& o : offsetsByDistance()) {
            if (o.d2 > generateRadius * generateRadius) break;
            // Only a chunk within 2 (each way) of a drawn one is needed (its light, then its neighbour's mesh): the circle of R + 3 is ~15% more
            // chunks, and on the Wii every chunk is ~0.5 s of a worker's time.
            const int ex = std::max(std::abs(o.dx) - 2, 0), ez = std::max(std::abs(o.dz) - 2, 0);
            if (lowMemory_ && ex * ex + ez * ez > renderDistance * renderDistance) continue;
            const ChunkPos pos{pcx + o.dx, pcz + o.dz};
            if (level_.chunk(pos) == nullptr && !chunkRequested_.contains(pos)) {
                if (generating_.load() + meshing_.load() + lighting_.load() >= kMaxJobs) {
                    chunksHeldBack_ = true;
                    break;
                }
                requestChunk(pos, chunkScore(pos.x, pos.z));
            }
        }
        // The chunks a zoom looks at, beyond the circle (and the ring that lets them be lit): nearest first, like the rest.
        for (const auto& [pos, d2] : zoomOrder_) {
            if (level_.chunk(pos) == nullptr && !chunkRequested_.contains(pos)) requestChunk(pos, static_cast<float>(d2));
        }
        // Let go of what is now too far away (the chunks of the zoom stay while it lasts).
        std::vector<ChunkPos> unload;
        const int keep = streamRadius(renderDistance) * streamRadius(renderDistance);
        for (const auto& [pos, chunk] : level_.chunks()) {
            const int dx = pos.x - pcx;
            const int dz = pos.z - pcz;
            if (dx * dx + dz * dz > keep && !inZoom(pos, true)) unload.push_back(pos);
        }
        for (const ChunkPos& pos : unload) {
            dropSections(pos);
            const auto found = level_.chunks().find(pos);
            std::shared_ptr<Chunk> gone = found != level_.chunks().end() ? found->second : nullptr;
            level_.removeChunk(pos);
            if (gone) {
                // Not thrown away: kept as a small compressed copy (the worker makes it), for when the player comes back.
                chunkCache_.hold(pos, std::move(gone));
                // First in the queue: a held chunk is whole until packed, and last (as it was) while walking it never was: every chunk left behind stayed
                // in the heap (the Wii ran out after ~4 minutes of walking). Packing is quick next to making a chunk.
                pool_.submit(-2.0e6f, [this, pos] { chunkCache_.pack(pos); });
            }
        }
        // (at RD6 the meshes in view need the other 2 MB more than the chunks left behind do)
        if (lowMemory_ && !remote_) chunkCache_.setBudget(renderDistance > 4 ? 2u << 20 : 4u << 20);
        chunkCache_.trim({pcx, pcz});
        refreshLeafDetail();
    }
    steps.done("update: asking and letting go");
    if (statTick_ % 90 == 0) arenaMaybeShrink();  // (every second or two: after a lower render distance the buffer gets smaller)

    // Finished meshes go to the GPU, a few per frame.
    const auto start = std::chrono::steady_clock::now();
    int uploads = 0;
    for (;;) {
        MeshResult result;
        {
            std::lock_guard<std::mutex> lock(resultsMutex_);
            if (meshResults_.empty()) break;
            auto next = meshResults_.begin();  // (an edit's first: they waited behind the meshes of new chunks for a few ms a frame)
            if (!editAsked_.empty()) next = std::find_if(next, meshResults_.end(), [this](const MeshResult& r) { return editAsked_.contains(r.key); });
            if (next == meshResults_.end()) next = meshResults_.begin();
            result = std::move(*next);
            meshResults_.erase(next);
        }
        uploadMesh(std::move(result));
        ++uploads;
        if (std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() >= uploadBudgetMs) break;
    }

    steps.done("update: uploads");
    if (statTick_ % 2 == 0) arenaTidy();
    arenaGiveWay();
    steps.done("update: tidying");

    stats_.chunksLoaded = static_cast<int>(level_.chunks().size());
    stats_.sectionsLoaded = static_cast<int>(sections_.size());
    stats_.quadsTotal = quadsTotal_;
    stats_.meshBytes = meshBytes_;
    if (statTick_++ % 20 == 0) {
        stats_.levelBytes = level_.memoryBytes();  // walks every chunk: not every frame
        stats_.cachedChunks = chunkCache_.count();
        stats_.cacheBytes = chunkCache_.packedBytes();
    }
    stats_.textureBytes = models_.gpuBytes();
    stats_.jobsWaiting = static_cast<int>(pool_.waiting() + (meshPool_ ? meshPool_->waiting() : 0));
    ++stats_.framesSeen;
    if (chunkCircleReady(renderDistance) < renderDistance * renderDistance) ++stats_.holeFrames;
    stats_.jobsInFlight = generating_.load() + meshing_.load() + lighting_.load();
    const auto stage = [this](Stage s) { return RenderStats::StageTime{static_cast<double>(stageNanos_[s].load()) / 1.0e6, stageJobs_[s].load()}; };
    stats_.terrainTime = stage(kStageTerrain);
    stats_.decorateTime = stage(kStageDecorate);
    stats_.lightTime = stage(kStageLight);
    stats_.meshTime = stage(kStageMesh);
    stats_.packTime = stage(kStagePack);
    stats_.uploadsThisFrame = uploads;
}

void WorldRenderer::receiveChunk(ChunkPos pos, std::function<std::shared_ptr<Chunk>()> unpack) {
    PackedChunk& waiting = packedChunks_[pos];
    waiting = {};
    waiting.unpack = std::make_shared<const std::function<std::shared_ptr<Chunk>()>>(std::move(unpack));
    waiting.serial = ++packedSerial_;
}

void WorldRenderer::unpackNearChunks() {
    std::vector<UnpackedChunk> done;
    {
        const std::lock_guard<std::mutex> lock(resultsMutex_);
        done.swap(unpackedChunks_);
    }
    // The chunk the player stands in is unpacked at once, as the game does: without it the player sinks and walks through walls, and a server
    // that checks the moves pulls them back. (A worker may be a while: it has every other chunk and the meshes to do.)
    if (const auto it = packedChunks_.find({playerChunkX_, playerChunkZ_}); it != packedChunks_.end() && level_.chunk(it->first) == nullptr) {
        const AllocMayFail mayFail;
        try {
            done.insert(done.begin(), UnpackedChunk{it->first, it->second.serial, (*it->second.unpack)(), false});
        } catch (const std::bad_alloc&) {
            pauseRetries();
        }
    }
    for (UnpackedChunk& u : done) {
        const auto it = packedChunks_.find(u.pos);
        if (it == packedChunks_.end() || it->second.serial != u.serial) continue;  // forgotten, or sent again, meanwhile
        if (u.noMemory) {  // (the Wii: asked for again after the pause)
            it->second.asked = false;
            pauseRetries();
            continue;
        }
        const std::map<int, Block> edits = std::move(it->second.edits);
        packedChunks_.erase(it);
        if (!u.chunk) continue;  // (it does not read: logged)
        if (level_.chunk(u.pos) != nullptr) dropSections(u.pos);  // (sent again over the one that is there)
        if (edits_) edits_->applyBiomes(u.pos, *u.chunk);
        acceptChunk(u.pos, std::move(u.chunk));
        beginBatch();
        for (const auto& [at, block] : edits) setBlock(u.pos.x * 16 + (at & 15), kMinY + (at >> 8), u.pos.z * 16 + (at >> 4 & 15), block);
        endBatch();
    }
    if (packedChunks_.empty() || std::chrono::steady_clock::now() < meshRetryAfter_) return;
    const AllocMayFail mayFail;
    for (auto& [pos, waiting] : packedChunks_) {  // (the drawn ones, the ring their light comes from and the one that needs to be there for that)
        if (waiting.asked || std::max(std::abs(pos.x - playerChunkX_), std::abs(pos.z - playerChunkZ_)) > wantedRadius_ + 2) continue;
        ++generating_;
        try {
            pool_.submitAt(pos.x, pos.z, -1.0f, chunkScore(pos.x, pos.z) - 1.0f, [this, pos = pos, serial = waiting.serial, unpack = waiting.unpack] {
                UnpackedChunk result{pos, serial, nullptr, false};
                try {
                    result.chunk = (*unpack)();
                } catch (const std::bad_alloc&) {
                    result.noMemory = true;
                }
                deliver(unpackedChunks_, std::move(result));
                --generating_;
            });
            waiting.asked = true;
        } catch (const std::bad_alloc&) {
            --generating_;
            pauseRetries();
            return;
        }
    }
}

// FALCON_LOW_MEM: the mesh buffer, while empty, sized for the render distance and the dimension.
void WorldRenderer::arenaPresize(int renderDistance) {
    // The Wii: the mesh buffer is made as big as the render distance needs while memory is still in one piece. Growing it later needs
    // the old and the new buffer at once, which the heap seldom has (RD4 filled 6 MB and stopped meshing).
    // (RD2 6 MB, RD3 7.5, RD4 9: RD4's walk peaked at 449K vertices, 7 MB; a full buffer leaves far sections undrawn, not a crash)
    // (no smaller, with more of it in pages that can go back: tried, and by 5 minutes every page given back had been broken up by smaller blocks. RD6 drew
    // 144 K quads then, against 192 K with these 12 MB)
    std::size_t want = kLowMemArena + kLowMemArena / 4 * static_cast<std::size_t>(std::max(0, renderDistance - 2));
#ifndef __3DS__  // (a New 3DS keeps the one buffer, and pages add to it: 15 MB never fitted there, and each trip left a smaller one: 12, 11, 9, 6 MB, then 269 sections undrawn)
    if (!skylight_) want += want / 4;  // (the Nether: rock all the way up, caves everywhere; RD3 wanted ~120K quads in view against the Overworld's ~80K)
#endif
    // Never less than the largest render distance the game allows wants (RD6: 12 MB): a distance raised in play kept the buffer it had started with, and the
    // next world wanted a bigger one than there was in one piece. Always one size, it goes from world to world as it is.
#ifdef __3DS__
    want = kLowMemArena * 2;  // (12 MB whatever the distance: pages add to it)
#endif
    want = std::max(want, kLowMemArena + kLowMemArena / 4 * static_cast<std::size_t>(std::clamp(GameOptions::maxRenderDistance() - 2, 0, 4)));
    // (one try for each size: a size that did not fit, tried again every frame while the new dimension loaded, freed and remade
    // ~9 MB 560 times)
    if (want != arenaCapacity_ && want != arenaWanted_) {
        arenaWanted_ = want;
        gl::BindBuffer(gl::ARRAY_BUFFER, arenaBuffer_);
        gl::BufferData(gl::ARRAY_BUFFER, 0, nullptr, gl::DYNAMIC_DRAW);  // (the old storage goes first)
        // (what fits: the size wanted, else smaller; after a trip the heap may be in pieces. A smaller buffer
        // leaves far sections undrawn; a buffer of none left the game nothing to draw with, and threw)
        g_allocMayFail = true;
        for (const std::size_t size : {want, want * 3 / 4, kLowMemArena, kLowMemArena * 3 / 4, kLowMemArena / 2, std::size_t{0}}) {
            try {
                gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(size * sizeof(PackedVertex)), nullptr, gl::DYNAMIC_DRAW);
                arenaCapacity_ = size;
                break;
            } catch (const std::bad_alloc&) {
            }
        }
        g_allocMayFail = false;
        arenaFloor_ = arenaCapacity_;
        setupArenaVao();
        falcon::log::line("mesh buffer: %zu MB for render distance %d\n", arenaCapacity_ * sizeof(PackedVertex) >> 20, renderDistance);
    }
}

void WorldRenderer::reserveMeshes(int renderDistance) {
    if (lowMemory_) arenaPresize(renderDistance);
}

void WorldRenderer::leaveDimension() {
    pool_.clear();
    pool_.waitIdle();
    if (meshPool_) meshPool_->clear(), meshPool_->waitIdle();
    {  // what the workers made for the old dimension is no use now
        std::lock_guard<std::mutex> lock(resultsMutex_);
        chunkResults_.clear();
        lightResults_.clear();
        lightRetry_.clear();
        meshResults_.clear();
    }
    std::vector<ChunkPos> loaded;
    loaded.reserve(level_.chunks().size());
    for (const auto& entry : level_.chunks()) loaded.push_back(entry.first);
    for (const ChunkPos pos : loaded) {
        dropSections(pos);
        level_.removeChunk(pos);
    }
    while (!drafts_.empty()) dropDraft(drafts_.begin()->first);
    chunkRequested_.clear();
    if (sections_.empty()) arenaUsed_ = arenaDead_ = 0, arenaFree_.clear();  // (all of it free: update() then sizes it for the new dimension, FALCON_LOW_MEM)
    lightRequested_.clear();
    relightAgain_.clear();
    lightLater_.clear();
    lightStamps_.clear();
    editStamps_.clear();
    meshRequested_.clear();
    meshPending_.clear();
    meshGen_.clear();
    meshShown_.clear();
    editAsked_.clear();
    meshTickets_.clear();
    chunkCache_.clear();
    batchTouched_.clear();
    batchEdits_.clear();
    relit_.clear();
    changedAt_.clear();
    changedNow_.clear();
    packedChunks_.clear();
    lateEdits_.clear();
    changedLater_.clear();
    batchLight_.clear();
    batchDepth_ = 0;
    generating_ = 0;
    meshing_ = 0;
    lighting_ = 0;
    lastChunkX_ = 1 << 30;  // (the next update() loads round the player again)
    lastChunkZ_ = 1 << 30;
}

void WorldRenderer::enterDimension(DimensionWorld world) {
    leaveDimension();
    overworld_ = std::move(world.generator);
    decorator_ = std::move(world.decorator);
    farPipeline_ = std::move(world.pipeline);
    decorate_ = std::move(world.decorate);
    makeChunk_ = std::move(world.makeChunk);
    edits_ = std::move(world.edits);
    skylight_ = world.skylight;
    lodsAllowed_ = world.lods;
    far_.reset();  // (another generator: made again by the next setFarTerrain)
    if (lowMemory_ && lastRadius_ > 0) arenaPresize(lastRadius_);  // (now, while the old dimension's memory is just let go: before the loading screen takes any)
    if (!lodsAllowed_) {
        lod_.reset();
        lodSettings_.enabled = false;
    }
}

void WorldRenderer::forgetAllChunks() {
    packedChunks_.clear();
    lateEdits_.clear();
    remoteForgetAll_ = true;
}

void WorldRenderer::forgetChunk(ChunkPos pos) {
    packedChunks_.erase(pos);
    remoteForgets_.push_back(pos);
}

float WorldRenderer::loadProgress(int radius) const {
    const int pcx = playerChunkX_.load();
    const int pcz = playerChunkZ_.load();
    // The game's PrepareSpawnTask: a square of chunks `radius` round the player at FULL (lit; their decoration and their neighbours'
    // terrain come with that), no more: the chunks round the edge are meshed as the rest streams in.
    int total = 0;
    int ready = 0;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            ++total;
            const Chunk* c = level_.chunk({pcx + dx, pcz + dz});
            if (c != nullptr && c->light) ++ready;
        }
    }
    if (total == 0) return 1.0f;
    // Readiness is only about the spawn area (`radius`), not the whole render distance: the rest streams in after the player
    // spawns, as it does in the game. (Before, waiting for every chunk out to the render distance to finish stuck high render
    // distances near 90% for a long time.)
    return static_cast<float>(ready) / static_cast<float>(total);
}

ChunkLoadState WorldRenderer::chunkLoadState(ChunkPos pos) const {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return chunkRequested_.contains(pos) ? ChunkLoadState::Queued : ChunkLoadState::None;
    if (!chunk->light) return ChunkLoadState::Generated;
    return neighborsLit(pos) ? ChunkLoadState::Ready : ChunkLoadState::Lit;
}

std::uint32_t WorldRenderer::meshAsked(int x, int y, int z) const {
    const auto it = meshGen_.find({chunkOf(x), chunkOf(z), sectionOf(y)});
    return it == meshGen_.end() ? 0 : it->second;
}

bool WorldRenderer::meshShows(int x, int y, int z, std::uint32_t asked) const {
    const auto it = meshShown_.find({chunkOf(x), chunkOf(z), sectionOf(y)});
    return (it == meshShown_.end() ? 0 : it->second) >= asked;
}

bool WorldRenderer::sectionReady(int x, int y, int z) const {
    const ChunkPos pos{chunkOf(x), chunkOf(z)};
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return false;
    const int sy = std::clamp((y - kMinY) >> 4, 0, kSectionCount - 1);
    if (!chunk->sections[static_cast<std::size_t>(sy)]) return true;  // air: nothing to draw
    const SectionKey key{pos.x, pos.z, sy};
    return meshRequested_.contains(key) && !meshPending_.contains(key);
}

// Whether every section of the chunk that has anything in it has its mesh (even an empty one) in: what sectionReady asks, for the whole column.
bool WorldRenderer::chunkMeshed(ChunkPos pos) const {
    const Chunk* chunk = level_.chunk(pos);
    if (chunk == nullptr) return false;
    for (int sy = 0; sy < kSectionCount; ++sy) {
        if (!chunk->sections[static_cast<std::size_t>(sy)]) continue;  // air
        const SectionKey key{pos.x, pos.z, sy};
        if (sections_.contains(key)) continue;  // (a section that is being made again, for a neighbour or for the leaf detail, is still drawn from its old mesh: the LODs must not come back under it)
        if (!meshRequested_.contains(key) || meshPending_.contains(key)) return false;
    }
    return true;
}

int WorldRenderer::chunkCircleReady(int radius) {
    const int pcx = playerChunkX_.load(), pcz = playerChunkZ_.load();
    if (pcx == readyCx_ && pcz == readyCz_ && radius == readyFor_ && ++readyAge_ < 6) return readyRadius2_;  // (a few frames old at most)
    readyCx_ = pcx;
    readyCz_ = pcz;
    readyFor_ = radius;
    readyAge_ = 0;
    int firstMissing = radius * radius + 1;  // nothing missing: the whole circle
    for (const Offset& o : offsetsByDistance()) {
        if (o.d2 > radius * radius) break;
        if (!chunkMeshed(ChunkPos{pcx + o.dx, pcz + o.dz})) {
            firstMissing = o.d2;
            break;
        }
    }
    readyRadius2_ = firstMissing - 1;
    return readyRadius2_;
}

bool WorldRenderer::isChunkRendered(int chunkX, int chunkZ) const {
    const int pcx = playerChunkX_.load();
    const int pcz = playerChunkZ_.load();
    const int r = wantedRadius_.load();
    if (r <= 0) return level_.chunk(ChunkPos{chunkX, chunkZ}) != nullptr;
    const int dx = chunkX - pcx;
    const int dz = chunkZ - pcz;
    if (dx * dx + dz * dz > r * r && !inZoom(ChunkPos{chunkX, chunkZ}, false)) return false;  // (the chunks a zoom looks at count as drawn)
    return level_.chunk(ChunkPos{chunkX, chunkZ}) != nullptr;
}

// ---- the zoom cone ----------------------------------------------------------------------------------------------------------------------------------------------

void WorldRenderer::setZoom(double x, double z, float dirX, float dirZ, float halfAngleDegrees, int reachChunks) {
    zoomRequest_.x = x;
    zoomRequest_.z = z;
    const float length = std::sqrt(dirX * dirX + dirZ * dirZ);
    zoomRequest_.dirX = length > 1.0e-4f ? dirX / length : 0.0f;
    zoomRequest_.dirZ = length > 1.0e-4f ? dirZ / length : 1.0f;
    zoomRequest_.halfAngle = halfAngleDegrees;
    zoomRequest_.reach = reachChunks;
}

bool WorldRenderer::inZoom(ChunkPos pos, bool generate) const {
    std::shared_ptr<const ChunkSet> set;
    {
        std::lock_guard<std::mutex> lock(zoomMutex_);
        set = generate ? zoomGenerate_ : zoomWanted_;
    }
    return set != nullptr && set->count(pos) != 0;
}

// Makes the sets of the cone again when what it is made from changed (the chunk the player is in, where the camera looks to 3 degrees, how far and how wide): the chunks beyond the
// render distance whose middle lies inside the cone (a chunk's own half-width, 11 blocks, is added to the angle), and a ring of two round them. At most 2000 chunks.
bool WorldRenderer::refreshZoom(int pcx, int pcz, int renderDistance) {
    const ZoomCone& c = zoomRequest_;
    const bool active = c.reach > renderDistance + 1;
    const int angle = static_cast<int>(std::lround(std::atan2(static_cast<double>(c.dirZ), static_cast<double>(c.dirX)) * 57.29577951308232 / 3.0));
    const std::array<int, 6> key = {active ? 1 : 0, pcx, pcz, active ? angle : 0, active ? c.reach : 0, active ? static_cast<int>(std::lround(c.halfAngle)) : 0};
    if (key == zoomKey_) return false;
    const bool wasActive = zoomKey_[0] == 1;
    zoomKey_ = key;
    zoomReach_ = active ? c.reach : 0;
    auto wanted = std::make_shared<ChunkSet>();
    auto generate = std::make_shared<ChunkSet>();
    zoomOrder_.clear();
    if (active) {
        const double halfAngle = c.halfAngle;
        const int r2 = renderDistance * renderDistance;
        const int reach = c.reach;
        for (int dz = -reach; dz <= reach && wanted->size() < 2000; ++dz) {
            for (int dx = -reach; dx <= reach && wanted->size() < 2000; ++dx) {
                if (dx * dx + dz * dz <= r2 || dx * dx + dz * dz > (reach + 1) * (reach + 1)) continue;
                const double ox = (pcx + dx) * 16.0 + 8.0 - c.x, oz = (pcz + dz) * 16.0 + 8.0 - c.z;
                const double distance = std::sqrt(ox * ox + oz * oz);
                if (distance < 1.0) continue;
                const double cosine = std::clamp((ox * c.dirX + oz * c.dirZ) / distance, -1.0, 1.0);
                const double degrees = std::acos(cosine) * 57.29577951308232;
                const double margin = std::atan2(11.5, distance) * 57.29577951308232;
                if (degrees <= halfAngle + margin) wanted->insert(ChunkPos{pcx + dx, pcz + dz});
            }
        }
        for (const ChunkPos& p : *wanted) {
            for (int rz = -2; rz <= 2; ++rz) {
                for (int rx = -2; rx <= 2; ++rx) generate->insert(ChunkPos{p.x + rx, p.z + rz});
            }
        }
        zoomOrder_.reserve(generate->size());
        for (const ChunkPos& p : *generate) {
            const int dx = p.x - pcx, dz = p.z - pcz;
            if (dx * dx + dz * dz > (renderDistance + 3) * (renderDistance + 3)) zoomOrder_.emplace_back(p, dx * dx + dz * dz);
        }
        std::sort(zoomOrder_.begin(), zoomOrder_.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
    }
    const std::size_t wantedCount = wanted->size();
    {
        std::lock_guard<std::mutex> lock(zoomMutex_);
        zoomWanted_ = std::move(wanted);
        zoomGenerate_ = std::move(generate);
    }
    if (active != wasActive) {
        if (active) falcon::log::info("zoom", "a zoom is up: a cone of %zu chunks beyond the render distance (reach %d chunks, %.0f degrees either side), %zu chunks to make", wantedCount, c.reach, static_cast<double>(c.halfAngle), zoomOrder_.size());
        else falcon::log::info("zoom", "the zoom is down: its chunks go to the cache");
    }
    return true;
}

bool WorldRenderer::isBlockInRenderedChunk(int x, int z) const {
    return isChunkRendered(chunkOf(x), chunkOf(z));
}

bool WorldRenderer::isChunkVisible(int chunkX, int chunkZ) const {
    if (!isChunkRendered(chunkX, chunkZ)) return false;
    if (!visibleChunks_.empty()) {
        const auto& [pos, frame] = visibleChunks_[gridIndex(chunkX, 0, chunkZ) / kSectionCount];
        if (frame == visibleStamp_ && pos == ChunkPos{chunkX, chunkZ}) return true;
    }
    const float ox = static_cast<float>(chunkX * 16 - lastCameraPos_[0]);
    const float oz = static_cast<float>(chunkZ * 16 - lastCameraPos_[2]);
    return lastFrustum_.mayContain({ox, static_cast<float>(kMinY - lastCameraPos_[1]), oz},
                                   {ox + 16.0f, static_cast<float>(kMaxY - lastCameraPos_[1]), oz + 16.0f});
}

}  // namespace falcon

