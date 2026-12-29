#include "falcon/render/particles.hpp"

#include "falcon/gfx/gl.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/hand_renderer.hpp"
#include "entity_draw.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/world/mesher.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <new>
#include <string>

namespace falcon {

Particles::Particles(BlockModels& models) : models_(models) { live_.reserve(512); }

// The picture the bits of a block are cut from: the first quad of the block's model (the game uses the model's "particle" texture,
// which is that same picture for nearly every block), and the tint it gets (grass, leaves).
std::uint16_t Particles::particleLayerOf(Block block, std::array<std::uint8_t, 3>& rgb, int x, int y, int z) {
    auto it = layerOf_.find(stateId(block));
    if (it == layerOf_.end()) {
        const std::vector<ModelQuad> quads = models_.iconQuads(block);
        const LayerTint found = quads.empty() ? LayerTint{0, -1} : LayerTint{quads.front().layer, quads.front().tint};
        it = layerOf_.emplace(stateId(block), found).first;
    }
    rgb = {255, 255, 255};
    if (it->second.tintIndex >= 0) {
        const std::uint32_t c = models_.tintColor(models_.render(block), x, y, z);
        rgb = {static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8), static_cast<std::uint8_t>(c)};
    }
    return it->second.layer;
}

void Particles::blockBroken(Block block, int x, int y, int z, ParticleStatus status) {
    if (status == ParticleStatus::Minimal) return;
    std::array<std::uint8_t, 3> rgb{};
    const std::uint16_t layer = particleLayerOf(block, rgb, x, y, z);
    for (int i = 0; i < 4; ++i) {
        for (int j = 0; j < 4; ++j) {
            for (int k = 0; k < 4; ++k) {
                if (live_.size() >= kMaxParticles) return;
                if (status == ParticleStatus::Decreased && random() < 1.0 / 3.0) continue;  // (LevelRenderer.calculateParticleLevel)
                const double d = (i + 0.5) / 4.0, e = (j + 0.5) / 4.0, f = (k + 0.5) / 4.0;
                // Particle(level, x, y, z, xa, ya, za): the motion is jittered, then set to a random speed, a little upwards.
                double xd = (d - 0.5) + (random() * 2.0 - 1.0) * 0.4;
                double yd = (e - 0.5) + (random() * 2.0 - 1.0) * 0.4;
                double zd = (f - 0.5) + (random() * 2.0 - 1.0) * 0.4;
                const double speed = (random() + random() + 1.0) * 0.15;
                const double length = std::max(1.0e-9, std::sqrt(xd * xd + yd * yd + zd * zd));
                xd = xd / length * speed * 0.4;
                yd = yd / length * speed * 0.4 + 0.1;
                zd = zd / length * speed * 0.4;
                Particle p{};
                p.x = p.xo = x + d;
                p.y = p.yo = y + e;
                p.z = p.zo = z + f;
                p.xd = xd;
                p.yd = yd;
                p.zd = zd;
                p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5));  // TerrainParticle: half the usual size
                p.gravity = 1.0f;
                p.lifetime = static_cast<int>(4.0 / (random() * 0.9 + 0.1));
                p.layer = layer;
                p.uo = static_cast<std::uint8_t>(random() * 3.0);
                p.vo = static_cast<std::uint8_t>(random() * 3.0);
                // TerrainParticle is 0.6 grey, times the block's tint.
                for (int c = 0; c < 3; ++c) p.rgb[static_cast<std::size_t>(c)] = static_cast<std::uint8_t>(rgb[static_cast<std::size_t>(c)] * 153 / 255);
                live_.push_back(p);
            }
        }
    }
}

void Particles::blockBit(Block block, double x, double y, double z, double xd, double yd, double zd) {
    if (live_.size() >= kMaxParticles || blockRegistry().isAir(block)) return;
    std::array<std::uint8_t, 3> rgb{};
    Particle p{};
    p.layer = particleLayerOf(block, rgb, static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = xd;
    p.yd = yd;
    p.zd = zd;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5));
    p.gravity = 1.0f;
    p.lifetime = static_cast<int>(4.0 / (random() * 0.9 + 0.1));
    p.uo = static_cast<std::uint8_t>(random() * 3.0);
    p.vo = static_cast<std::uint8_t>(random() * 3.0);
    for (std::size_t c = 0; c < 3; ++c) p.rgb[c] = static_cast<std::uint8_t>(rgb[c] * 153 / 255);
    live_.push_back(p);
}

namespace {
// How the kinds without code of their own look: half their width, their life in ticks (from, to), the pull on them (up when below 0), the part of their
// speed they keep a tick, their colour (two: something between), and whether they glow.
struct KindTraits {
    const char* name;
    float size;
    int lifeFrom, lifeTo;
    float gravity, keep;
    std::uint32_t rgb, rgb2;
    bool bright;
    bool onePicture = false;  // one of its pictures, picked at random, for its whole life
};
constexpr KindTraits kKinds[] = {
    {"", 0.12f, 12, 30, 0.0f, 0.96f, 0xFFFFFF, 0xFFFFFF, false},  // (any other)
    {"cloud", 0.2f, 20, 60, 0.0f, 0.96f, 0xB3B3B3, 0xFFFFFF, false},
    {"sneeze", 0.15f, 20, 60, 0.0f, 0.96f, 0x33A34C, 0x33A34C, false},
    {"large_smoke", 0.3f, 8, 40, -0.004f, 0.96f, 0x000000, 0x4C4C4C, false},
    {"white_smoke", 0.12f, 8, 40, -0.004f, 0.96f, 0xBAB1C2, 0xFFFFFF, false},
    {"campfire_signal_smoke", 0.35f, 280, 330, -0.0001f, 1.0f, 0xFFFFFF, 0xFFFFFF, false},
    {"dust", 0.1f, 8, 40, 0.0f, 0.96f, 0xFFFFFF, 0xFFFFFF, false},
    {"dust_color_transition", 0.1f, 8, 40, 0.0f, 0.96f, 0xFFFFFF, 0xFFFFFF, false},
    {"dust_plume", 0.12f, 8, 40, 0.4f, 0.92f, 0xA89F91, 0xBAB1A3, false},
    {"dragon_breath", 0.1f, 20, 100, 0.0f, 0.96f, 0xB700D1, 0xDF00FA, false},
    {"end_rod", 0.08f, 60, 72, 0.0125f, 0.91f, 0xFFFFFF, 0xFFF4E6, true},
    {"totem_of_undying", 0.08f, 60, 72, 1.25f, 0.6f, 0x66CC33, 0xCCE633, true},
    {"note", 0.15f, 6, 6, 0.0f, 0.66f, 0xFFFFFF, 0xFFFFFF, false},
    {"small_flame", 0.05f, 12, 36, 0.0f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"flash", 1.8f, 4, 4, 0.0f, 0.0f, 0xFFFFFF, 0xFFFFFF, true},
    {"squid_ink", 0.25f, 12, 36, 0.0f, 0.92f, 0x101010, 0x202020, false},
    {"glow_squid_ink", 0.25f, 12, 36, 0.0f, 0.92f, 0x33D1C4, 0x33D1C4, true},
    {"snowflake", 0.08f, 16, 60, 0.225f, 0.95f, 0xECFAFA, 0xFFFFFF, false},
    {"soul", 0.15f, 14, 40, -0.004f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"sculk_soul", 0.15f, 14, 40, -0.004f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"sculk_charge", 0.15f, 8, 20, 0.0f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"sculk_charge_pop", 0.1f, 6, 10, 0.0f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"sonic_boom", 1.5f, 16, 16, 0.0f, 0.0f, 0xFFFFFF, 0xFFFFFF, true},
    {"shriek", 0.85f, 30, 30, -0.05f, 1.0f, 0xFFFFFF, 0xFFFFFF, true},
    {"glow", 0.08f, 20, 40, 0.0f, 0.96f, 0x99FFCC, 0x149966, true},
    {"wax_on", 0.08f, 20, 40, 0.0f, 0.96f, 0xE88C14, 0xE88C14, true},
    {"wax_off", 0.08f, 20, 40, 0.0f, 0.96f, 0xFFE6FF, 0xFFE6FF, true},
    {"scrape", 0.08f, 20, 40, 0.0f, 0.96f, 0x4A9482, 0x6EC49E, true},
    {"electric_spark", 0.06f, 4, 12, 0.0f, 0.96f, 0xFFE6FF, 0xFFE6FF, true},
    {"spit", 0.15f, 8, 40, 0.5f, 0.9f, 0xE6E6E6, 0xFFFFFF, false},
    {"dolphin", 0.05f, 40, 80, 0.0f, 0.96f, 0x4C80FF, 0x4C99FF, false},
    {"witch", 0.1f, 8, 40, -0.1f, 0.96f, 0x590059, 0xE600E6, false},
    {"infested", 0.1f, 8, 40, -0.1f, 0.96f, 0xFFFFFF, 0xFFFFFF, false},
    {"freezing", 0.12f, 29, 90, 0.075f, 1.0f, 0xFFFFFF, 0xFFFFFF, false, true},  // (FreezingParticle: a flake that hardly drifts and sinks; ponytail: it does not turn)
    {"raid_omen", 0.1f, 8, 40, -0.1f, 0.96f, 0xFFFFFF, 0xFFFFFF, false},
    {"trial_omen", 0.1f, 8, 40, -0.1f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"trial_spawner_detection", 0.15f, 12, 24, -0.1f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"trial_spawner_detection_ominous", 0.15f, 12, 24, -0.1f, 0.96f, 0xFFFFFF, 0xFFFFFF, true},
    {"rain", 0.05f, 8, 40, 0.06f, 0.98f, 0xFFFFFF, 0xFFFFFF, false},
    {"bubble_pop", 0.1f, 4, 4, 0.0f, 0.0f, 0xFFFFFF, 0xFFFFFF, false},
    {"dripping_water", 0.05f, 40, 60, 0.06f, 0.98f, 0x334CFF, 0x334CFF, false},
    {"falling_water", 0.05f, 40, 60, 0.06f, 0.98f, 0x334CFF, 0x334CFF, false},
    {"dripping_dripstone_water", 0.05f, 40, 60, 0.06f, 0.98f, 0x334CFF, 0x334CFF, false},
    {"falling_dripstone_water", 0.05f, 40, 60, 0.06f, 0.98f, 0x334CFF, 0x334CFF, false},
    {"dripping_lava", 0.05f, 40, 60, 0.06f, 0.98f, 0xFF4914, 0xFF4914, true},
    {"falling_lava", 0.05f, 40, 60, 0.06f, 0.98f, 0xFF4914, 0xFF4914, true},
    {"landing_lava", 0.05f, 20, 80, 0.06f, 0.98f, 0xFF4914, 0xFF4914, true},
    {"dripping_dripstone_lava", 0.05f, 40, 60, 0.06f, 0.98f, 0xFF4914, 0xFF4914, true},
    {"falling_dripstone_lava", 0.05f, 40, 60, 0.06f, 0.98f, 0xFF4914, 0xFF4914, true},
    {"dripping_honey", 0.05f, 40, 100, 0.01f, 0.98f, 0x9F800A, 0x9F800A, false},
    {"falling_honey", 0.05f, 40, 60, 0.01f, 0.98f, 0x957F0C, 0x957F0C, false},
    {"landing_honey", 0.05f, 40, 130, 0.0f, 0.98f, 0x857E00, 0x857E00, false},
    {"falling_nectar", 0.05f, 16, 40, 0.007f, 0.98f, 0xEBE3AB, 0xEBE3AB, false},
    {"dripping_obsidian_tear", 0.05f, 40, 60, 0.06f, 0.98f, 0x8208E3, 0x8208E3, true},
    {"falling_obsidian_tear", 0.05f, 40, 60, 0.06f, 0.98f, 0x8208E3, 0x8208E3, true},
    {"landing_obsidian_tear", 0.05f, 28, 140, 0.0f, 0.98f, 0x8208E3, 0x8208E3, true},
};
}  // namespace

bool Particles::generic(const std::string& type, double x, double y, double z, double xd, double yd, double zd, std::uint32_t rgb, float scale) {
    auto found = sheetOf_.find(type);
    if (found == sheetOf_.end()) {
        int at = -1;
        if (const auto text = models_.resources().readText(ResourceLocation("minecraft", "particles/" + type + ".json")); text && sheets_.size() < 255) {
            const nlohmann::json doc = nlohmann::json::parse(*text, nullptr, false);
            Sheet sheet;
            if (doc.is_object() && doc.contains("textures") && doc["textures"].is_array()) {
                for (const nlohmann::json& t : doc["textures"]) {
                    std::string name = t.is_string() ? t.get<std::string>() : std::string();
                    if (name.starts_with("minecraft:")) name.erase(0, 10);
                    if (!name.empty()) sheet.layers.push_back(models_.layerSoon("particle/" + name));
                }
            }
            for (std::size_t i = 1; i < std::size(kKinds); ++i) {
                if (type == kKinds[i].name) sheet.traits = static_cast<int>(i);
            }
            if (!sheet.layers.empty()) {
                at = static_cast<int>(sheets_.size());
                sheets_.push_back(std::move(sheet));
            }
        }
        found = sheetOf_.emplace(type, at).first;
    }
    if (found->second < 0) return false;
    if (live_.size() >= kMaxParticles) return true;
    const Sheet& sheet = sheets_[static_cast<std::size_t>(found->second)];
    const KindTraits& k = kKinds[sheet.traits];
    const double shade = random(), tall = random(), old = random();
    std::uint32_t colour = 0;
    for (int shift = 16; shift >= 0; shift -= 8) {  // (the kind's own colour, times the one given)
        const double from = (k.rgb >> shift) & 255, to = (k.rgb2 >> shift) & 255;
        colour |= static_cast<std::uint32_t>((from + (to - from) * shade) * ((rgb >> shift) & 255) / 255.0) << shift;
    }
    if (k.onePicture) xd += (random() * 2.0 - 1.0) * 0.01, yd += (random() * 2.0 - 1.0) * 0.0025, zd += (random() * 2.0 - 1.0) * 0.01;
    addSprite(x, y, z, xd, yd, zd, sheet.layers[k.onePicture ? static_cast<std::size_t>(random() * static_cast<double>(sheet.layers.size())) % sheet.layers.size() : 0], colour, k.size * scale * static_cast<float>(0.75 + tall * 0.5), k.lifeFrom + static_cast<int>(old * (k.lifeTo - k.lifeFrom + 1)), k.gravity);
    live_.back().spell = false;
    live_.back().kind = Particle::Kind::Sheet;
    live_.back().phase = static_cast<std::uint8_t>(found->second);
    return true;
}

void Particles::itemBit(const std::string& texture, double x, double y, double z, double xa, double ya, double za) {
    if (live_.size() >= kMaxParticles) return;
    // Particle(level, x, y, z, xa, ya, za): a random way, at a random speed, a little upwards; BreakingItemParticle keeps a tenth of it
    // and adds the given motion.
    double xd = xa + (random() * 2.0 - 1.0) * 0.4, yd = ya + (random() * 2.0 - 1.0) * 0.4, zd = za + (random() * 2.0 - 1.0) * 0.4;
    const double speed = (random() + random() + 1.0) * 0.15;
    const double length = std::max(1.0e-9, std::sqrt(xd * xd + yd * yd + zd * zd));
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = xd / length * speed * 0.4 * 0.1 + xa;
    p.yd = (yd / length * speed * 0.4 + 0.1) * 0.1 + ya;
    p.zd = zd / length * speed * 0.4 * 0.1 + za;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5));  // (half the usual size)
    p.gravity = 1.0f;
    p.lifetime = static_cast<int>(4.0 / (random() * 0.9 + 0.1));
    p.layer = models_.layerSoon(texture);
    p.uo = static_cast<std::uint8_t>(random() * 3.0);
    p.vo = static_cast<std::uint8_t>(random() * 3.0);
    p.rgb = {255, 255, 255};
    live_.push_back(p);
}

// CampfireSmokeParticle (the cosy kind): a big puff that rises slowly and drifts a little.
void Particles::addSmoke(double x, double y, double z) {
    if (live_.size() >= kMaxParticles) return;
    if (!smokeLoaded_) {
        for (std::size_t i = 0; i < smokeLayers_.size(); ++i) smokeLayers_[i] = models_.layerSoon("particle/big_smoke_" + std::to_string(i));
        smokeLoaded_ = true;
    }
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.yd = 0.07;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * 3.0);
    p.gravity = 3.0e-6f;
    p.lifetime = static_cast<int>(random() * 50.0) + 80;
    p.layer = smokeLayers_[static_cast<std::size_t>(random() * 12.0) % smokeLayers_.size()];
    p.uo = p.vo = 255;
    p.rgb = {255, 255, 255};
    p.smoke = true;
    live_.push_back(p);
}

void Particles::loadAmbient() {
    if (ambientLoaded_) return;
    for (std::size_t i = 0; i < genericLayers_.size(); ++i) genericLayers_[i] = models_.layerSoon("particle/generic_" + std::to_string(i));
    flameLayer_ = models_.layerSoon("particle/flame");
    soulFlameLayer_ = models_.layerSoon("particle/soul_fire_flame");
    copperFlameLayer_ = models_.layerSoon("particle/copper_fire_flame");
    lavaLayer_ = models_.layerSoon("particle/lava");
    heartLayer_ = models_.layerSoon("particle/heart");
    angryLayer_ = models_.layerSoon("particle/angry");
    for (std::size_t i = 0; i < splashLayers_.size(); ++i) splashLayers_[i] = models_.layerSoon("particle/splash_" + std::to_string(i));
    bubbleLayer_ = models_.layerSoon("particle/bubble");
    bobberLayer_ = models_.layerSoon("entity/fishing/fishing_hook");
    for (std::size_t i = 0; i < sparkLayers_.size(); ++i) sparkLayers_[i] = models_.layerSoon("particle/spark_" + std::to_string(i));
    flashLayer_ = models_.layerSoon("particle/flash");
    dripHangLayer_ = models_.layerSoon("particle/drip_hang");
    dripFallLayer_ = models_.layerSoon("particle/drip_fall");
    dripLandLayer_ = models_.layerSoon("particle/drip_land");
    glitterLayer_ = models_.layerSoon("particle/glitter_4");
    glintLayer_ = models_.layerSoon("particle/glint");
    ambientLoaded_ = true;
}

// FireworkParticles.SparkParticle: gravity 0.1, friction 0.91, three quarters the usual size, 48 to 59 ticks, its picture by age, lit by
// itself. `from` gives its colour (one of the explosion's at random), fade colour, trail and twinkle; null: the rocket's white trail.
void Particles::addSpark(double x, double y, double z, double xd, double yd, double zd, const FireworkExplosion* from) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = xd;
    p.yd = yd;
    p.zd = zd;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * 0.75);
    p.gravity = 0.1f;
    p.lifetime = 48 + static_cast<int>(random() * 12.0);
    p.layer = sparkLayers_[0];
    p.uo = p.vo = 255;
    p.rgb = {255, 255, 255};
    p.smoke = true;
    p.kind = Particle::Kind::Spark;
    const auto bytes = [](std::uint32_t c) { return std::array<std::uint8_t, 3>{static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8), static_cast<std::uint8_t>(c)}; };
    if (from != nullptr) {
        if (!from->colors.empty()) p.rgb = bytes(from->colors[static_cast<std::size_t>(random() * from->colors.size()) % from->colors.size()]);
        if (!from->fadeColors.empty()) {
            p.fade = bytes(from->fadeColors[static_cast<std::size_t>(random() * from->fadeColors.size()) % from->fadeColors.size()]);
            p.hasFade = true;
        }
        p.trail = from->trail;
        p.twinkle = from->twinkle;
    }
    live_.push_back(p);
}

void Particles::fireworks(double x, double y, double z, double xd, double yd, double zd, std::vector<FireworkExplosion> explosions) {
    if (explosions.empty()) return;
    loadAmbient();
    Starter s{x, y, z, xd, yd, zd, std::move(explosions)};
    s.lifetime = static_cast<int>(s.explosions.size()) * 2 - 1;
    for (const FireworkExplosion& e : s.explosions) {
        if (e.twinkle) s.twinkle = true;
    }
    if (s.twinkle) s.lifetime += 15;
    starters_.push_back(std::move(s));
}

// FireworkParticles.Starter.tick: the bang at the start (far past 16 blocks; louder for 3 or more stars), an explosion every other tick
// (createParticleBall / createParticleShape / createParticleBurst, as the game lays them out), the flash in the first colour, the
// twinkle's crackle at the end.
void Particles::tickStarter(Starter& s, double px, double py, double pz) {
    const double dx = s.x - px, dy = s.y - py, dz = s.z - pz;
    const bool far = dx * dx + dy * dy + dz * dz >= 256.0;
    if (s.life == 0 && playSound) {
        bool large = false;
        for (const FireworkExplosion& e : s.explosions) {
            if (e.shape == FireworkExplosion::Shape::LargeBall) large = true;
        }
        playSound(large ? (far ? "entity.firework_rocket.large_blast_far" : "entity.firework_rocket.large_blast") : (far ? "entity.firework_rocket.blast_far" : "entity.firework_rocket.blast"),
                  s.x, s.y, s.z, 20.0f, 0.95f + static_cast<float>(random()) * 0.1f);
    }
    if (s.life % 2 == 0 && static_cast<std::size_t>(s.life / 2) < s.explosions.size()) {
        const FireworkExplosion& e = s.explosions[static_cast<std::size_t>(s.life / 2)];
        const auto spark = [&](double xd, double yd, double zd) { addSpark(s.x, s.y, s.z, xd, yd, zd, &e); };
        const auto ball = [&](double speed, int size) {
            for (int i = -size; i <= size; ++i) {
                for (int j = -size; j <= size; ++j) {
                    for (int k = -size; k <= size; ++k) {
                        const double a = j + (random() - random()) * 0.5, b = i + (random() - random()) * 0.5, c = k + (random() - random()) * 0.5;
                        const double g = std::sqrt(a * a + b * b + c * c) / speed + std::normal_distribution<double>(0.0, 1.0)(rng_) * 0.05;
                        spark(a / g, b / g, c / g);
                        if (i != -size && i != size && j != -size && j != size) k += size * 2 - 1;
                    }
                }
            }
        };
        const auto shape = [&](double speed, const std::vector<std::array<double, 2>>& coords, bool creeper) {
            const double d = coords[0][0], e2 = coords[0][1];
            spark(d * speed, e2 * speed, 0.0);
            const double f = random() * 3.14159265358979, g = creeper ? 0.034 : 0.34;
            for (int i = 0; i < 3; ++i) {
                const double h = f + i * 3.14159265358979 * g;
                double j = d, k = e2;
                for (std::size_t l = 1; l < coords.size(); ++l) {
                    const double m = coords[l][0], n = coords[l][1];
                    for (double o = 0.25; o <= 1.0; o += 0.25) {
                        double p = (j + (m - j) * o) * speed;
                        const double q = (k + (n - k) * o) * speed, r = p * std::sin(h);
                        p *= std::cos(h);
                        for (double t = -1.0; t <= 1.0; t += 2.0) spark(p * t, q, r * t);
                    }
                    j = m;
                    k = n;
                }
            }
        };
        static const std::vector<std::array<double, 2>> kStar = {{0.0, 1.0}, {0.3455, 0.309}, {0.9511, 0.309}, {0.3795918367346939, -0.12653061224489795}, {0.6122448979591837, -0.8040816326530612}, {0.0, -0.35918367346938773}};
        static const std::vector<std::array<double, 2>> kCreeper = {{0.0, 0.2}, {0.2, 0.2}, {0.2, 0.6}, {0.6, 0.6}, {0.6, 0.2}, {0.2, 0.2}, {0.2, 0.0}, {0.4, 0.0}, {0.4, -0.6}, {0.2, -0.6}, {0.2, -0.4}, {0.0, -0.4}};
        switch (e.shape) {
            case FireworkExplosion::Shape::SmallBall: ball(0.25, 2); break;
            case FireworkExplosion::Shape::LargeBall: ball(0.5, 4); break;
            case FireworkExplosion::Shape::Star: shape(0.5, kStar, false); break;
            case FireworkExplosion::Shape::Creeper: shape(0.5, kCreeper, true); break;
            case FireworkExplosion::Shape::Burst: {
                std::normal_distribution<double> gauss(0.0, 1.0);
                const double d = gauss(rng_) * 0.05, e2 = gauss(rng_) * 0.05;
                for (int i = 0; i < 70; ++i) spark(s.xd * 0.5 + gauss(rng_) * 0.15 + d, s.yd * 0.5 + random() * 0.5, s.zd * 0.5 + gauss(rng_) * 0.15 + e2);
                break;
            }
        }
        if (live_.size() < kMaxParticles) {  // FireworkParticles.FlashProvider / OverlayParticle: 4 ticks, up to 7.1 across
            Particle p{};
            p.x = p.xo = s.x;
            p.y = p.yo = s.y;
            p.z = p.zo = s.z;
            p.lifetime = 4;
            p.layer = flashLayer_;
            p.uo = p.vo = 255;
            const std::uint32_t c = e.colors.empty() ? 0x1E1B1Bu : e.colors[0];
            p.rgb = {static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8), static_cast<std::uint8_t>(c)};
            p.smoke = true;
            p.kind = Particle::Kind::Flash;
            live_.push_back(p);
        }
    }
    ++s.life;
    if (s.life > s.lifetime && s.twinkle && playSound) {
        playSound(far ? "entity.firework_rocket.twinkle_far" : "entity.firework_rocket.twinkle", s.x, s.y, s.z, 20.0f, 0.9f + static_cast<float>(random()) * 0.15f);
    }
}

// FlameParticle (RisingParticle): a little jitter in where it starts, hardly any speed, 4 to 44 ticks.
void Particles::addFlame(double x, double y, double z, std::uint16_t layer) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x + (random() - random()) * 0.05;
    p.y = p.yo = y + (random() - random()) * 0.05;
    p.z = p.zo = z + (random() - random()) * 0.05;
    p.xd = (random() * 2.0 - 1.0) * 0.4 * 0.01;
    p.yd = (random() * 2.0 - 1.0) * 0.4 * 0.01;
    p.zd = (random() * 2.0 - 1.0) * 0.4 * 0.01;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0);  // (SingleQuadParticle: 0.2 x 0.5..1, a half width)
    p.lifetime = static_cast<int>(8.0 / (random() * 0.8 + 0.2)) + 4;
    p.layer = layer;
    p.uo = p.vo = 255;
    p.rgb = {255, 255, 255};
    p.smoke = true;
    p.kind = Particle::Kind::Flame;
    live_.push_back(p);
}

// HeartParticle (hearts, and angry_villager half a block higher): the motion it is given is ignored; Particle's own random push at a
// hundredth, 0.1 up, slowed 0.86 a tick through blocks, 16 ticks, 1.5 times the usual size and grown in over its first half tick.
void Particles::addSprite(double x, double y, double z, double xd, double yd, double zd, std::uint16_t layer, std::uint32_t rgb, float size, int lifetime, float gravity) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = xd;
    p.yd = yd;
    p.zd = zd;
    p.size = size;
    p.gravity = gravity;
    p.lifetime = lifetime;
    p.layer = layer;
    p.uo = p.vo = 255;
    p.rgb = {static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8), static_cast<std::uint8_t>(rgb)};
    p.smoke = true;
    p.spell = true;
    live_.push_back(p);
}

// DripParticle: a hanging drop (DripHangParticle: 40 ticks, a fiftieth of the pull, its motion damped to nothing) lets go as a falling one
// (FallAndLandParticle: 64 / (r 0.8 + 0.2) ticks) that lands on the ground (DripLandParticle: 16 / (r 0.8 + 0.2) ticks); a spore blossom's
// spore falls the same but is gone when it lands.
void Particles::addDrip(double x, double y, double z, bool hanging, std::uint32_t rgb, bool lands, bool cooling, float fallGravity) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0);
    p.phase = hanging ? 0 : 1;
    p.gravity = hanging ? 0.06f * 0.02f : fallGravity;
    p.baseSize = fallGravity;  // (the pull once it lets go)
    p.lifetime = hanging ? 40 : static_cast<int>(64.0 / (random() * 0.8 + 0.2));
    p.layer = hanging ? dripHangLayer_ : dripFallLayer_;
    p.uo = p.vo = 255;
    p.rgb = {static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8), static_cast<std::uint8_t>(rgb)};
    p.smoke = true;
    p.lands = lands;
    p.cooling = cooling;
    p.kind = Particle::Kind::Drip;
    live_.push_back(p);
}

// PortalParticle: starts out at its spot plus its motion and is drawn back into the spot ((1 - (2f^2 - f)) of the motion, and up to a block
// above it), growing in (1 - (1 - f)^2) over 40 to 49 ticks; purple of a random brightness.
void Particles::addPortal(double x, double y, double z, double xd, double yd, double zd) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = p.sx = x;
    p.y = p.yo = p.sy = y;
    p.z = p.zo = p.sz = z;
    p.xd = xd;
    p.yd = yd;
    p.zd = zd;
    p.baseSize = static_cast<float>(0.1 * (random() * 0.2 + 0.5));
    p.size = 0.0f;
    const double f = random() * 0.6 + 0.4;
    p.rgb = {static_cast<std::uint8_t>(f * 0.9 * 255), static_cast<std::uint8_t>(f * 0.3 * 255), static_cast<std::uint8_t>(f * 255)};
    p.lifetime = static_cast<int>(random() * 10.0) + 40;
    p.layer = genericLayers_[static_cast<std::size_t>(random() * 8.0) & 7];
    p.uo = p.vo = 255;
    p.smoke = true;
    p.kind = Particle::Kind::Portal;
    live_.push_back(p);
}

// SuspendedParticle as the spore blossom's air spores (SporeBlossomAirProvider): an eighth lower, Particle's random push mostly downward,
// no friction or collision, a hundredth of the pull, 500 to 1000 ticks, green.
void Particles::addSporeAir(double x, double y, double z) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y - 0.125;
    p.z = p.zo = z;
    double xd = (random() * 2.0 - 1.0) * 0.4, yd = -0.8 + (random() * 2.0 - 1.0) * 0.4, zd = (random() * 2.0 - 1.0) * 0.4;  // (Particle(x, y, z, xd, yd, zd))
    const double speed = (random() + random() + 1.0) * 0.15, d = std::sqrt(xd * xd + yd * yd + zd * zd);
    p.xd = xd / d * speed * 0.4;
    p.yd = yd / d * speed * 0.4 + 0.1;
    p.zd = zd / d * speed * 0.4;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * (random() * 0.6 + 0.6));
    p.gravity = 0.01f;
    p.lifetime = 500 + static_cast<int>(random() * 501.0);
    p.layer = dripFallLayer_;
    p.uo = p.vo = 255;
    p.rgb = {82, 128, 56};
    p.smoke = true;
    p.kind = Particle::Kind::Suspended;
    live_.push_back(p);
}

void Particles::addHeart(double x, double y, double z, std::uint16_t layer) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    double xd = (random() * 2.0 - 1.0) * 0.4, yd = (random() * 2.0 - 1.0) * 0.4, zd = (random() * 2.0 - 1.0) * 0.4;
    const double r0 = random(), r1 = random();
    const double f = (r0 + r1 + 1.0) * 0.15, len = std::max(1e-9, std::sqrt(xd * xd + yd * yd + zd * zd));
    p.xd = xd / len * f * 0.4 * 0.01;
    p.yd = (yd / len * f * 0.4 + 0.1) * 0.01 + 0.1;
    p.zd = zd / len * f * 0.4 * 0.01;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * 1.5);
    p.lifetime = 16;
    p.layer = layer;
    p.uo = p.vo = 255;
    p.rgb = {255, 255, 255};
    p.smoke = true;
    p.kind = Particle::Kind::Heart;
    live_.push_back(p);
}

// WakeParticle (fishing: the line of a fish coming, splash_0..3 by age, on the water), SplashParticle (WaterDropParticle at 0.04 gravity:
// splash_0..3, hopping up and falling; along the given way when only sideways motion is given), BubbleParticle (bubble, a fifth to four
// fifths the size, rising, gone out of water). 8 / (0.2..1) ticks each.
void Particles::addWater(Particle::Kind kind, double x, double y, double z, double xa, double ya, double za) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0);
    p.lifetime = static_cast<int>(8.0 / (random() * 0.8 + 0.2));
    p.uo = p.vo = 255;
    p.rgb = {255, 255, 255};
    p.smoke = true;
    p.kind = kind;
    const double jx = (random() * 2.0 - 1.0) * 0.4 * 0.01, jz = (random() * 2.0 - 1.0) * 0.4 * 0.01;  // (Particle's own little push)
    if (kind == Particle::Kind::Wake) {
        p.layer = splashLayers_[0];
        p.xd = xa;
        p.yd = ya;
        p.zd = za;
    } else if (kind == Particle::Kind::Splash) {
        p.layer = splashLayers_[static_cast<std::size_t>(random() * 4.0) % 4];
        p.gravity = 0.04f;
        if (ya == 0.0 && (xa != 0.0 || za != 0.0)) {
            p.xd = xa;
            p.yd = 0.1;
            p.zd = za;
        } else {
            p.xd = (xa + jx) * 0.3;
            p.yd = random() * 0.2 + 0.1;
            p.zd = (za + jz) * 0.3;
        }
    } else {
        p.layer = bubbleLayer_;
        p.size *= static_cast<float>(random() * 0.6 + 0.2);
        p.xd = xa * 0.2 + (random() * 2.0 - 1.0) * 0.02;
        p.yd = ya * 0.2 + (random() * 2.0 - 1.0) * 0.02;
        p.zd = za * 0.2 + (random() * 2.0 - 1.0) * 0.02;
    }
    live_.push_back(p);
}

void Particles::bobber(const std::array<double, 3>& was, const std::array<double, 3>& at) {
    loadAmbient();
    Particle* b = nullptr;
    for (Particle& p : live_) {
        if (p.kind == Particle::Kind::Bobber) b = &p;
    }
    if (b == nullptr) {
        Particle p{};
        p.kind = Particle::Kind::Bobber;
        p.size = 0.25f;
        p.layer = bobberLayer_;
        p.uo = p.vo = 255;
        p.rgb = {255, 255, 255};
        p.smoke = true;
        live_.push_back(p);
        b = &live_.back();
    }
    b->xo = was[0], b->yo = was[1], b->zo = was[2];
    b->x = at[0], b->y = at[1], b->z = at[2];
    b->age = 0;
    b->lifetime = 2;
}

// SmokeParticle (BaseAshSmokeParticle with 0.1 of its own speed, grey 0 to 0.3, gravity -0.1: it rises faster and faster).
void Particles::addAshSmoke(double x, double y, double z, double xa, double ya, double za) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = (random() * 2.0 - 1.0) * 0.4 * 0.1 + xa;
    p.yd = (random() * 2.0 - 1.0) * 0.4 * 0.1 + ya;
    p.zd = (random() * 2.0 - 1.0) * 0.4 * 0.1 + za;
    const auto grey = static_cast<std::uint8_t>(random() * 0.3 * 255.0);
    p.rgb = {grey, grey, grey};
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * 0.75);
    p.lifetime = std::max(1, static_cast<int>(8.0 / (random() * 0.8 + 0.2)));
    p.gravity = -0.1f;
    p.layer = genericLayers_[7];
    p.uo = p.vo = 255;
    p.smoke = true;
    p.kind = Particle::Kind::AshSmoke;
    live_.push_back(p);
}

// CritParticle: thrown at 0.4 of (xa, ya, za), slowed by 0.7 a tick, yellowing as it goes.
void Particles::addCrit(double x, double y, double z, double xa, double ya, double za, std::uint16_t layer, std::array<double, 3> tint) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = (random() * 2.0 - 1.0) * 0.04 + xa * 0.4;
    p.yd = (random() * 2.0 - 1.0) * 0.04 + ya * 0.4;
    p.zd = (random() * 2.0 - 1.0) * 0.04 + za * 0.4;
    const double grey = (random() * 0.3 + 0.6) * 255.0;
    for (std::size_t c = 0; c < 3; ++c) p.rgb[c] = static_cast<std::uint8_t>(grey * tint[c]);
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * 0.75);
    p.lifetime = std::max(1, static_cast<int>(6.0 / (random() * 0.8 + 0.6)));
    p.gravity = 0.5f;
    p.layer = layer;
    p.uo = p.vo = 255;
    p.smoke = true;
    p.kind = Particle::Kind::Crit;
    live_.push_back(p);
}

void Particles::hitBurst(const char* type, double x, double y, double z, double width, double height, int tries) {
    for (int i = 0; i < tries; ++i) {  // (a blow's: sixteen a tick for three ticks, here at once)
        const double d = random() * 2.0 - 1.0, e = random() * 2.0 - 1.0, f = random() * 2.0 - 1.0;
        if (d * d + e * e + f * f <= 1.0) spawn(type, x + d * width * 0.25, y + e * height * 0.25, z + f * width * 0.25, d, e + 0.2, f);
    }
}

// FallingLeavesParticle: a leaf off the underside of leaves, drifting down and off to one side for 15 seconds at most.
void Particles::addLeaf(const std::string& leaves, double x, double y, double z, std::array<std::uint8_t, 3> rgb) {
    if (live_.size() >= kMaxParticles) return;
    const bool cherry = leaves == "cherry_leaves", pale = leaves == "pale_oak_leaves", poplar = leaves.find("poplar") != std::string::npos;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.layer = models_.layerSoon(poplar ? "particle/" + leaves.substr(0, leaves.size() - 7) + "_" + std::to_string(1 + static_cast<int>(random() * 4.0))
                                      : std::string("particle/") + (cherry ? "cherry_" : pale ? "pale_oak_" : "leaf_") + std::to_string(static_cast<int>(random() * 12.0)));
    p.rgb = cherry || pale || poplar ? std::array<std::uint8_t, 3>{255, 255, 255} : rgb;
    p.size = static_cast<float>((random() < 0.5 ? 0.05 : 0.075) * (cherry ? 1.0 : 2.0));
    p.yd = cherry ? 0.0 : -0.021;
    p.gravity = cherry ? 7.5e-4f : 2.1e-4f;
    p.lifetime = 300;
    constexpr double kTurn = 6.28318530718;
    const double r = random();
    p.sx = cherry ? r * kTurn / 6.0 : 0.0;                           // (FallingParticle: a cherry leaf drifts one way,
    p.baseSize = cherry ? 0.0f : static_cast<float>((1000.0 + r * 3000.0) * kTurn / 360.0);  // the others swirl, this fast)
    p.sy = (random() < 0.5 ? -1.0 : 1.0) * kTurn / 12.0;             // (its spin, and how that grows, in turns of a second)
    p.sz = (random() < 0.5 ? -1.0 : 1.0) * kTurn / 72.0;
    p.uo = p.vo = 255;
    p.smoke = true;
    p.kind = Particle::Kind::Leaf;
    live_.push_back(p);
}

// FlyTowardsPositionParticle (enchant): a letter of the alphabet of the enchanting table, from (x, y, z) plus its way to (x, y, z).
void Particles::addLetter(double x, double y, double z, double xd, double yd, double zd) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.sx = x, p.sy = y, p.sz = z;
    p.x = p.xo = x + xd;
    p.y = p.yo = y + yd;
    p.z = p.zo = z + zd;
    p.xd = xd, p.yd = yd, p.zd = zd;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.2));
    const double f = random() * 0.6 + 0.4;
    p.rgb = {static_cast<std::uint8_t>(f * 0.9 * 255), static_cast<std::uint8_t>(f * 0.9 * 255), static_cast<std::uint8_t>(f * 255)};
    p.lifetime = static_cast<int>(random() * 10.0) + 30;
    p.layer = models_.layerSoon(std::string("particle/sga_") + static_cast<char>('a' + static_cast<int>(random() * 26.0)));
    p.uo = p.vo = 255;
    p.smoke = true;
    p.kind = Particle::Kind::Letter;
    live_.push_back(p);
}

// LavaParticle: thrown up 0.05 to 0.45, bigger or smaller, 20 to 80 ticks, falling.
void Particles::addLava(double x, double y, double z) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = (random() * 2.0 - 1.0) * 0.4 * 0.8;
    p.zd = (random() * 2.0 - 1.0) * 0.4 * 0.8;
    p.yd = random() * 0.4 + 0.05;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * (random() * 2.0 + 0.2));
    p.lifetime = static_cast<int>(16.0 / (random() * 0.8 + 0.2));
    p.gravity = 0.75f;
    p.layer = lavaLayer_;
    p.uo = p.vo = 255;
    p.rgb = {255, 255, 255};
    p.smoke = true;
    p.kind = Particle::Kind::Lava;
    live_.push_back(p);
}

// Block.animateTick of the blocks that make particles on their own: TorchBlock / WallTorchBlock (smoke and a flame at the wick),
// AbstractFurnaceBlock subclasses when lit (a crackle now and then; smoke, and a flame for the furnace, at the front), LavaFluid (pops
// from a surface open to the sky... or to air), and the rest below.
// The states the branches of animateTick below start from, all of them (keep the two together): every one of those tests looks at the
// state alone, so the answer is kept per state and most blocks (stone, dirt, grass) leave at once instead of going down the list of names.
bool Particles::mayAnimate(Block b) {
    const BlockRegistry& registry = blockRegistry();
    if (animates_.size() != registry.stateCount()) animates_.assign(registry.stateCount(), 0);
    const std::size_t id = stateId(b);
    if (id >= animates_.size()) return true;
    if (animates_[id] == 0) {
        const StateInfo& info = registry.state(b);
        const std::string& name = registry.type(b).name;
        const bool lit = registry.get(b, "lit") == "true";
        const bool maybe = (name.ends_with("torch") && (lit || name.find("redstone") == std::string::npos)) || (name == "repeater" && registry.get(b, "powered") == "true") ||
                           (name == "lever" && registry.get(b, "powered") == "true") || name == "brewing_stand" || name == "ender_chest" ||
                           (name == "respawn_anchor" && registry.get(b, "charges") != "0") || (name.ends_with("campfire") && lit) || name == "dead_bush" ||
                           name == "short_dry_grass" || name == "tall_dry_grass" || name == "sand" || name == "red_sand" || name == "open_eyeblossom" || name == "dried_ghast" ||
                           (name == "creaking_heart" && registry.get(b, "creaking_heart_state") == "awake") || registry.get(b, "sculk_sensor_phase") == "active" ||
                           ((name == "furnace" || name == "blast_furnace" || name == "smoker") && lit) || name == "redstone_wire" ||
                           (name.ends_with("redstone_ore") && lit) ||
                           ((name == "candle" || name.ends_with("_candle") || name.ends_with("candle_cake")) && lit) || name == "trial_spawner" ||
                           name == "vault" || name == "fire" || name == "soul_fire" || name == "nether_portal" || name == "end_rod" ||
                           name == "spore_blossom" || name.ends_with("_leaves") || name == "enchanting_table" || name == "crying_obsidian" || name == "firefly_bush" ||
                           name == "ice_crystal" || name == "ice" || ((name == "pointed_dripstone" || name == "icicle") && registry.get(b, "vertical_direction") == "down" && registry.get(b, "thickness") == "tip") ||
                           ((name == "beehive" || name == "bee_nest") && registry.get(b, "honey_level") == "5") || info.has(kStateLiquid) || info.has(kStateWater) || name == "lava";
        animates_[id] = maybe ? 2 : 1;
    }
    return animates_[id] == 2;
}

void Particles::animateTick(const WorldRenderer& world, int x, int y, int z) {
    const Block b = world.level().block(x, y, z);
    const BlockRegistry& registry = blockRegistry();
    const StateInfo& info = registry.state(b);
    if (info.has(kStateAir) || !mayAnimate(b)) return;
    const std::string& name = registry.type(b).name;
    if (name.ends_with("_leaves")) {  // LeavesBlock.animateTick: a leaf falls off now and then where there is room under it (and rain drips, below)
        if (random() < (name == "cherry_leaves" ? 0.1 : name == "pale_oak_leaves" ? 0.02 : 0.01) &&
            !registry.state(world.level().block(x, y - 1, z)).has(kStateFullCollision)) {
            std::array<std::uint8_t, 3> rgb{};
            (void)particleLayerOf(b, rgb, x, y, z);
            addLeaf(name, x + random(), y - 0.05, z + random(), rgb);
        }
        if (!info.has(kStateWater)) return;
    }
    const auto oneIn = [&](int n) { return static_cast<int>(random() * n) == 0; };
    const auto sound = [&](const char* event, float volume, float pitch) {
        if (playSound) playSound(event, x + 0.5, y + 0.5, z + 0.5, volume, pitch);
    };
    const auto facing = [&] {
        const std::string_view f = registry.get(b, "facing");
        return std::array<int, 2>{f == "east" ? 1 : f == "west" ? -1 : 0, f == "south" ? 1 : f == "north" ? -1 : 0};
    };
    const auto under = [&]() -> const std::string& { return registry.type(world.level().block(x, y - 1, z)).name; };
    const auto dust = [&](double px, double py, double pz, std::uint32_t rgb, float scale) {
        loadAmbient();
        const std::uint16_t layer = genericLayers_[static_cast<std::size_t>(random() * 8.0) % genericLayers_.size()];
        addSprite(px, py, pz, 0.0, 0.0, 0.0, layer, rgb, 0.1f * scale, 8 + static_cast<int>(random() * 24.0), 0.0f);
    };
    const auto jitter = [&] { return (random() - 0.5) * 0.2; };
    if (name == "redstone_torch" || name == "redstone_wall_torch") {  // RedstoneTorchBlock / RedstoneWallTorchBlock.animateTick
        const auto f = name == "redstone_torch" ? std::array<int, 2>{0, 0} : facing();
        const double px = x + 0.5 - 0.27 * f[0] + jitter(), py = y + 0.7 + (name == "redstone_torch" ? 0.0 : 0.22) + jitter(), pz = z + 0.5 - 0.27 * f[1] + jitter();
        dust(px, py, pz, 0xFF0000, 1.0f);
        return;
    }
    if (name == "repeater") {  // RepeaterBlock.animateTick: at the one torch or the other
        const auto f = facing();
        const double off = (random() < 0.5 ? -5.0 : std::atoi(std::string(registry.get(b, "delay")).c_str()) * 2.0 - 1.0) / 16.0;
        const double px = x + 0.5 + jitter() + off * f[0], py = y + 0.4 + jitter(), pz = z + 0.5 + jitter() + off * f[1];
        dust(px, py, pz, 0xFF0000, 1.0f);
        return;
    }
    if (name == "lever") {  // LeverBlock.animateTick
        if (random() >= 0.25) return;
        const auto f = facing();
        const std::string_view face = registry.get(b, "face");
        const int up = face == "floor" ? 1 : face == "ceiling" ? -1 : 0;
        const double out = up == 0 ? 0.3 : 0.1;  // (0.1 away from the way it faces, 0.2 toward what it is on)
        dust(x + 0.5 - out * f[0], y + 0.5 - 0.2 * up, z + 0.5 - out * f[1], 0xFF0000, 0.5f);
        return;
    }
    if (name == "brewing_stand") {  // BrewingStandBlock.animateTick
        loadAmbient();
        const double px = x + 0.4 + random() * 0.2, py = y + 0.7 + random() * 0.3, pz = z + 0.4 + random() * 0.2;
        addAshSmoke(px, py, pz, 0.0, 0.0, 0.0);
        return;
    }
    if (name == "ender_chest") {  // EnderChestBlock.animateTick: motes homing in on it
        loadAmbient();
        for (int i = 0; i < 3; ++i) {
            const int j = random() < 0.5 ? -1 : 1, k = random() < 0.5 ? -1 : 1;
            const double py = y + random(), xd = random() * j, yd = (random() - 0.5) * 0.125, zd = random() * k;
            addPortal(x + 0.5 + 0.25 * j, py, z + 0.5 + 0.25 * k, xd, yd, zd);
        }
        return;
    }
    if (name == "respawn_anchor") {  // RespawnAnchorBlock.animateTick: its hum, and motes off its top
        if (oneIn(100)) sound("block.respawn_anchor.ambient", 1.0f, 1.0f);
        const double px = x + random(), pz = z + random();
        (void)spawn("reverse_portal", px, y + 1.0, pz, 0.0, random() * 0.04, 0.0);
        return;
    }
    if (name.ends_with("campfire")) {  // CampfireBlock.animateTick: the crackle; sparks from the one that is not of soul fire
        if (oneIn(10)) {
            const float volume = 0.5f + static_cast<float>(random());
            sound("block.campfire.crackle", volume, static_cast<float>(random()) * 0.7f + 0.6f);
        }
        if (name == "campfire" && oneIn(5)) {
            loadAmbient();
            addLava(x + 0.5, y + 0.5, z + 0.5);
        }
        return;
    }
    // AmbientDesertBlockSoundsPlayer: dry plants on two blocks of sand or terracotta rustle, and sand with sand round it whispers
    const auto desert = [&](int bx, int by, int bz, bool sandOnly) {
        const std::string& n = registry.type(world.level().block(bx, by, bz)).name;
        return n == "sand" || n == "red_sand" || (!sandOnly && n.ends_with("terracotta") && n.find("glazed") == std::string::npos);
    };
    if (name == "dead_bush" || name == "short_dry_grass" || name == "tall_dry_grass") {
        if (oneIn(name == "dead_bush" ? 130 : 200) && desert(x, y - 1, z, false) && desert(x, y - 2, z, false)) sound(name == "dead_bush" ? "block.deadbush.idle" : "block.dry_grass.ambient", 1.0f, 1.0f);
        return;
    }
    if (name == "sand" || name == "red_sand") {
        if (!oneIn(2100) || !registry.state(world.level().block(x, y + 1, z)).has(kStateAir)) return;
        int round = 0;  // (the ground eight blocks off each way: sand on three sides of it at least)
        for (const auto& d : {std::array<int, 2>{8, 0}, std::array<int, 2>{-8, 0}, std::array<int, 2>{0, 8}, std::array<int, 2>{0, -8}}) {
            for (int dy = 5; dy >= -5; --dy) {
                if (registry.state(world.level().block(x + d[0], y + dy, z + d[1])).has(kStateAir)) continue;
                round += desert(x + d[0], y + dy, z + d[1], true) ? 1 : 0;
                break;
            }
        }
        if (round >= 3) sound("block.sand.idle", 1.0f, 1.0f);
        return;
    }
    if (name == "open_eyeblossom") {  // EyeblossomBlock.animateTick
        if (oneIn(700) && under() == "pale_moss_block") sound("block.eyeblossom.idle", 1.0f, 1.0f);
        return;
    }
    if (name == "creaking_heart") {  // CreakingHeartBlock.animateTick
        if (oneIn(16)) sound("block.creaking_heart.idle", 1.0f, 1.0f);
        return;
    }
    if (name == "dried_ghast") {  // DriedGhastBlock.animateTick
        const bool wet = info.has(kStateWater);
        if (oneIn(40) && (wet || under() == "soul_sand" || under() == "soul_soil")) sound(wet ? "block.dried_ghast.ambient_water" : "block.dried_ghast.ambient", 1.0f, 1.0f);
        if (oneIn(6)) (void)spawn(wet ? "happy_villager" : "white_smoke", x + 0.5 + (random() - 0.5), y + 0.6, z + 0.5 + (random() - 0.5), 0.0, 0.02, 0.0);
        if (!wet) return;
    }
    if (name.ends_with("sculk_sensor")) {  // SculkSensorBlock.animateTick: listening, dust off one of its sides
        const int side = static_cast<int>(random() * 6.0);
        if (side > 3) return;
        static constexpr int kOut[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        const double along = random();
        dust(kOut[side][0] == 0 ? x + along : x + 0.5 + kOut[side][0] * 0.6, y + 0.25, kOut[side][1] == 0 ? z + along : z + 0.5 + kOut[side][1] * 0.6, 0x39D6E0, 1.0f);
        if (!info.has(kStateWater)) return;
    }
    if (name.ends_with("torch")) {
        double tx = x + 0.5, ty = y + 0.7, tz = z + 0.5;
        if (name.find("wall_torch") != std::string::npos) {  // WallTorchBlock: out from the wall it hangs on
            const std::string_view f = registry.get(b, "facing");
            const int dx = f == "east" ? 1 : f == "west" ? -1 : 0, dz = f == "south" ? 1 : f == "north" ? -1 : 0;
            tx -= 0.27 * dx;  // (the opposite of the facing)
            tz -= 0.27 * dz;
            ty += 0.22;
        }
        loadAmbient();
        addAshSmoke(tx, ty, tz, 0.0, 0.0, 0.0);
        addFlame(tx, ty, tz, name.rfind("soul", 0) == 0 ? soulFlameLayer_ : name.rfind("copper", 0) == 0 ? copperFlameLayer_ : flameLayer_);
        return;
    }
    if ((name == "furnace" || name == "blast_furnace" || name == "smoker") && registry.get(b, "lit") == "true") {
        const double cx = x + 0.5, cz = z + 0.5;
        if (random() < 0.1 && playSound) {
            playSound(name == "furnace" ? "block.furnace.fire_crackle" : name == "smoker" ? "block.smoker.smoke" : "block.blastfurnace.fire_crackle", cx, y, cz, 1.0f, 1.0f);
        }
        const std::string_view f = registry.get(b, "facing");
        const int dx = f == "east" ? 1 : f == "west" ? -1 : 0, dz = f == "south" ? 1 : f == "north" ? -1 : 0;
        const double side = random() * 0.6 - 0.3;
        const double ox = dx != 0 ? dx * 0.52 : side, oz = dz != 0 ? dz * 0.52 : side;
        const double oy = name == "furnace" ? random() * 6.0 / 16.0 : name == "smoker" ? random() * 6.0 / 16.0 : random() * 9.0 / 16.0;
        loadAmbient();
        if (name == "smoker") {  // SmokerBlock: smoke on top
            addAshSmoke(cx, y + 1.1, cz, 0.0, 0.0, 0.0);
            return;
        }
        addAshSmoke(cx + ox, y + oy, cz + oz, 0.0, 0.0, 0.0);
        if (name == "furnace") addFlame(cx + ox, y + oy, cz + oz, flameLayer_);
        return;
    }
    loadAmbient();
    const auto generic = [&] { return genericLayers_[static_cast<std::size_t>(random() * 8.0) % genericLayers_.size()]; };
    if (name.ends_with("redstone_ore")) {  // RedStoneOreBlock.spawnParticles: red dust just off each open face
        for (int f = 0; f < 6; ++f) {
            const int axis = f / 2, step = f % 2 == 0 ? 1 : -1;
            int n[3] = {x, y, z};
            n[axis] += step;
            if (registry.state(world.level().block(n[0], n[1], n[2])).has(kStateFullCollision)) continue;
            double at[3] = {x + random(), y + random(), z + random()};
            at[axis] = (axis == 0 ? x : axis == 1 ? y : z) + 0.5 + 0.5625 * step;
            addSprite(at[0], at[1], at[2], 0.0, 0.0, 0.0, generic(), 0xFF0000, 0.1f, 8 + static_cast<int>(random() * 24.0), 0.0f);
        }
        return;
    }
    if (name == "redstone_wire") {  // RedStoneWireBlock.animateTick: dust in its power's red along the wire
        const int power = std::atoi(std::string(registry.get(b, "power")).c_str());
        if (power > 0 && random() < 0.25) {
            const double f = power / 15.0;
            const double r = f * 0.6 + 0.4, g = std::clamp(f * f * 0.7 - 0.5, 0.0, 1.0), bl = std::clamp(f * f * 0.6 - 0.7, 0.0, 1.0);
            const std::uint32_t rgb = static_cast<std::uint32_t>(r * 255) << 16 | static_cast<std::uint32_t>(g * 255) << 8 | static_cast<std::uint32_t>(bl * 255);
            addSprite(x + 0.2 + random() * 0.6, y + 0.0625, z + 0.2 + random() * 0.6, 0.0, 0.0, 0.0, generic(), rgb, 0.1f, 8, 0.0f);
        }
        return;
    }
    if ((name == "candle" || name.ends_with("_candle") || name.ends_with("candle_cake")) && registry.get(b, "lit") == "true") {
        // AbstractCandleBlock.animateTick: a small flame at each wick, smoke now and then
        const bool cake = name.ends_with("candle_cake");
        const int n = cake ? 1 : std::max(1, std::atoi(std::string(registry.get(b, "candles")).c_str()));
        static constexpr double kWick[4][4][3] = {{{0.5, 0.5, 0.5}}, {{0.375, 0.44, 0.5}, {0.625, 0.5, 0.44}},
                                                  {{0.5, 0.313, 0.625}, {0.375, 0.44, 0.5}, {0.56, 0.5, 0.44}},
                                                  {{0.44, 0.313, 0.56}, {0.625, 0.44, 0.56}, {0.375, 0.44, 0.375}, {0.56, 0.5, 0.375}}};
        for (int i = 0; i < n && i < 4; ++i) {
            const double* w = kWick[n - 1][i];
            const double wy = cake ? 1.0 : w[1];
            if (random() < 0.3) addAshSmoke(x + w[0], y + wy, z + w[2], 0.0, 0.0, 0.0);
            const std::size_t had = live_.size();
            addFlame(x + (cake ? 0.5 : w[0]), y + wy, z + (cake ? 0.5 : w[2]), flameLayer_);
            if (live_.size() > had) live_.back().size *= 0.5f;  // (SMALL_FLAME)
        }
        if (random() < 0.01 && playSound) playSound("block.candle.ambient", x + 0.5, y + 0.5, z + 0.5, 1.0f + static_cast<float>(random()), static_cast<float>(random()) * 0.7f + 0.3f);
        return;
    }
    if (name == "trial_spawner" || name == "vault") {  // TrialSpawnerState.emitParticles (and the vault's): by state, blue when ominous
        loadAmbient();
        const std::string_view st = registry.get(b, name == "vault" ? "vault_state" : "trial_spawner_state");
        const std::uint16_t flame = registry.get(b, "ominous") == "true" ? soulFlameLayer_ : flameLayer_;
        const auto inside = [&] { return std::array<double, 3>{x + 0.5 + (random() - 0.5) * 0.9, y + 0.5 + (random() - 0.5) * 0.9, z + 0.5 + (random() - 0.5) * 0.9}; };
        if (st == "waiting_for_players" || (st == "inactive" && name == "vault")) {  // (SMALL_FLAMES)
            if (random() < 0.5) {
                const auto p = inside();
                const std::size_t had = live_.size();
                addFlame(p[0], p[1], p[2], flame);
                if (live_.size() > had) live_.back().size *= 0.5f;
            }
        } else if (st == "active" || st == "waiting_for_reward_ejection" || st == "ejecting_reward" || st == "unlocking") {  // (FLAMES_AND_SMOKE)
            for (int i = 0; i < 2; ++i) {
                const auto p = inside();
                addAshSmoke(p[0], p[1], p[2], 0.0, 0.0, 0.0);
                addFlame(p[0], p[1], p[2], flame);
            }
        } else if (st == "cooldown") {  // (SMOKE_INSIDE_AND_TOP_FACE)
            const auto p = inside();
            addAshSmoke(p[0], p[1], p[2], 0.0, 0.0, 0.0);
            if (random() < 0.5) addAshSmoke(x + random(), y + 1.0, z + random(), 0.0, 0.0, 0.0);
        }
        return;
    }
    if (name == "fire" || name == "soul_fire") {  // FireBlock.animateTick: the crackle now and then, large smoke rising from it
        if (random() < 1.0 / 24.0 && playSound) playSound("block.fire.ambient", x + 0.5, y + 0.5, z + 0.5, 1.0f + static_cast<float>(random()), static_cast<float>(random()) * 0.7f + 0.3f);
        for (int i = 0; i < 3; ++i) addAshSmoke(x + random(), y + random() * 0.5 + 0.5, z + random(), 0.0, 0.0, 0.0);
        return;
    }
    if (name == "nether_portal") {  // NetherPortalBlock.animateTick: the hum now and then, four purple motes drifting
        if (random() < 0.01 && playSound) playSound("block.portal.ambient", x + 0.5, y + 0.5, z + 0.5, 0.5f, static_cast<float>(random()) * 0.4f + 0.8f);
        const bool alongX = registry.type(world.level().block(x - 1, y, z)).name == "nether_portal" || registry.type(world.level().block(x + 1, y, z)).name == "nether_portal";
        for (int i = 0; i < 4; ++i) {  // (out of the portal's plane up to two blocks, homing back in)
            double px = x + random(), py = y + random(), pz = z + random();
            double xd = (random() - 0.5) * 0.5, yd = (random() - 0.5) * 0.5, zd = (random() - 0.5) * 0.5;
            const int j = random() < 0.5 ? -1 : 1;
            if (!alongX) px = x + 0.5 + 0.25 * j, xd = random() * 2.0 * j;
            else pz = z + 0.5 + 0.25 * j, zd = random() * 2.0 * j;
            addPortal(px, py, pz, xd, yd, zd);
        }
        return;
    }
    if (name == "end_rod" && random() < 0.2) {  // EndRodBlock.animateTick: glitter from the tip, drifting
        const std::string_view f = registry.get(b, "facing");
        const int dx = f == "east" ? 1 : f == "west" ? -1 : 0, dy = f == "up" ? 1 : f == "down" ? -1 : 0, dz = f == "south" ? 1 : f == "north" ? -1 : 0;
        addSprite(x + 0.5 + dx * 0.4 + (random() - 0.5) * 0.2, y + 0.5 + dy * 0.4 + (random() - 0.5) * 0.2, z + 0.5 + dz * 0.4 + (random() - 0.5) * 0.2,
                  (random() - 0.5) * 0.005, (random() - 0.5) * 0.005 + 0.005, (random() - 0.5) * 0.005, glitterLayer_, 0xFFFFFF, 0.06f, 60 + static_cast<int>(random() * 12), 0.0f);
        return;
    }
    if (name == "enchanting_table") {  // EnchantmentTableBlock.animateTick: letters fly over from the bookshelves that count
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dz = -2; dz <= 2; ++dz) {
                if (std::abs(dx) != 2 && std::abs(dz) != 2) continue;
                for (int dy = 0; dy <= 1; ++dy) {
                    if (random() * 16.0 >= 1.0 || registry.type(world.level().block(x + dx, y + dy, z + dz)).name != "bookshelf") continue;
                    if (registry.state(world.level().block(x + dx / 2, y + dy, z + dz / 2)).has(kStateFullCollision)) continue;
                    addLetter(x + 0.5, y + 2.0, z + 0.5, dx + random() - 0.5, dy - random() - 1.0, dz + random() - 0.5);
                }
            }
        }
        return;
    }
    if (name == "crying_obsidian") {  // CryingObsidianBlock.animateTick: a purple tear from an open side or the bottom
        if (random() * 5.0 >= 1.0) return;
        static constexpr int kSides[5][3] = {{0, -1, 0}, {1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}};
        const int* d = kSides[static_cast<int>(random() * 5.0)];
        if (registry.state(world.level().block(x + d[0], y + d[1], z + d[2])).has(kStateFullCollision)) return;
        addDrip(d[0] == 0 ? x + random() : x + 0.5 + d[0] * 0.6, d[1] == 0 ? y + random() : y - 0.1, d[2] == 0 ? z + random() : z + 0.5 + d[2] * 0.6, true, 0x8208E3, true, false, 0.06f);
        return;
    }
    if (name == "pointed_dripstone" && !info.has(kStateWater)) {  // PointedDripstoneBlock.animateTick: lava's or water's drops off the tip
        const double roll = random();
        if (roll > 0.12) return;
        int top = y;
        while (top < y + 11 && registry.type(world.level().block(x, top, z)).name == "pointed_dripstone") ++top;
        const StateInfo& over = registry.state(world.level().block(x, top + 1, z));  // (what lies on the block it hangs from)
        const bool fluid = over.has(kStateLiquid) || over.has(kStateWater), hot = over.has(kStateLava);
        if (roll < 0.02 || fluid) addDrip(x + 0.5, y + 0.25, z + 0.5, true, hot ? 0xFF4915 : 0x334CFF, true, hot, 0.06f);
        return;
    }
    if (name == "icicle") {  // IcicleBlock.animateTick: snow off the tip
        if (random() <= 0.02 && !info.has(kStateWater)) blockBit(registry.find("snow").value_or(Block::Air), x + 0.5, y + 0.25, z + 0.5, 0.0, 0.0, 0.0);
        return;
    }
    if (name == "ice_crystal") {  // AmbientIceCrystalBlockSoundsPlayer
        if (oneIn(250) && under() == "packed_ice") sound("block.ice_crystal.ambient", 1.0f, 1.0f);
        return;
    }
    if (name == "ice") {  // AmbientIceBlockSoundsPlayer: a frozen lake groans, well away from its shore
        if (!oneIn(10000) || under() != "water" || !registry.state(world.level().block(x, y + 1, z)).has(kStateAir)) return;
        for (int i = 1; i <= 8; ++i) {
            for (const auto& d : {std::array<int, 2>{i, 0}, std::array<int, 2>{-i, 0}, std::array<int, 2>{0, i}, std::array<int, 2>{0, -i}}) {
                if (registry.type(world.level().block(x + d[0], y, z + d[1])).name != "ice") return;
            }
        }
        sound("block.ice.ambient", 1.0f, 1.0f);
        return;
    }
    if (name == "beehive" || name == "bee_nest") {  // BeehiveBlock.animateTick: a full one drips honey
        if (random() < 0.3 && !registry.state(world.level().block(x, y - 1, z)).has(kStateFullCollision)) addDrip(x + random(), y - 0.05, z + random(), true, 0xFF9415, true, false, 0.01f);
        return;
    }
    if (name == "firefly_bush") {  // FireflyBushBlock.animateTick: lights drifting round it where it is dark
        int sky = 15, block = 0;
        world.lightAt(x, y, z, sky, block);
        if (oneIn(30) && sky >= 15 && static_cast<float>(sky) - fireflySky_ <= 13.0f) sound("block.firefly_bush.idle", 1.0f, 1.0f);
        if (block > 13 || static_cast<float>(sky) - fireflySky_ > 13.0f || random() > 0.7 || live_.size() >= kMaxParticles) return;
        addSprite(x + random() * 10.0 - 5.0, y + random() * 5.0, z + random() * 10.0 - 5.0, (random() - 0.5) * 0.03, (random() - 0.5) * 0.03, (random() - 0.5) * 0.03, models_.layerSoon("particle/firefly"),
                  0xFFFFFF, 0.075f, 200 + static_cast<int>(random() * 100.0), 0.0f);
        live_.back().spell = false;
        live_.back().kind = Particle::Kind::Firefly;
        return;
    }
    if (name == "spore_blossom") {  // SporeBlossomBlock.animateTick: spores falling from under it
        addDrip(x + random(), y + 0.7, z + random(), false, 0x518038, false, false, 0.005f);
        for (int i = 0; i < 14; ++i) {  // (the air spores, in the space up to 10 blocks round and below)
            const int ax = x + static_cast<int>(random() * 20.0) - 10, ay = y - static_cast<int>(random() * 10.0), az = z + static_cast<int>(random() * 20.0) - 10;
            if (!registry.state(world.level().block(ax, ay, az)).has(kStateFullCollision)) addSporeAir(ax + random(), ay + random(), az + random());
        }
        return;
    }
    if (name == "bubble_column") {  // BubbleColumnBlock.animateTick
        const bool drag = registry.get(b, "drag") == "true";
        if (oneIn(200)) {
            const float volume = 0.2f + static_cast<float>(random()) * 0.2f;
            sound(drag ? "block.bubble_column.whirlpool_ambient" : "block.bubble_column.upwards_ambient", volume, 0.9f + static_cast<float>(random()) * 0.15f);
        }
        if (drag) {
            (void)spawn("current_down", x + 0.5, y + 0.8, z, 0.0, 0.0, 0.0);
        } else {
            const double rx = random(), ry = random(), rz = random();
            (void)spawn("bubble_column_up", x + 0.5, y, z + 0.5, 0.0, 0.04, 0.0);
            (void)spawn("bubble_column_up", x + rx, y + ry, z + rz, 0.0, 0.04, 0.0);
        }
        return;
    }
    if (info.has(kStateLiquid) || info.has(kStateWater)) {  // ClientLevel.trySpawnDripParticles: a drop hanging under the block over open space
        const Block below = world.level().block(x, y - 1, z);
        if (random() < 0.1 && registry.state(below).has(kStateAir)) {
            const bool hot = name == "lava";
            addDrip(x + random(), y - 0.05, z + random(), true, hot ? 0xFF4915 : 0x334CFF, true, hot, 0.06f);
        }
    }
    if (name == "water") {  // WaterFluid.animateTick: a stream is heard; still or falling water has motes in it
        const int depth = std::atoi(std::string(registry.get(b, "level")).c_str());
        if (depth > 0 && depth < 8) {
            if (oneIn(64)) sound("block.water.ambient", 0.75f + static_cast<float>(random()) * 0.25f, 0.5f + static_cast<float>(random()));
        } else if (world.underwater() && oneIn(10)) {  // (seen from in the water only: that is where they can be made out)
            const double px = x + random(), py = y + random(), pz = z + random();
            const float size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * (random() * 0.6 + 0.2));  // (SuspendedParticle.UnderwaterProvider)
            const int life = static_cast<int>(16.0 / (random() * 0.8 + 0.2));
            const std::size_t before = live_.size();
            addSprite(px, py - 0.125, pz, 0.0, 0.0, 0.0, genericLayers_[0], 0x6666B3, size, life, 0.0f);
            if (live_.size() > before) live_.back().spell = false, live_.back().kind = Particle::Kind::Suspended;
        }
    }
    if (name == "lava" && info.has(kStateLiquid)) {
        const Block above = world.level().block(x, y + 1, z);
        if (!registry.state(above).has(kStateAir)) return;
        if (static_cast<int>(random() * 100.0) == 0) {
            const double lx = x + random(), ly = y + 1.0, lz = z + random();
            loadAmbient();
            addLava(lx, ly, lz);
            if (playSound) playSound("block.lava.pop", lx, ly, lz, 0.2f + static_cast<float>(random()) * 0.2f, 0.9f + static_cast<float>(random()) * 0.15f);
        }
        if (static_cast<int>(random() * 200.0) == 0 && playSound) {
            playSound("block.lava.ambient", x + 0.5, y + 0.5, z + 0.5, 0.2f + static_cast<float>(random()) * 0.2f, 0.9f + static_cast<float>(random()) * 0.15f);
        }
    }
}

bool Particles::spawn(const std::string& type, double x, double y, double z, double xd, double yd, double zd) {
    loadAmbient();
    const std::size_t before = live_.size();
    if (type == "flame") addFlame(x, y, z, flameLayer_);
    else if (type == "soul_fire_flame") addFlame(x, y, z, soulFlameLayer_);
    else if (type == "copper_fire_flame") addFlame(x, y, z, copperFlameLayer_);
    else if (type == "smoke") addAshSmoke(x, y, z, xd, yd, zd);
    else if (type == "poof" && live_.size() < kMaxParticles) {  // ExplodeParticle (a mob gone after dying): light grey, bigger, longer
        // ponytail: moved as the ash smoke is (the game's rises a little faster, 0.004 a tick, slowed by 0.9).
        addAshSmoke(x, y, z, 0.0, 0.0, 0.0);
        Particle& p = live_.back();
        p.xd = xd + (random() * 2.0 - 1.0) * 0.05, p.yd = yd + (random() * 2.0 - 1.0) * 0.05, p.zd = zd + (random() * 2.0 - 1.0) * 0.05;
        const auto grey = static_cast<std::uint8_t>((random() * 0.3 + 0.7) * 255.0);
        p.rgb = {grey, grey, grey};
        p.size = static_cast<float>(0.1 * (random() * random() * 6.0 + 1.0));
        p.lifetime = static_cast<int>(16.0 / (random() * 0.8 + 0.2)) + 2;
    }
    else if (type == "noxious_gas" || type == "geyser_plume") {  // potent sulfur: its gas drifts, its eruption's plume shoots up
        const bool gas = type == "noxious_gas";
        const std::string sprite = "particle/" + type + "_0" + static_cast<char>('1' + static_cast<int>(random() * 8.0));
        addSprite(x, y, z, 0.0, 0.0, 0.0, models_.layerSoon(sprite), 0xFFFFFF, gas ? 0.5f : 0.4f, gas ? 30 + static_cast<int>(random() * 15) : 14 + static_cast<int>(random() * 8), gas ? 0.0f : 0.4f);
        if (live_.size() > before) live_.back().spell = false, live_.back().kind = Particle::Kind::Suspended;
    }
    else if (type == "lava") addLava(x, y, z);
    else if (type == "campfire_cosy_smoke") addSmoke(x, y, z);
    else if (type == "heart") addHeart(x, y, z, heartLayer_);
    else if (type == "angry_villager") addHeart(x, y + 0.5, z, angryLayer_);
    else if (type == "fishing") addWater(Particle::Kind::Wake, x, y, z, xd, yd, zd);
    else if (type == "splash") addWater(Particle::Kind::Splash, x, y, z, xd, yd, zd);
    else if (type == "bubble_column_up" || type == "current_down") {  // BubbleColumnUpParticle (lighter than water), WaterCurrentDownParticle (round and round on its way down)
        addWater(Particle::Kind::Bubble, x, y, z, xd, yd, zd);
        if (live_.size() == before) return true;
        Particle& p = live_.back();
        if (type == "current_down") {
            p.phase = 1;  // (`sx`: how far round it is)
            p.xd = p.zd = 0.0, p.yd = -0.05;
            p.lifetime = static_cast<int>(random() * 60.0) + 30;
            return true;
        }
        p.gravity = -0.125f;
        p.lifetime = static_cast<int>(40.0 / (random() * 0.8 + 0.2));
        return true;
    }
    else if (type == "bubble") addWater(Particle::Kind::Bubble, x, y, z, xd, yd, zd);
    else if (type == "firework") addSpark(x, y, z, 0.0, 0.0, 0.0, nullptr);
    else if (type == "composter" || type == "happy_villager") addSprite(x, y, z, 0.0, 0.0, 0.0, glintLayer_, 0xFFFFFF, static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * (random() * 0.6 + 0.6)), 3 + static_cast<int>(random() * 5), 0.0f);  // (SuspendedTownParticle.ComposterFillProvider)
    else if (type == "crit") return addCrit(x, y, z, xd, yd, zd, models_.layerSoon("particle/critical_hit"), {1.0, 1.0, 1.0}), true;
    else if (type == "enchanted_hit") return addCrit(x, y, z, xd, yd, zd, models_.layerSoon("particle/enchanted_hit"), {0.3, 0.8, 1.0}), true;
    else if (type == "damage_indicator") {
        addCrit(x, y, z, xd, yd + 1.0, zd, models_.layerSoon("particle/damage"), {1.0, 1.0, 1.0});
        if (live_.size() > before) live_.back().lifetime = 20;
        return true;
    } else if (type == "sweep_attack") {  // AttackSweepParticle: the arc of a sweeping blow, eight pictures in four ticks
        const auto grey = static_cast<std::uint32_t>((random() * 0.6 + 0.4) * 255.0);
        addSprite(x, y, z, 0.0, 0.0, 0.0, models_.layerSoon("particle/sweep_0"), grey << 16 | grey << 8 | grey, 1.0f, 4, 0.0f);
        if (live_.size() > before) live_.back().spell = false, live_.back().kind = Particle::Kind::Sweep;
        return true;
    } else if (type == "ash" || type == "white_ash") {  // AshParticle / WhiteAshParticle
        addAshSmoke(x, y, z, 0.0, 0.0, 0.0);
        if (live_.size() == before) return true;
        Particle& p = live_.back();
        const bool white = type == "white_ash";
        p.xd = random() * -1.9 * random() * 0.1, p.yd = random() * -0.5 * random() * (white ? 0.1 : 0.5), p.zd = random() * -1.9 * random() * 0.1;
        if (white) p.rgb = {186, 177, 194};
        p.gravity = white ? 0.0125f : 0.1f;
        p.lifetime = static_cast<int>(20.0 / (random() * 0.8 + 0.2));
        return true;
    } else if (type == "crimson_spore" || type == "warped_spore") {  // SuspendedParticle's two spores
        const bool red = type == "crimson_spore";
        addSprite(x, y - 0.125, z, 0.0, red ? (random() - 0.5) * 4.0e-4 : random() * -1.9 * random() * 0.1, 0.0, genericLayers_[0], red ? 0xE66680 : 0x1A1A4D,
                  static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * (random() * 0.6 + 0.6)), static_cast<int>(16.0 / (random() * 0.8 + 0.2)), 0.0f);
        if (live_.size() > before) live_.back().spell = false, live_.back().kind = Particle::Kind::Suspended;
        return true;
    }
    else if (type == "explosion" || type == "explosion_emitter") return explosion(x, y, z, type != "explosion"), true;
    else if (type == "gust_emitter_small" || type == "gust_emitter_large") return gustBurst(x, y, z, type == "gust_emitter_large"), true;
    else if (type == "gust") return addGust(x, y, z), true;
    else if (type == "portal" || type == "reverse_portal") return addPortal(x, y, z, xd, yd, zd), true;
    else if (type == "enchant") return addLetter(x, y, z, xd, yd, zd), true;
    else if (type == "nautilus") {  // (NautilusProvider: the same way, a shell)
        addLetter(x, y, z, xd, yd, zd);
        if (live_.size() > before) live_.back().layer = models_.layerSoon("particle/nautilus");
        return true;
    }
    else if (type == "vault_connection") {  // FlyTowardsPositionParticle.VaultConnectionProvider: the same way, a spark half as big again
        addLetter(x, y, z, xd, yd, zd);
        if (live_.size() > before) live_.back().layer = models_.layerSoon("particle/vault_connection"), live_.back().size *= 1.5f;
        return true;
    }
    else return generic(type, x, y, z, xd, yd, zd);
    if (live_.size() > before && type != "lava" && type != "smoke" && type != "heart" && type != "angry_villager" && type != "fishing" && type != "splash" && type != "bubble") {  // (the given motion, as ParticleEngine.createParticle sets it)
        Particle& p = live_.back();
        p.xd += xd;
        p.yd += yd;
        p.zd += zd;
    }
    return true;
}

void Particles::gustBurst(double x, double y, double z, bool large) {
    if (live_.size() >= kMaxParticles) return;
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.kind = Particle::Kind::GustSeed;
    p.lifetime = (large ? 7 : 3) + 1;  // (GustSeedParticle.tick bursts at its lifetime too, then goes)
    p.phase = large ? 0 : 2;
    p.baseSize = large ? 3.0f : 1.0f;
    live_.push_back(p);
}

void Particles::explosion(double x, double y, double z, bool large) {
    static const int puffs = std::getenv("FALCON_EXPLOSION_PUFFS") != nullptr ? std::atoi(std::getenv("FALCON_EXPLOSION_PUFFS")) : 6;
    if (puffs <= 0 || live_.size() >= kMaxParticles) return;
    if (!large) return addBoom(x, y, z, 1.0f);
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.kind = Particle::Kind::BoomSeed;
    p.lifetime = 8;
    p.phase = static_cast<std::uint8_t>(std::min(puffs, 32));
    live_.push_back(p);
}

void Particles::addBoom(double x, double y, double z, float size) {  // HugeExplosionParticle: still, grey, lit by itself
    if (live_.size() >= kMaxParticles) return;
    if (!boomLoaded_) {
        for (std::size_t i = 0; i < boomLayers_.size(); ++i) boomLayers_[i] = models_.layerSoon("particle/explosion_" + std::to_string(i));
        boomLoaded_ = true;
    }
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.kind = Particle::Kind::Boom;
    p.size = size;
    p.lifetime = 6 + static_cast<int>(random() * 4.0);
    p.layer = boomLayers_[0];
    const auto grey = static_cast<std::uint8_t>(255.0 * (0.4 + 0.6 * random()));
    p.rgb = {grey, grey, grey};
    p.smoke = true;  // (whole pictures)
    live_.push_back(p);
}

void Particles::addGust(double x, double y, double z) {
    if (live_.size() >= kMaxParticles) return;
    if (!gustLoaded_) {
        for (std::size_t i = 0; i < gustLayers_.size(); ++i) gustLayers_[i] = models_.layerSoon("particle/gust_" + std::to_string(i));
        gustLoaded_ = true;
    }
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.kind = Particle::Kind::Gust;
    p.size = 1.0f;
    p.lifetime = 12 + static_cast<int>(random() * 4.0);
    p.layer = gustLayers_[0];
    p.rgb = {255, 255, 255};
    p.smoke = true;  // (whole pictures)
    live_.push_back(p);
}

void Particles::effect(double x, double y, double z, double xd, double yd, double zd, std::uint32_t rgb) {
    if (live_.size() >= kMaxParticles) return;
    if (!effectLoaded_) {
        for (std::size_t i = 0; i < effectLayers_.size(); ++i) effectLayers_[i] = models_.layerSoon("particle/effect_" + std::to_string(i));
        effectLoaded_ = true;
    }
    Particle p{};
    p.x = p.xo = x;
    p.y = p.yo = y;
    p.z = p.zo = z;
    p.xd = xd;
    p.yd = yd;
    p.zd = zd;
    p.size = static_cast<float>(0.1 * (random() * 0.5 + 0.5) * 2.0 * 0.75);  // (SpellParticle: three quarters)
    p.gravity = -0.002f;  // (it rises)
    p.lifetime = static_cast<int>(8.0 / (random() * 0.8 + 0.2));
    p.layer = effectLayers_[static_cast<std::size_t>(random() * 8.0) % effectLayers_.size()];
    p.uo = p.vo = 255;
    p.rgb = {static_cast<std::uint8_t>(rgb >> 16), static_cast<std::uint8_t>(rgb >> 8), static_cast<std::uint8_t>(rgb)};
    p.smoke = true;
    p.spell = true;
    live_.push_back(p);
}

bool Particles::solid(const WorldRenderer& world, double x, double y, double z) const {
    const Block b = world.level().block(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z)));
    return blockRegistry().state(b).has(kStateFullCollision);
}

// Particle.move, simplified: a step is taken one axis at a time and stopped by a full block (the game collides with every shape).
void Particles::move(const WorldRenderer& world, Particle& p) {
    if (!solid(world, p.x, p.y + p.yd, p.z)) {
        p.y += p.yd;
        p.onGround = false;
    } else {
        p.onGround = p.yd < 0.0;
        p.yd = 0.0;
    }
    if (!solid(world, p.x + p.xd, p.y, p.z)) p.x += p.xd;
    else p.xd = 0.0;
    if (!solid(world, p.x, p.y, p.z + p.zd)) p.z += p.zd;
    else p.zd = 0.0;
}

void Particles::tick(const WorldRenderer& world, double px, double py, double pz) {
    for (Starter& s : starters_) tickStarter(s, px, py, pz);
    std::erase_if(starters_, [](const Starter& s) { return s.life > s.lifetime; });
    const std::size_t before = live_.size();  // (sparks a trail leaves this tick are not moved until the next)
    for (std::size_t i = 0; i < before; ++i) {
        Particle& p = live_[i];
        if (p.kind == Particle::Kind::Spark) {  // SimpleAnimatedParticle.tick and SparkParticle.tick
            p.xo = p.x;
            p.yo = p.y;
            p.zo = p.z;
            ++p.age;
            p.yd -= 0.04 * p.gravity;
            p.x += p.xd;
            p.y += p.yd;
            p.z += p.zd;
            p.xd *= 0.91;
            p.yd *= 0.91;
            p.zd *= 0.91;
            p.layer = sparkLayers_[static_cast<std::size_t>(std::min(7, p.age * 7 / std::max(1, p.lifetime)))];
            if (p.age > p.lifetime / 2 && p.hasFade) {
                for (int c = 0; c < 3; ++c) p.rgb[c] = static_cast<std::uint8_t>(p.rgb[c] + (p.fade[c] - p.rgb[c]) * 0.2);
            }
            if (p.trail && p.age < p.lifetime / 2 && (p.age + p.lifetime) % 2 == 0 && live_.size() < kMaxParticles) {
                Particle t = p;
                t.xd = t.yd = t.zd = 0.0;
                t.xo = t.x;
                t.yo = t.y;
                t.zo = t.z;
                t.trail = false;
                t.age = t.lifetime / 2;
                live_.push_back(t);  // (p may move: not used after this)
            }
        } else if (p.kind == Particle::Kind::Flash) {
            ++p.age;
        } else if (p.kind == Particle::Kind::BoomSeed) {  // HugeExplosionSeedParticle.tick: the later the puff, the smaller
            const int age = p.age++;
            const double x = p.x, y = p.y, z = p.z;  // (p may move as puffs are added)
            const float size = 2.0f * (1.0f - 0.5f * static_cast<float>(age) / 8.0f);
            for (int k = static_cast<int>(p.phase); k > 0 && age < 8; --k) {
                const double px = x + (random() - random()) * 4.0, py = y + (random() - random()) * 4.0, pz = z + (random() - random()) * 4.0;
                addBoom(px, py, pz, size);
            }
        } else if (p.kind == Particle::Kind::GustSeed) {  // GustSeedParticle.tick: three gusts every (delay + 1) ticks, scattered by its scale
            const int age = p.age++;
            const double x = p.x, y = p.y, z = p.z, scale = p.baseSize;  // (p may move as gusts are added)
            if (age % (p.phase + 1) == 0) {
                for (int k = 0; k < 3; ++k) addGust(x + (random() - random()) * scale, y + (random() - random()) * scale, z + (random() - random()) * scale);
            }
        }
    }
    for (Particle& p : live_) {
        if (p.kind == Particle::Kind::Spark || p.kind == Particle::Kind::Flash || p.kind == Particle::Kind::GustSeed || p.kind == Particle::Kind::BoomSeed) continue;
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        ++p.age;
        if (p.spell) {  // SpellParticle: drifts up, slowing
            p.yd -= p.gravity;
            p.x += p.xd;
            p.y += p.yd;
            p.z += p.zd;
            p.xd *= 0.96;
            p.yd *= 0.96;
            p.zd *= 0.96;
            continue;
        }
        if (p.kind == Particle::Kind::Bobber) continue;  // (moved by the game: see bobber())
        if (p.kind == Particle::Kind::Gust) {  // GustParticle: still, its picture by age
            p.layer = gustLayers_[static_cast<std::size_t>(std::min(11, p.age * 11 / std::max(1, p.lifetime)))];
            continue;
        }
        if (p.kind == Particle::Kind::Boom) {  // HugeExplosionParticle: still, its picture by age
            p.layer = boomLayers_[static_cast<std::size_t>(std::min(15, p.age * 16 / std::max(1, p.lifetime)))];
            continue;
        }
        if (p.kind == Particle::Kind::Drip) {  // DripParticle.tick: pre-move (a hanging drop lets go), pulled, moved, post-move, 0.98
            if (p.phase == 0 && p.age >= p.lifetime) {
                p.phase = 1;
                p.age = 0;
                p.lifetime = static_cast<int>(64.0 / (random() * 0.8 + 0.2));
                p.gravity = p.baseSize;
                p.layer = dripFallLayer_;
                if (p.cooling) p.rgb = {255, 73, 21};
            }
            if (p.phase == 0 && p.cooling) {  // (CoolingDripHangParticle: from yellow-orange to the lava's red)
                const int left = 40 - p.age;
                p.rgb = {255, static_cast<std::uint8_t>(std::min(255.0, 255.0 * 16.0 / (40 - left + 16))), static_cast<std::uint8_t>(std::min(255.0, 255.0 * 4.0 / (40 - left + 8)))};
            }
            p.yd -= p.gravity;
            move(world, p);
            if (p.phase == 0) {
                p.xd *= 0.02;
                p.yd *= 0.02;
                p.zd *= 0.02;
            } else if (p.phase == 1 && p.onGround) {
                if (!p.lands) {
                    p.age = p.lifetime;
                    continue;
                }
                p.phase = 2;
                p.age = 0;
                if (p.rgb == std::array<std::uint8_t, 3>{255, 148, 21} && playSound) playSound("block.beehive.drip", p.x, p.y, p.z, 0.3f + static_cast<float>(random()) * 0.7f, 1.0f);  // (HoneyFallAndLandParticle)
                p.lifetime = static_cast<int>(16.0 / (random() * 0.8 + 0.2));
                p.layer = dripLandLayer_;
                p.xd = p.yd = p.zd = 0.0;
            }
            p.xd *= 0.98;
            p.yd *= 0.98;
            p.zd *= 0.98;
            continue;
        }
        if (p.kind == Particle::Kind::Portal) {
            const double f1 = static_cast<double>(p.age) / p.lifetime, f = 1.0 - (-f1 + f1 * f1 * 2.0);
            p.x = p.sx + p.xd * f;
            p.y = p.sy + p.yd * f + (1.0 - f1);
            p.z = p.sz + p.zd * f;
            p.size = p.baseSize * static_cast<float>(1.0 - (1.0 - f1) * (1.0 - f1));
            continue;
        }
        if (p.kind == Particle::Kind::Crit) {
            p.yd -= 0.04 * p.gravity;
            move(world, p);
            p.xd *= 0.7;
            p.yd *= 0.7;
            p.zd *= 0.7;
            p.rgb[1] = static_cast<std::uint8_t>(p.rgb[1] * 0.96);
            p.rgb[2] = static_cast<std::uint8_t>(p.rgb[2] * 0.9);
            continue;
        }
        if (p.kind == Particle::Kind::Sweep) {
            p.layer = models_.layerSoon("particle/sweep_" + std::to_string(std::min(7, p.age * 8 / std::max(1, p.lifetime))));
            continue;
        }
        if (p.kind == Particle::Kind::Sheet) {
            const Sheet& sheet = sheets_[p.phase];
            const KindTraits& k = kKinds[sheet.traits];
            if (!k.onePicture) p.layer = sheet.layers[std::min(sheet.layers.size() - 1, static_cast<std::size_t>(p.age) * sheet.layers.size() / static_cast<std::size_t>(std::max(1, p.lifetime)))];
            p.yd -= 0.04 * p.gravity;
            move(world, p);
            p.xd *= k.keep;
            p.yd *= k.keep;
            p.zd *= k.keep;
            continue;
        }
        if (p.kind == Particle::Kind::Leaf) {  // FallingLeavesParticle.tick: the wind takes hold of it over its life
            const double f = std::min(1.0, p.age / 300.0);
            const double grip = p.baseSize > 0.0f ? f * 0.025 : std::pow(f, 1.25) * 0.005, way = p.baseSize > 0.0f ? f * static_cast<double>(p.baseSize) : p.sx;
            p.xd += std::cos(way) * grip;
            p.zd += std::sin(way) * grip;
            p.yd -= p.gravity;
            move(world, p);
            if (p.onGround || (p.age > 1 && (p.xd == 0.0 || p.zd == 0.0))) p.age = p.lifetime;
            continue;
        }
        if (p.kind == Particle::Kind::Letter) {
            const double f = 1.0 - static_cast<double>(p.age) / p.lifetime, g = (1.0 - f) * (1.0 - f);
            p.x = p.sx + p.xd * f;
            p.y = p.sy + p.yd * f - g * g * 1.2;
            p.z = p.sz + p.zd * f;
            continue;
        }
        if (p.kind == Particle::Kind::Firefly) {  // FireflyParticle: a wandering way, turned now and then
            if (random() < 0.05) p.xd = (random() - 0.5) * 0.06, p.yd = (random() - 0.5) * 0.04, p.zd = (random() - 0.5) * 0.06;
            move(world, p);
            continue;
        }
        if (p.kind == Particle::Kind::Suspended) {  // (no collision, no friction)
            p.yd -= 0.04 * p.gravity;
            p.x += p.xd;
            p.y += p.yd;
            p.z += p.zd;
            continue;
        }
        if (p.kind == Particle::Kind::Wake || p.kind == Particle::Kind::Splash) {
            if (p.kind == Particle::Kind::Wake) p.layer = splashLayers_[static_cast<std::size_t>(p.age) % 4];
            p.yd -= p.gravity;
            move(world, p);
            p.xd *= 0.98;
            p.yd *= 0.98;
            p.zd *= 0.98;
            if (p.onGround && p.kind == Particle::Kind::Splash) {
                if (random() < 0.5) p.age = p.lifetime;
                p.xd *= 0.7;
                p.zd *= 0.7;
            }
            continue;
        }
        if (p.kind == Particle::Kind::Bubble) {
            if (p.phase == 1) {
                p.xd = (p.xd + 0.6 * std::cos(p.sx)) * 0.07;
                p.zd = (p.zd + 0.6 * std::sin(p.sx)) * 0.07;
                p.sx += 0.08;
                move(world, p);
                if (p.onGround) p.age = p.lifetime;
            } else {
                p.yd += p.gravity == 0.0f ? 0.002 : -0.04 * static_cast<double>(p.gravity);
                move(world, p);
                p.xd *= 0.85;
                p.yd *= 0.85;
                p.zd *= 0.85;
            }
            const Block in = world.level().block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)));
            if (!blockRegistry().state(in).has(kStateWater)) p.age = p.lifetime;
            continue;
        }
        if (p.kind == Particle::Kind::Heart) {  // (no physics)
            p.x += p.xd;
            p.y += p.yd;
            p.z += p.zd;
            p.xd *= 0.86;
            p.yd *= 0.86;
            p.zd *= 0.86;
            continue;
        }
        if (p.kind == Particle::Kind::Flame) {  // RisingParticle: drifts, 0.96 a tick
            p.x += p.xd;
            p.y += p.yd;
            p.z += p.zd;
            p.xd *= 0.96;
            p.yd *= 0.96;
            p.zd *= 0.96;
            continue;
        }
        if (p.kind == Particle::Kind::AshSmoke) {  // BaseAshSmokeParticle: its picture by age (generic_7 down to 0), rising
            p.layer = genericLayers_[static_cast<std::size_t>(7 - std::min(7, p.age * 8 / std::max(1, p.lifetime)))];
            p.yd -= 0.04 * p.gravity;
            const double before = p.y;
            move(world, p);
            if (p.y == before && p.yd == 0.0) {  // (speedUpWhenYMotionIsBlocked)
                p.xd *= 1.1;
                p.zd *= 1.1;
            }
            p.xd *= 0.96;
            p.yd *= 0.96;
            p.zd *= 0.96;
            if (p.onGround) {
                p.xd *= 0.7;
                p.zd *= 0.7;
            }
            continue;
        }
        if (p.kind == Particle::Kind::Lava) {  // LavaParticle.tick: smoke now and then, more as it ages; falls
            if (random() < static_cast<double>(p.age) / p.lifetime) addAshSmoke(p.x, p.y, p.z, p.xd, p.yd, p.zd);
            p.yd -= 0.04 * p.gravity;
            move(world, p);
            p.xd *= 0.999;
            p.yd *= 0.999;
            p.zd *= 0.999;
            if (p.onGround) {
                p.xd *= 0.7;
                p.zd *= 0.7;
            }
            continue;
        }
        if (p.smoke) {
            p.xd += random() / 5000.0 * (random() < 0.5 ? 1.0 : -1.0);
            p.zd += random() / 5000.0 * (random() < 0.5 ? 1.0 : -1.0);
            p.yd -= p.gravity;
            move(world, p);
            continue;
        }
        p.yd -= 0.04 * p.gravity;
        move(world, p);
        p.xd *= 0.98;
        p.yd *= 0.98;
        p.zd *= 0.98;
        if (p.onGround) {
            p.xd *= 0.7;
            p.zd *= 0.7;
        }
    }
    std::erase_if(live_, [](const Particle& p) { return p.age >= p.lifetime; });

    // Lit campfires within 16 blocks, looked for once a second.
    const int bx = static_cast<int>(std::floor(px)), by = static_cast<int>(std::floor(py)), bz = static_cast<int>(std::floor(pz));
    if (tickCount_++ % 20 == 0) {
        campfires_.clear();
        const BlockRegistry& registry = blockRegistry();
        world.level().find(bx - 16, by - 16, bz - 16, bx + 16, by + 16, bz + 16,
                           [&](Block b) {
                               return !registry.state(b).has(kStateAir) && registry.type(b).name.find("campfire") != std::string::npos && registry.get(b, "lit") == "true";
                           },
                           [&](int x, int y, int z, Block) { campfires_.push_back({x, y, z}); });
    }
    // ClientLevel.animateTick: blocks picked at random round the player, near ones more often.
    // Nearly all of the 1334 are stone and air that do nothing: found out here from the 5 x 5 chunks they fall in, looked up once.
    const Chunk* near[5][5];
    const int cx = chunkOf(bx) - 2, cz = chunkOf(bz) - 2;
    for (int z = 0; z < 5; ++z)
        for (int x = 0; x < 5; ++x) near[z][x] = world.level().chunk({cx + x, cz + z});
    const auto tryOne = [&](unsigned bits) {  // up to 2^bits - 1 off each way: nextInt(r) - nextInt(r) on each axis, the six out of one number
        std::uint32_t n = static_cast<std::uint32_t>(rng_());
        const auto draw = [&] {
            const int v = static_cast<int>(n & ((1u << bits) - 1u));
            n >>= bits;
            return v;
        };
        const auto pick = [&] {
            const int a = draw();
            return a - draw();
        };
        const int x = bx + pick(), y = by + pick(), z = bz + pick();
        const Chunk* c = near[chunkOf(z) - cz][chunkOf(x) - cx];  // (at most 31 blocks off)
        if (c == nullptr) return;
        const Block b = c->at(x & 15, y, z & 15);
        if (mayAnimate(b)) animateTick(world, x, y, z);
        if (airChance_ > 0.0 && live_.size() < kMaxParticles / 4 * 3 && random() < airChance_ && !blockRegistry().state(b).has(kStateFullCollision)) (void)spawn(air_, x + random(), y + random(), z + random(), 0.0, 0.0, 0.0);
    };
    for (int i = 0; i < 667; ++i) tryOne(4), tryOne(5);
    // CampfireBlockEntity.particleTick: now and then two or three puffs, anywhere in the two blocks above it.
    for (const auto& c : campfires_) {
        if (random() >= 0.11) continue;
        const int puffs = 2 + static_cast<int>(random() * 2.0);
        for (int i = 0; i < puffs; ++i) {
            addSmoke(c[0] + 0.5 + random() / 3.0 * (random() < 0.5 ? 1.0 : -1.0), c[1] + random() + random(),
                     c[2] + 0.5 + random() / 3.0 * (random() < 0.5 ? 1.0 : -1.0));
        }
    }
}

void Particles::render(WorldRenderer& world, const Camera& camera, double partialTick) {
    if (live_.empty()) return;
    // Squares that face the camera: its right and up directions.
    const auto forward = camera.look.forward();
    std::array<double, 3> right = {-forward[2], 0.0, forward[0]};
    const double rl = std::sqrt(right[0] * right[0] + right[2] * right[2]);
    if (rl < 1.0e-6) right = {1.0, 0.0, 0.0};
    else right = {right[0] / rl, 0.0, right[2] / rl};
    const std::array<double, 3> up = {right[1] * forward[2] - right[2] * forward[1], right[2] * forward[0] - right[0] * forward[2],
                                      right[0] * forward[1] - right[1] * forward[0]};

    // Those the camera cannot see are not made: outside a cone that holds the whole picture (up to twice as wide as high).
    const double cone = std::tan(static_cast<double>(camera.fov) * 0.5 * 0.017453292519943295) * std::sqrt(5.0);
    const auto unseen = [&](double x, double y, double z, double size) {
        const double ahead = x * forward[0] + y * forward[1] + z * forward[2], open = ahead * cone + 2.0 * size + 1.0;
        return ahead < -2.0 * size - 1.0 || open < 0.0 || x * x + y * y + z * z - ahead * ahead > open * open;
    };
    const auto meshUnits = [](double v) { return static_cast<std::int16_t>(v * kMeshScale + (v < 0.0 ? -0.5 : 0.5)); };  // (std::lround of a double is slow on the consoles)

    std::vector<MeshVertex> solidQuads, smokeQuads;
    std::vector<std::pair<double, std::size_t>> smokeOrder;  // drawn far to near (they are see-through)
    // Firework sparks and flashes light themselves and are drawn adding their colour, scaled by how faded they are (SparkParticle's alpha:
    // 1 - (age - lifetime / 2) / lifetime past half its life; OverlayParticle's 0.6 - a sixth a tick), which over the sky looks as the game's
    // blending does. They are grouped by the 16-block step nearest to them and each group drawn from there, so a burst high up or far off
    // is drawn too (a vertex holds +-32 blocks).
    std::map<std::array<int, 3>, std::vector<MeshVertex>> sparks;
    for (std::size_t i = 0; i < live_.size(); ++i) {
        const Particle& p = live_[i];
        if (p.kind != Particle::Kind::Spark && p.kind != Particle::Kind::Flash) continue;
        const double wx = p.xo + (p.x - p.xo) * partialTick - camera.x, wy = p.yo + (p.y - p.yo) * partialTick - camera.y, wz = p.zo + (p.z - p.zo) * partialTick - camera.z;
        if (wx * wx + wy * wy + wz * wz > 256.0 * 256.0) continue;
        if (p.kind == Particle::Kind::Spark && p.twinkle && p.age >= p.lifetime / 3 && (p.age / 3) % 2 == 0) continue;  // (SparkParticle.extract: twinkling)
        double fade = 0.99, s = p.size;
        if (p.kind == Particle::Kind::Spark && p.age > p.lifetime / 2) fade = std::clamp(1.0 - (p.age - p.lifetime / 2.0) / p.lifetime, 0.0, 1.0);
        if (p.kind == Particle::Kind::Flash) {
            fade = std::clamp(0.6 - (p.age + partialTick - 1.0) * 0.25 * 0.5, 0.0, 1.0);
            s = 7.1 * std::sin((p.age + partialTick - 1.0) * 0.25 * 3.14159265358979);
        }
        if (fade <= 0.0 || s <= 0.0) continue;
        const std::array<int, 3> cell = {static_cast<int>(std::lround(wx / 16.0)) * 16, static_cast<int>(std::lround(wy / 16.0)) * 16, static_cast<int>(std::lround(wz / 16.0)) * 16};
        const double x = wx - cell[0], y = wy - cell[1], z = wz - cell[2];
        std::vector<MeshVertex>& out = sparks[cell];
        const auto vertex = [&](double ox, double oy, double oz, double u, double v) {
            MeshVertex m{};
            m.x = meshUnits(ox);
            m.y = meshUnits(oy);
            m.z = meshUnits(oz);
            m.layer = static_cast<std::int16_t>(p.layer);
            m.u = meshUnits(u);
            m.v = meshUnits(v);
            m.r = static_cast<std::uint8_t>(p.rgb[0] * fade);
            m.g = static_cast<std::uint8_t>(p.rgb[1] * fade);
            m.b = static_cast<std::uint8_t>(p.rgb[2] * fade);
            m.shade = 255;
            m.sky = m.block = 255;
            out.push_back(m);
        };
        vertex(x - right[0] * s - up[0] * s, y - right[1] * s - up[1] * s, z - right[2] * s - up[2] * s, 0.0, 1.0);
        vertex(x + right[0] * s - up[0] * s, y + right[1] * s - up[1] * s, z + right[2] * s - up[2] * s, 1.0, 1.0);
        vertex(x + right[0] * s + up[0] * s, y + right[1] * s + up[1] * s, z + right[2] * s + up[2] * s, 1.0, 0.0);
        vertex(x - right[0] * s + up[0] * s, y - right[1] * s + up[1] * s, z - right[2] * s + up[2] * s, 0.0, 0.0);
    }
    for (std::size_t i = 0; i < live_.size(); ++i) {
        const Particle& p = live_[i];
        if (p.kind == Particle::Kind::Spark || p.kind == Particle::Kind::Flash || p.kind == Particle::Kind::GustSeed || p.kind == Particle::Kind::BoomSeed) continue;
        const double x = p.xo + (p.x - p.xo) * partialTick - camera.x;
        const double y = p.yo + (p.y - p.yo) * partialTick - camera.y;
        const double z = p.zo + (p.z - p.zo) * partialTick - camera.z;
        const double reach = 30.0;
        if (std::abs(x) > reach || std::abs(y) > reach || std::abs(z) > reach) continue;  // (the vertex holds +-32 blocks)
        if (unseen(x, y, z, p.size)) continue;
        if (p.smoke) smokeOrder.push_back({x * x + y * y + z * z, i});
        else {
            int sky = 15, block = 0;
            world.lightAtWithCarried(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)), sky, block);
            const auto vertex = [&](double ox, double oy, double oz, double u, double v) {
                MeshVertex m{};
                m.x = meshUnits(ox);
                m.y = meshUnits(oy);
                m.z = meshUnits(oz);
                m.layer = static_cast<std::int16_t>(p.layer);
                m.u = meshUnits(u);
                m.v = meshUnits(v);
                m.r = p.rgb[0];
                m.g = p.rgb[1];
                m.b = p.rgb[2];
                m.shade = 255;
                m.sky = static_cast<std::uint8_t>(sky * 17);
                m.block = static_cast<std::uint8_t>(block * 17);
                solidQuads.push_back(m);
            };
            const double s = p.size, u0 = p.uo / 4.0, v0 = p.vo / 4.0, u1 = u0 + 0.25, v1 = v0 + 0.25;
            vertex(x - right[0] * s - up[0] * s, y - right[1] * s - up[1] * s, z - right[2] * s - up[2] * s, u0, v1);
            vertex(x + right[0] * s - up[0] * s, y + right[1] * s - up[1] * s, z + right[2] * s - up[2] * s, u1, v1);
            vertex(x + right[0] * s + up[0] * s, y + right[1] * s + up[1] * s, z + right[2] * s + up[2] * s, u1, v0);
            vertex(x - right[0] * s + up[0] * s, y - right[1] * s + up[1] * s, z - right[2] * s + up[2] * s, u0, v0);
        }
    }
    std::sort(smokeOrder.begin(), smokeOrder.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (const auto& [distance, i] : smokeOrder) {
        const Particle& p = live_[i];
        const double x = p.xo + (p.x - p.xo) * partialTick - camera.x;
        const double y = p.yo + (p.y - p.yo) * partialTick - camera.y;
        const double z = p.zo + (p.z - p.zo) * partialTick - camera.z;
        // The game fades a puff out over its last 60 ticks; with no per-vertex alpha here it shrinks away instead.
        const double fade = p.spell || p.kind != Particle::Kind::Other ? 1.0 : std::clamp((p.lifetime - p.age) / 60.0, 0.0, 1.0);
        double s = p.size * (0.3 + 0.7 * fade);
        const double f = (p.age + partialTick) / std::max(1, p.lifetime);
        if (p.kind == Particle::Kind::Flame) s = p.size * (1.0 - f * f * 0.5);  // FlameParticle.getQuadSize
        if (p.kind == Particle::Kind::Lava) s = p.size * (1.0 - f * f);         // LavaParticle.getQuadSize
        if (p.kind == Particle::Kind::Heart) s = p.size * std::clamp(f * 32.0, 0.0, 1.0);  // HeartParticle.getQuadSize
        if (p.kind == Particle::Kind::Firefly) s = p.size * std::clamp(std::min(p.age, p.lifetime - p.age) / 40.0, 0.0, 1.0) * (0.6 + 0.4 * std::sin(p.age * 0.3));  // (it glows and dims)
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)), sky, block);
        if (p.kind == Particle::Kind::Flame || p.kind == Particle::Kind::Lava || p.kind == Particle::Kind::Gust || p.kind == Particle::Kind::Boom || p.kind == Particle::Kind::Sweep || p.kind == Particle::Kind::Letter || p.kind == Particle::Kind::Firefly ||
            (p.kind == Particle::Kind::Sheet && kKinds[sheets_[p.phase].traits].bright)) block = 15;  // (they light themselves: getLightColor)
        const auto vertex = [&](double ox, double oy, double oz, double u, double v) {
            MeshVertex m{};
            m.x = meshUnits(ox);
            m.y = meshUnits(oy);
            m.z = meshUnits(oz);
            m.layer = static_cast<std::int16_t>(p.layer);
            m.u = meshUnits(u);
            m.v = meshUnits(v);
            m.r = p.rgb[0];
            m.g = p.rgb[1];
            m.b = p.rgb[2];
            m.shade = 255;
            m.sky = static_cast<std::uint8_t>(sky * 17);
            m.block = static_cast<std::uint8_t>(block * 17);
            smokeQuads.push_back(m);
        };
        std::array<double, 3> across = right, upward = up;
        if (p.kind == Particle::Kind::Leaf) {  // (FallingParticle's roll: its spin grows a little each tick)
            const double t = p.age + partialTick, roll = p.sy * t / 20.0 + p.sz * t * (t + 1.0) / 800.0, c = std::cos(roll), n = std::sin(roll);
            for (std::size_t a = 0; a < 3; ++a) across[a] = right[a] * c + up[a] * n, upward[a] = up[a] * c - right[a] * n;
        }
        vertex(x - across[0] * s - upward[0] * s, y - across[1] * s - upward[1] * s, z - across[2] * s - upward[2] * s, 0.0, 1.0);
        vertex(x + across[0] * s - upward[0] * s, y + across[1] * s - upward[1] * s, z + across[2] * s - upward[2] * s, 1.0, 1.0);
        vertex(x + across[0] * s + upward[0] * s, y + across[1] * s + upward[1] * s, z + across[2] * s + upward[2] * s, 1.0, 0.0);
        vertex(x - across[0] * s + upward[0] * s, y - across[1] * s + upward[1] * s, z - across[2] * s + upward[2] * s, 0.0, 0.0);
    }

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);  // (seen from either side)
    if (!sparks.empty()) {
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        gl::DepthMask(gl::FALSE_);
        for (const auto& [cell, quads] : sparks) {
            Matrix4f t = Matrix4f::identity();
            t.m[12] = static_cast<float>(cell[0]), t.m[13] = static_cast<float>(cell[1]), t.m[14] = static_cast<float>(cell[2]);
            world.drawHeld(world.viewProjection() * t, quads);
        }
        gl::DepthMask(gl::TRUE_);
    }
    gl::Disable(gl::BLEND);
    if (!solidQuads.empty()) world.drawHeld(world.viewProjection(), solidQuads);
    if (!smokeQuads.empty()) {
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        gl::DepthMask(gl::FALSE_);
        world.drawHeld(world.viewProjection(), smokeQuads);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::BLEND);
    }
}

void Particles::renderLeashes(WorldRenderer& world, const Camera& camera, const std::vector<Rope>& ropes) {
    if (ropes.empty()) return;
    if (!whiteLoaded_) {
        whiteLayer_ = models_.layerSoon("block/white_concrete");
        whiteLoaded_ = true;
    }
    std::vector<MeshVertex> quads;
    const auto vertex = [&](const std::array<double, 3>& p, std::array<std::uint8_t, 3> rgb, std::uint8_t sky, std::uint8_t block) {
        MeshVertex m{};
        m.x = static_cast<std::int16_t>(std::lround((p[0] - camera.x) * kMeshScale));
        m.y = static_cast<std::int16_t>(std::lround((p[1] - camera.y) * kMeshScale));
        m.z = static_cast<std::int16_t>(std::lround((p[2] - camera.z) * kMeshScale));
        m.layer = static_cast<std::int16_t>(whiteLayer_);
        m.u = m.v = static_cast<std::int16_t>(std::lround(0.5 * kMeshScale));
        m.r = rgb[0];
        m.g = rgb[1];
        m.b = rgb[2];
        m.shade = 255;
        m.sky = sky;
        m.block = block;
        quads.push_back(m);
    };
    constexpr int kPieces = 24;
    for (const Rope& r : ropes) {
        const double dx = r.to[0] - r.from[0], dy = r.to[1] - r.from[1], dz = r.to[2] - r.from[2];
        const auto at = [&](int i) {
            const double t = static_cast<double>(i) / kPieces;
            return std::array<double, 3>{r.from[0] + dx * t, r.from[1] + Rope::drop(dy, t), r.from[2] + dz * t};
        };
        for (int i = 0; i < kPieces; ++i) {
            const auto a = at(i), b = at(i + 1);
            // Across the piece and the line of sight, 0.025 either side.
            const double sx = b[0] - a[0], sy = b[1] - a[1], sz = b[2] - a[2];
            const double vx = a[0] - camera.x, vy = a[1] - camera.y, vz = a[2] - camera.z;
            double cx = sy * vz - sz * vy, cy = sz * vx - sx * vz, cz = sx * vy - sy * vx;
            const double cl = std::sqrt(cx * cx + cy * cy + cz * cz);
            if (cl < 1.0e-9) continue;
            cx *= 0.025 / cl;
            cy *= 0.025 / cl;
            cz *= 0.025 / cl;
            int sky = 15, block = 0;
            world.lightAtWithCarried(static_cast<int>(std::floor(a[0])), static_cast<int>(std::floor(a[1])), static_cast<int>(std::floor(a[2])), sky, block);
            // (LeashFeatureRenderer: shade 0.7 on the even pieces of the first side, the odd of the other, so the darker pieces alternate)
            const std::array<std::uint8_t, 3> rgb = i % 2 == 0 ? std::array<std::uint8_t, 3>{90, 71, 54} : std::array<std::uint8_t, 3>{128, 102, 77};
            const auto s8 = static_cast<std::uint8_t>(sky * 17), b8 = static_cast<std::uint8_t>(block * 17);
            vertex({a[0] - cx, a[1] - cy, a[2] - cz}, rgb, s8, b8);
            vertex({a[0] + cx, a[1] + cy, a[2] + cz}, rgb, s8, b8);
            vertex({b[0] + cx, b[1] + cy, b[2] + cz}, rgb, s8, b8);
            vertex({b[0] - cx, b[1] - cy, b[2] - cz}, rgb, s8, b8);
        }
    }
    if (quads.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    world.drawHeld(world.viewProjection(), quads);
}

void Particles::renderOrbs(WorldRenderer& world, const Camera& camera, double partialTick, const std::vector<ExperienceOrb>& orbs) {
    if (orbs.empty()) return;
    if (!orbsLoaded_) {
        for (std::size_t i = 0; i < orbLayers_.size(); ++i) orbLayers_[i] = models_.layerSoon("entity/experience/experience_orb#" + std::to_string(i) + "/4");
        orbsLoaded_ = true;
    }
    const auto forward = camera.look.forward();
    std::array<double, 3> right = {-forward[2], 0.0, forward[0]};
    const double rl = std::sqrt(right[0] * right[0] + right[2] * right[2]);
    right = rl < 1.0e-6 ? std::array<double, 3>{1.0, 0.0, 0.0} : std::array<double, 3>{right[0] / rl, 0.0, right[2] / rl};
    const std::array<double, 3> up = {right[1] * forward[2] - right[2] * forward[1], right[2] * forward[0] - right[0] * forward[2],
                                      right[0] * forward[1] - right[1] * forward[0]};
    std::vector<MeshVertex> quads;
    for (const ExperienceOrb& o : orbs) {
        const double x = o.xo + (o.x - o.xo) * partialTick - camera.x;
        const double y = o.yo + (o.y - o.yo) * partialTick - camera.y + 0.1 + 0.3 * 0.25;  // (the square is 0.3 across, its middle a quarter up)
        const double z = o.zo + (o.z - o.zo) * partialTick - camera.z;
        if (std::abs(x) > 30.0 || std::abs(y) > 30.0 || std::abs(z) > 30.0) continue;
        int sky = 15, block = 0;
        world.lightAtWithCarried(static_cast<int>(std::floor(o.x)), static_cast<int>(std::floor(o.y)), static_cast<int>(std::floor(o.z)), sky, block);
        block = std::min(15, block + 7);  // (ExperienceOrb.getBlockLightLevel)
        const double f = (o.tickCount + partialTick) / 2.0;
        const auto red = static_cast<std::uint8_t>((std::sin(f) + 1.0) * 0.5 * 255.0);
        const auto blue = static_cast<std::uint8_t>((std::sin(f + 4.1887902) + 1.0) * 0.1 * 255.0);
        const std::uint16_t layer = orbLayers_[static_cast<std::size_t>(std::clamp(o.icon(), 0, 10))];
        const auto vertex = [&](double ox, double oy, double oz, double u, double v) {
            MeshVertex m{};
            m.x = static_cast<std::int16_t>(std::lround(ox * kMeshScale));
            m.y = static_cast<std::int16_t>(std::lround(oy * kMeshScale));
            m.z = static_cast<std::int16_t>(std::lround(oz * kMeshScale));
            m.layer = static_cast<std::int16_t>(layer);
            m.u = static_cast<std::int16_t>(std::lround(u * kMeshScale));
            m.v = static_cast<std::int16_t>(std::lround(v * kMeshScale));
            m.r = red;
            m.g = 255;
            m.b = blue;
            m.shade = 255;
            m.sky = static_cast<std::uint8_t>(sky * 17);
            m.block = static_cast<std::uint8_t>(block * 17);
            quads.push_back(m);
        };
        const double s = 0.15;
        vertex(x - right[0] * s - up[0] * s, y - right[1] * s - up[1] * s, z - right[2] * s - up[2] * s, 0.0, 1.0);
        vertex(x + right[0] * s - up[0] * s, y + right[1] * s - up[1] * s, z + right[2] * s - up[2] * s, 1.0, 1.0);
        vertex(x + right[0] * s + up[0] * s, y + right[1] * s + up[1] * s, z + right[2] * s + up[2] * s, 1.0, 0.0);
        vertex(x - right[0] * s + up[0] * s, y - right[1] * s + up[1] * s, z - right[2] * s + up[2] * s, 0.0, 0.0);
    }
    if (quads.empty()) return;
    // ponytail: the picture's own alpha only; the game also draws orbs half see-through (alpha 128), which needs a vertex alpha this mesh lacks.
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    // (ExperienceOrbRenderer: the colour's alpha is 128, so an orb is half see-through: a constant half on top of the picture's own cut-out)
    gl::BlendColor(0.0f, 0.0f, 0.0f, 0.5f);
    gl::BlendFuncSeparate(gl::CONSTANT_ALPHA, gl::ONE_MINUS_CONSTANT_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::FALSE_);
    world.drawHeld(world.viewProjection(), quads);
    gl::DepthMask(gl::TRUE_);
    gl::BlendColor(0.0f, 0.0f, 0.0f, 0.0f);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::Disable(gl::BLEND);
}

struct Particles::WeatherGl {
    ShaderProgram shader;
    gl::GLuint vao = 0, vbo = 0;
    gl::GLint uProj = -1, uLight = -1, uSkin = -1, uTint = -1, uHurt = -1;
    Texture2D rain, snow, forcefield, beam, beacon, crystalBeam, white;
    Texture2D shadow;  // (read when first drawn)
    std::array<Texture2D, 2> wind;  // (a conduit's, read when one is first active: 22 pictures one under the other, across and up and down)
    Texture2D gatewayBeam, endSky, endPortal;  // (read when first drawn: only the End and strongholds need them)
    std::vector<unsigned char> clouds;  // clouds.png: 1 where a cell has a cloud (256 x 256 when it loaded)
    int cloudSize = 0;
    struct Clouds {
        gl::GLuint vao = 0, vbo = 0;
        std::array<long long, 6> key{};  // what the clouds' buffer was made for (cell x, z, the camera above / in / below, fancy, reach, alpha)
        std::array<int, 5> first{};      // where each shade's vertices start in it (and the end)
    };
    std::array<Clouds, 2> cloudsOf;  // (one for each half of a split screen: one for both was made again twice a frame)
    ~WeatherGl() {
        for (gl::GLuint* a : {&vao, &cloudsOf[0].vao, &cloudsOf[1].vao}) if (*a != 0) gl::DeleteVertexArrays(1, a);
        for (gl::GLuint* b : {&vbo, &cloudsOf[0].vbo, &cloudsOf[1].vbo}) if (*b != 0) gl::DeleteBuffers(1, b);
    }
};

// The weather's GL objects (an entity-shader program, a buffer, the rain, snow and forcefield pictures, repeating), made the first time.
void Particles::ensureWeatherGl() {
    if (weatherGl_) return;
    weatherGl_ = std::make_shared<WeatherGl>();
    WeatherGl& w = *weatherGl_;
    w.shader = ShaderProgram("weather", entity_draw::kVertex, entity_draw::kFragment);
    w.uProj = w.shader.uniform("uProj");
    w.uLight = w.shader.uniform("uLight");
    w.uSkin = w.shader.uniform("uSkin");
    w.uTint = w.shader.uniform("uTint");
    w.uHurt = w.shader.uniform("uHurt");
    for (auto [vao, vbo] : {std::pair{&w.vao, &w.vbo}, std::pair{&w.cloudsOf[0].vao, &w.cloudsOf[0].vbo}, std::pair{&w.cloudsOf[1].vao, &w.cloudsOf[1].vbo}}) {
        gl::GenVertexArrays(1, vao);
        gl::GenBuffers(1, vbo);
        gl::BindVertexArray(*vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, *vbo);
        gl::EnableVertexAttribArray(0);
        gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(entity_draw::Vertex), nullptr);
        gl::EnableVertexAttribArray(1);
        gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(entity_draw::Vertex), reinterpret_cast<const void*>(3 * sizeof(float)));
        gl::EnableVertexAttribArray(2);
        gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(entity_draw::Vertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    }
    gl::BindVertexArray(0);
    static constexpr const char* kPaths[6] = {"textures/environment/rain.png", "textures/environment/snow.png", "textures/misc/forcefield.png", "textures/entity/guardian/guardian_beam.png",
                                              "textures/entity/beacon/beacon_beam.png", "textures/entity/end_crystal/end_crystal_beam.png"};
    for (int which = 0; which < 6; ++which) {
        if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", kPaths[which]))) {
            if (auto image = decodePng(*bytes); image && !image->empty()) {
                Texture2D& t = which == 0 ? w.rain : which == 1 ? w.snow : which == 2 ? w.forcefield : which == 3 ? w.beam : which == 4 ? w.beacon : w.crystalBeam;
                t = Texture2D(*image, FilterMode::Nearest);
                t.bind(0);
                gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
                gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
            }
        }
    }
    if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/environment/clouds.png"))) {
        if (auto image = decodePng(*bytes); image && !image->empty() && image->width == image->height) {
            w.cloudSize = image->width;
            w.clouds.resize(static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height));
            for (int y = 0; y < image->height; ++y) {
                for (int x = 0; x < image->width; ++x) w.clouds[static_cast<std::size_t>(y * image->width + x)] = image->alphaAt(x, y) >= 10 ? 1 : 0;
            }
        }
    }
    w.white = Texture2D(Image{1, 1, {255, 255, 255, 255}}, FilterMode::Nearest);  // (the clouds are a colour, not a picture)
}

Texture2D Particles::repeatingPicture(const char* path) {
    if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", path))) {
        if (auto image = decodePng(*bytes); image && !image->empty()) {
            Texture2D t(*image, FilterMode::Nearest);
            t.bind(0);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
            return t;
        }
    }
    return Texture2D(Image{1, 1, {0, 0, 0, 255}}, FilterMode::Nearest);  // (a pack without it: black, and not looked for again)
}

// WeatherEffectRenderer: every column round the player is a quad a block wide, standing up and turned to the camera, from the lower to the
// upper height, with environment/rain.png or snow.png on it at 4 blocks to the picture's height (64 texels a block). Rain scrolls down at
// 3 to 4 times 1/32 a tick by the column (u fixed, v from the tick and the column's hash); snow drifts slowly with a sideways sway, and is
// drawn lighter ((l x 3 + 15) / 4). Drawn see-through with the entity shader, one draw a light, fading with distance and the rain level.
void Particles::renderWeather(WorldRenderer& world, const Camera& camera, double partialTick, const std::vector<WeatherColumn>& columns, float rain, long long ticks,
                              const std::vector<BoltDraw>& bolts, float gamma) {
    if ((columns.empty() || rain <= 0.0f) && bolts.empty()) return;
    if (!columns.empty() && rain > 0.0f) {
        ensureWeatherGl();
        WeatherGl& w = *weatherGl_;
        const auto mix = [](std::uint64_t v) {
            v ^= v >> 33;
            v *= 0xff51afd7ed558ccdull;
            v ^= v >> 33;
            v *= 0xc4ceb9fe1a85ec53ull;
            return v ^ (v >> 33);
        };
        const double pt = partialTick;
        // By kind and light (snow << 8 | sky << 4 | block), and drawn 64 columns at a time: one list of them all was a 72 KB block every frame,
        // which the Wii's heap does not always have.
        std::map<int, std::vector<entity_draw::Vertex>> groups;
        constexpr std::size_t kBatch = 64 * 6;
        gl::Enable(gl::DEPTH_TEST);
        gl::Disable(gl::CULL_FACE);
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        gl::DepthMask(gl::FALSE_);
        w.shader.use();
        gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
        gl::Uniform1i(w.uSkin, 0);
        gl::Uniform3f(w.uTint, 1.0f, 1.0f, 1.0f);
        gl::Uniform1f(w.uHurt, 0.0f);
        gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 1.0f);
        gl::BindVertexArray(w.vao);
        gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
        const auto draw = [&](int key, std::vector<entity_draw::Vertex>& list) {
            if (list.empty()) return;
            (key & 256 ? w.snow : w.rain).bind(0);
            const auto light = entityLightColor((key >> 4) & 15, key & 15, gamma);
            gl::Uniform3f(w.uLight, light[0], light[1], light[2]);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(entity_draw::Vertex)), list.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
            list.clear();
        };
        // WeatherEffectRenderer.prepareInstances: each column see-through by its distance, lerp(min(d^2 / r^2, 1), 1 (snow 0.8), 0.5),
        // times the rain level. (r: how far out the columns go.)
        double radius = 1.0;
        for (const WeatherColumn& c : columns) radius = std::max({radius, std::abs(c.x + 0.5 - camera.x), std::abs(c.z + 0.5 - camera.z)});
        for (const WeatherColumn& c : columns) {
            const std::uint64_t h = mix(static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.x)) * 0x9E3779B97F4A7C15ull ^ static_cast<std::uint64_t>(static_cast<std::uint32_t>(c.z)) * 0xC2B2AE3D27D4EB4Full);
            const double r0 = static_cast<double>(h & 0xFFFF) / 65536.0, r1 = static_cast<double>((h >> 16) & 0xFFFF) / 65536.0;
            const double r2 = static_cast<double>((h >> 32) & 0xFFFF) / 65536.0;
            double u = 0.0, v = 0.0;
            int sky = c.sky, block = c.block;
            if (!c.snow) {
                const std::int32_t x = c.x, z = c.z;
                const std::uint32_t j = (static_cast<std::uint32_t>(x) * static_cast<std::uint32_t>(x) * 3121u + static_cast<std::uint32_t>(x) * 45238971u +
                                         static_cast<std::uint32_t>(z) * static_cast<std::uint32_t>(z) * 418711u + static_cast<std::uint32_t>(z) * 13761u) & 0xFFu;
                const double speed = 3.0 + r0;
                v = std::fmod(-(static_cast<double>((ticks & 131071) + j) + pt) / 32.0 * speed, 32.0);
            } else {
                const double t = static_cast<double>(ticks % 100000) + pt;
                const double g0 = (r1 - 0.5) * 2.0, g1 = (r2 - 0.5) * 2.0;  // (in place of two gaussians)
                u = std::fmod(r0 + t * 0.01 * g0, 1.0);
                v = std::fmod(-(static_cast<double>(ticks & 511) + pt) / 512.0 + r1 + t * g1 * 0.001, 1.0);
                sky = (sky * 3 + 15) / 4;
                block = (block * 3 + 15) / 4;
            }
            const double cx = c.x + 0.5 - camera.x, cz = c.z + 0.5 - camera.z;
            double sx = -cz, sz = cx;
            const double len = std::sqrt(sx * sx + sz * sz);
            if (len < 1.0e-4) sx = 1.0, sz = 0.0;
            else sx /= len, sz /= len;
            const float ax = static_cast<float>(cx - sx * 0.5), az = static_cast<float>(cz - sz * 0.5), bx = static_cast<float>(cx + sx * 0.5), bz = static_cast<float>(cz + sz * 0.5);
            const float y0 = static_cast<float>(c.lower - camera.y), y1 = static_cast<float>(c.upper - camera.y);
            const float vTop = static_cast<float>(c.lower * 0.25 + v), vBottom = static_cast<float>(c.upper * 0.25 + v);
            const float u0 = static_cast<float>(u), u1 = static_cast<float>(u + 1.0);
            const int key = (c.snow ? 256 : 0) | sky << 4 | block;
            std::vector<entity_draw::Vertex>& out = groups[key];
            const double near = std::min((cx * cx + cz * cz) / (radius * radius), 1.0), top = c.snow ? 0.8 : 1.0;
            const float alpha = static_cast<float>((top + (0.5 - top) * near) * rain);
            const entity_draw::Vertex a{ax, y1, az, u0, vTop, alpha}, b{bx, y1, bz, u1, vTop, alpha}, cc{bx, y0, bz, u1, vBottom, alpha}, d{ax, y0, az, u0, vBottom, alpha};
            out.insert(out.end(), {a, b, cc, a, cc, d});
            if (out.size() >= kBatch) draw(key, out);
        }
        for (auto& [key, list] : groups) draw(key, list);
        gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 0.0f);  // (the other things this shader draws are shaded)
        gl::BindVertexArray(0);
        gl::DepthMask(gl::TRUE_);
        gl::Disable(gl::BLEND);
    }
    if (bolts.empty()) return;
    if (!whiteLoaded_) {
        whiteLayer_ = models_.layerSoon("block/white_concrete");
        whiteLoaded_ = true;
    }
    const auto forward = camera.look.forward();
    std::vector<MeshVertex> quads;
    const auto vertex = [&](double ox, double oy, double oz, std::array<std::uint8_t, 3> rgb, std::uint8_t sky, std::uint8_t block) {
        MeshVertex m{};
        m.x = static_cast<std::int16_t>(std::lround(ox * kMeshScale));
        m.y = static_cast<std::int16_t>(std::lround(oy * kMeshScale));
        m.z = static_cast<std::int16_t>(std::lround(oz * kMeshScale));
        m.layer = static_cast<std::int16_t>(whiteLayer_);
        m.u = m.v = static_cast<std::int16_t>(std::lround(0.5 * kMeshScale));
        m.r = rgb[0];
        m.g = rgb[1];
        m.b = rgb[2];
        m.shade = 255;
        m.sky = sky;
        m.block = block;
        quads.push_back(m);
    };
    // A quad standing up at (x, z), turned across the line from the camera, from y0 to y1 and `half` wide either side.
    const auto upright = [&](double x, double y0, double y1, double z, double half, std::array<std::uint8_t, 3> rgb, std::uint8_t sky, std::uint8_t block) {
        double sx = -(z - camera.z), sz = x - camera.x;
        const double len = std::sqrt(sx * sx + sz * sz);
        if (len < 1.0e-4) sx = 1.0, sz = 0.0;
        else sx /= len, sz /= len;
        const double ax = x - camera.x - sx * half, az = z - camera.z - sz * half, bx = x - camera.x + sx * half, bz = z - camera.z + sz * half;
        vertex(ax, y0 - camera.y, az, rgb, sky, block);
        vertex(bx, y0 - camera.y, bz, rgb, sky, block);
        vertex(bx, y1 - camera.y, bz, rgb, sky, block);
        vertex(ax, y1 - camera.y, az, rgb, sky, block);
    };
    const auto hash = [](std::uint64_t v) {
        v ^= v >> 33;
        v *= 0xff51afd7ed558ccdull;
        v ^= v >> 33;
        v *= 0xc4ceb9fe1a85ec53ull;
        return v ^ (v >> 33);
    };
    for (const BoltDraw& b : bolts) {  // LightningBoltRenderer: a jagged line from the strike up into the sky
        double x = b.x, z = b.z;
        std::uint64_t h = b.seed;
        for (int seg = 0; seg < 16; ++seg) {
            h = hash(h + 1);
            const double nx = x + (static_cast<double>(h & 0xFF) / 255.0 - 0.5) * 1.6, nz = z + (static_cast<double>((h >> 8) & 0xFF) / 255.0 - 0.5) * 1.6;
            const double y0 = b.y + seg * 8.0;
            upright(x, y0, y0 + 8.0, z, 0.12, {235, 240, 255}, 255, 255);
            x = nx;
            z = nz;
        }
    }
    (void)forward;
    if (quads.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    world.drawHeld(world.viewProjection(), quads);
}

}  // namespace falcon

namespace falcon {

// WorldBorderRenderer: the walls within the render distance of the camera, textures/misc/forcefield.png two blocks to the picture, scrolling
// over 3 seconds, tinted by the border's state and faded in as the camera nears ((1 - distance / render distance)^4), drawn adding light
// (the tint scaled by that fade stands in for the vertex alpha) from the render distance below the camera to as far above it.
// Drawn with the game's polygon offset, so a block face on the line itself does not flicker through.
// CloudRenderer: clouds.png tiled over the sky, each texel a 12 x 12 cell (a cloud where its alpha is 10 or more), the pattern
// drifting 0.03 blocks a tick towards -x and set 3.96 blocks along z. Fancy: a 4-block box a cell, its top 1.0, bottom 0.7, x sides 0.9
// and z sides 0.8 of the colour, a side only where the next cell has no cloud and only when it faces the camera; fast: one flat quad.
// Out to the Cloud Distance, fogged from the camera to there; drawn with depth (a near cloud hides a far one, as the game's two passes
// have it) and without the far plane's clipping (depth clamp), so they reach past the chunks. The buffer is made again only when the
// camera crosses into another cell (or above / into / below the layer); the entity shader's uOffset places it. ponytail: FALCON_LOW_MEM (the Wii, where GX clips at the far
// plane anyway) stops them at the far plane, which WorldRenderer keeps at 4 times the render distance or more there.
void Particles::renderClouds(WorldRenderer& world, const Camera& camera, double partialTick, long long ticks, bool fancy, int rangeChunks,
                             const std::array<float, 4>& color, float height, const std::array<float, 3>& fogColor) {
    if (color[3] <= 0.0f || rangeChunks <= 0) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    const int size = w.cloudSize;
    if (size == 0) return;
    constexpr double kCell = 12.0;
    static const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
    const double period = size * kCell / 0.03;  // (ticks for the pattern to come round again)
    const double drift = (std::fmod(static_cast<double>(ticks), period) + partialTick) * 0.03;
    const double wx = camera.x + drift, wz = camera.z + 3.96;
    const long long cellX = static_cast<long long>(std::floor(wx / kCell)), cellZ = static_cast<long long>(std::floor(wz / kCell));
    const float inX = static_cast<float>(wx - static_cast<double>(cellX) * kCell), inZ = static_cast<float>(wz - static_cast<double>(cellZ) * kCell);
    const float y0 = static_cast<float>(height - camera.y), y1 = y0 + (fancy ? 4.0f : 0.0f);
    const float fogEnd = static_cast<float>(rangeChunks) * 16.0f;
    // (FALCON_LOW_MEM: 4 render distances, as far as the game keeps its far plane; Ty, 2026-12-28)
    const float reach = lowMemory ? std::min({fogEnd, world.farPlane() - 16.0f, world.lowMemoryCloudReach()}) : fogEnd;
    // (FALCON_LOW_MEM: the layer ends near, so it fades out over its last 40% instead of from the camera, or the clouds overhead would be half fog)
    const float fogFar = lowMemory ? std::hypot(reach, std::abs(y0) + 4.0f) : fogEnd, fogNear = lowMemory ? fogFar * 0.6f : 0.0f;
    const long long side = y0 > 0.0f ? 0 : y1 < 0.0f ? 2 : 1;  // the camera below, in or above the layer
    const std::array<long long, 6> key = {cellX, cellZ, side, fancy ? 1 : 0, static_cast<long long>(reach), static_cast<long long>(color[3] * 255.0f)};
    WeatherGl::Clouds& layer = w.cloudsOf[static_cast<std::size_t>(world.view())];
    if (key != layer.key || layer.first[4] == 0) try {  // (no room to rebuild them, the Wii: the old clouds stay, tried again next frame)
        // The cells round the camera's, each at (dx * 12, dz * 12) from the corner of the camera's cell (placed by the matrix below),
        // y 0 the bottom of the layer.
        const int radius = static_cast<int>(std::ceil(reach / kCell)) + 1;
        const float h = fancy ? 4.0f : 0.0f;
        const auto cloudAt = [&](long long x, long long z) {
            const auto wrap = [size](long long v) { return static_cast<std::size_t>(((v % size) + size) % size); };
            return w.clouds[wrap(z) * static_cast<std::size_t>(size) + wrap(x)] != 0;
        };
        // One list, face by face (top, bottom, x sides, z sides: each its own shade), counted first so it is made once at its size.
        std::vector<entity_draw::Vertex> all;
        std::size_t count = 0;
        int want = -1;  // (the face being written; -1: only counting)
        const float a = color[3];
        const auto quad = [&](int face, std::array<float, 3> p, std::array<float, 3> q, std::array<float, 3> r, std::array<float, 3> t) {
            if (want < 0) {
                count += 6;
                return;
            }
            if (face != want) return;
            const entity_draw::Vertex vp{p[0], p[1], p[2], 0, 0, a}, vq{q[0], q[1], q[2], 0, 0, a}, vr{r[0], r[1], r[2], 0, 0, a}, vt{t[0], t[1], t[2], 0, 0, a};
            all.insert(all.end(), {vp, vq, vr, vp, vr, vt});
        };
        // Which cells have a cloud (1) and are near enough (2); one more round the edge, for the sides' neighbours.
        const double limit = reach + kCell;
        const int across = 2 * radius + 3;
        std::vector<unsigned char> grid(static_cast<std::size_t>(across) * static_cast<std::size_t>(across));
        const auto cell = [&](int dx, int dz) -> unsigned char& { return grid[static_cast<std::size_t>(dz + radius + 1) * static_cast<std::size_t>(across) + static_cast<std::size_t>(dx + radius + 1)]; };
        for (int dz = -radius - 1; dz <= radius + 1; ++dz) {
            for (int dx = -radius - 1; dx <= radius + 1; ++dx) {
                const double nx = std::max(0, std::abs(dx) - 1) * kCell, nz = std::max(0, std::abs(dz) - 1) * kCell;  // (the nearest the cell gets)
                const bool near = nx * nx + nz * nz <= limit * limit && std::abs(dx) <= radius && std::abs(dz) <= radius;
                cell(dx, dz) = static_cast<unsigned char>((cloudAt(cellX + dx, cellZ + dz) ? 1 : 0) | (near ? 2 : 0));
            }
        }
        // Cells in a row share one long face on a console: a third of the corners, so 4 render distances of clouds fit where 8 chunks did.
        const int longest = lowMemory ? 8 : 1;
        const auto runs = [&](bool alongX, const auto& has, const auto& emit) {
            for (int row = -radius; row <= radius; ++row) {
                for (int at = -radius; at <= radius;) {
                    int n = 0;
                    while (n < longest && at + n <= radius && (alongX ? has(at + n, row) : has(row, at + n))) ++n;
                    if (n > 0) emit(static_cast<float>((alongX ? at : row) * kCell), static_cast<float>((alongX ? row : at) * kCell), static_cast<float>(n * kCell));
                    at += std::max(1, n);
                }
            }
        };
        const float c = static_cast<float>(kCell);
        const auto cells = [&] {
            const auto here = [&](int dx, int dz) { return cell(dx, dz) == 3; };
            if (!fancy) {
                runs(true, here, [&](float x, float z, float l) { quad(side == 2 ? 0 : 1, {x, 0, z}, {x + l, 0, z}, {x + l, 0, z + c}, {x, 0, z + c}); });
                return;
            }
            if (side >= 1) runs(true, here, [&](float x, float z, float l) { quad(0, {x, h, z}, {x + l, h, z}, {x + l, h, z + c}, {x, h, z + c}); });  // (seen from above, or from inside)
            if (side <= 1) runs(true, here, [&](float x, float z, float l) { quad(1, {x, 0, z}, {x, 0, z + c}, {x + l, 0, z + c}, {x + l, 0, z}); });
            // A side only where the next cell is clear, and only the one that faces the camera.
            runs(false, [&](int dx, int dz) { return here(dx, dz) && ((dx > 0 && (cell(dx - 1, dz) & 1) == 0) || (dx < 0 && (cell(dx + 1, dz) & 1) == 0)); },
                 [&](float x, float z, float l) { const float s = x > 0.0f ? x : x + c; quad(2, {s, 0, z}, {s, h, z}, {s, h, z + l}, {s, 0, z + l}); });
            runs(true, [&](int dx, int dz) { return here(dx, dz) && ((dz > 0 && (cell(dx, dz - 1) & 1) == 0) || (dz < 0 && (cell(dx, dz + 1) & 1) == 0)); },
                 [&](float x, float z, float l) { const float s = z > 0.0f ? z : z + c; quad(3, {x, 0, s}, {x + l, 0, s}, {x + l, h, s}, {x, h, s}); });
        };
        cells();
        all.reserve(count);
        for (want = 0; want < 4; ++want) {
            layer.first[want] = static_cast<int>(all.size());
            cells();
        }
        layer.first[4] = static_cast<int>(all.size());
        gl::BindBuffer(gl::ARRAY_BUFFER, layer.vbo);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(all.size() * sizeof(entity_draw::Vertex)), all.data(), gl::STATIC_DRAW);
        layer.key = key;
        static const bool tell = std::getenv("FALCON_CLOUDS_LOG") != nullptr;
        if (tell) std::printf("clouds: to %.0f blocks, %zu corners, %zu KB\n", static_cast<double>(reach), all.size(), all.size() * sizeof(entity_draw::Vertex) / 1024);
    } catch (const std::bad_alloc&) {
    }
    if (layer.first[4] == 0) return;
    gl::Enable(gl::DEPTH_TEST);
    if (!lowMemory) gl::Enable(gl::DEPTH_CLAMP);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::TRUE_);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform3f(w.shader.uniform("uOffset"), -inX, y0, -inZ);  // (the corner of the camera's cell, the bottom of the layer)
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 1.0f);
    gl::Uniform3f(w.shader.uniform("uFogColor"), fogColor[0], fogColor[1], fogColor[2]);
    gl::Uniform4f(w.shader.uniform("uFog"), fogNear, fogFar, 0.0f, 0.0f);
    w.white.bind(0);
    gl::BindVertexArray(layer.vao);
    static constexpr float kShade[4] = {1.0f, 0.7f, 0.9f, 0.8f};
    for (std::size_t f = 0; f < 4; ++f) {
        const int count = layer.first[f + 1] - layer.first[f];
        if (count == 0) continue;
        gl::Uniform3f(w.uTint, color[0] * kShade[f], color[1] * kShade[f], color[2] * kShade[f]);
        gl::DrawArrays(gl::TRIANGLES, layer.first[f], count);
    }
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 0.0f);  // (what else this shader draws: shaded, unfogged)
    gl::Uniform4f(w.shader.uniform("uFog"), 0.0f, 0.0f, 0.0f, 0.0f);
    gl::Uniform3f(w.shader.uniform("uOffset"), 0.0f, 0.0f, 0.0f);
    gl::Uniform3f(w.uTint, 1.0f, 1.0f, 1.0f);
    gl::BindVertexArray(0);
    gl::Disable(gl::BLEND);
    if (!lowMemory) gl::Disable(gl::DEPTH_CLAMP);
}

void Particles::renderBorder(WorldRenderer& world, const Camera& camera, const BorderDraw& b) {
    const double d = b.renderDistance;
    if (camera.x < b.maxX - d && camera.x > b.minX + d && camera.z < b.maxZ - d && camera.z > b.minZ + d) return;
    const double inside = std::min(std::min(camera.x - b.minX, b.maxX - camera.x), std::min(camera.z - b.minZ, b.maxZ - camera.z));
    const double alpha = std::clamp(std::pow(1.0 - inside / d, 4.0), 0.0, 1.0);
    if (alpha <= 0.0) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    const float m = static_cast<float>(b.millis % 3000) / 3000.0f;
    const float y0 = static_cast<float>(-d), y1 = static_cast<float>(d);
    const float v0 = m - static_cast<float>((camera.y - d) * 0.5), v1 = m - static_cast<float>((camera.y + d) * 0.5);
    std::vector<entity_draw::Vertex> quads;
    // One wall: along `along` (x or z) at the fixed `at`, from lo to hi, a quad a block wide at a time near the camera.
    const auto wall = [&](bool alongZ, double at, double lo, double hi) {
        const double cam = alongZ ? camera.z : camera.x;
        for (double s = std::max(std::floor(cam - d), lo); s < std::min(std::ceil(cam + d), hi); s += 1.0) {
            const double t = std::min(1.0, hi - s);
            const float ua = m + static_cast<float>(s * 0.5), ub = m + static_cast<float>((s + t) * 0.5);
            const auto point = [&](double along, float y, float u, float v) {
                const float px = static_cast<float>((alongZ ? at : along) - camera.x), pz = static_cast<float>((alongZ ? along : at) - camera.z);
                return entity_draw::Vertex{px, y, pz, u, v, 1.0f};
            };
            const entity_draw::Vertex a = point(s, y0, ua, v0), bb = point(s + t, y0, ub, v0), c = point(s + t, y1, ub, v1), e = point(s, y1, ua, v1);
            quads.insert(quads.end(), {a, bb, c, a, c, e});
        }
    };
    if (camera.x > b.maxX - d) wall(true, b.maxX, b.minZ, b.maxZ);
    if (camera.x < b.minX + d) wall(true, b.minX, b.minZ, b.maxZ);
    if (camera.z > b.maxZ - d) wall(false, b.maxZ, b.minX, b.maxX);
    if (camera.z < b.minZ + d) wall(false, b.minZ, b.minX, b.maxX);
    if (quads.empty()) return;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE, gl::ONE, gl::ONE);
    if (gl::PolygonOffset != nullptr) {  // (RenderTypes.worldBorder: POLYGON_OFFSET layering, so a block face on the line does not flicker through it)
        gl::Enable(gl::POLYGON_OFFSET_FILL);
        gl::PolygonOffset(-3.0f, -3.0f);
    }
    gl::DepthMask(gl::FALSE_);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform1i(w.uSkin, 0);
    const float a = static_cast<float>(alpha);
    gl::Uniform3f(w.uTint, static_cast<float>((b.rgb >> 16) & 0xFF) / 255.0f * a, static_cast<float>((b.rgb >> 8) & 0xFF) / 255.0f * a, static_cast<float>(b.rgb & 0xFF) / 255.0f * a);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    w.forcefield.bind(0);
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(quads.size() * sizeof(entity_draw::Vertex)), quads.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(quads.size()));
    gl::BindVertexArray(0);
    if (gl::PolygonOffset != nullptr) gl::Disable(gl::POLYGON_OFFSET_FILL);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
}

}  // namespace falcon

namespace falcon {

// GuardianRenderer's beam: two crossed strips 0.4 wide along the line from the eye to the target, turning (-0.075 a tick) and its picture
// running along it (0.5 a tick, 2.5 to a block), coloured from purple to pale yellow as the attack comes (64 + 191 c^2, 32 + 191 c^2,
// 128 - 64 c^2), not lit by the world, with its end cap.
// EntityRenderer.extractShadow: misc/shadow.png laid on the top of every full block under a thing, fading with the distance from the eyes (gone at
// 16 blocks), with the depth below the feet and with the light there (none at light 3 and less). Each square is cut to the shadow's own, so
// nothing clear is filled, and all of them go out in one draw.
void Particles::renderShadows(WorldRenderer& world, const Camera& camera, const std::vector<Shadow>& shadows, float darkSteps, float ambient) {
    std::vector<entity_draw::Vertex> quads;
    const Level& level = world.level();
    const BlockRegistry& registry = blockRegistry();
    const auto fl = [](double v) { return static_cast<int>(std::floor(v)); };
    for (const Shadow& s : shadows) {
        const double dx = s.at[0] - camera.x, dy = s.at[1] - camera.y, dz = s.at[2] - camera.z;
        const double power = (1.0 - (dx * dx + dy * dy + dz * dz) / 256.0) * static_cast<double>(s.strength), r = static_cast<double>(s.radius);
        if (power <= 0.0 || r <= 0.0) continue;
        for (int y = fl(s.at[1] - std::min(power / 0.5, r)); y <= fl(s.at[1]); ++y) {
            const double faded = power - (s.at[1] - y) * 0.5;
            if (faded <= 0.0) continue;
            for (int z = fl(s.at[2] - r); z <= fl(s.at[2] + r); ++z) {
                for (int x = fl(s.at[0] - r); x <= fl(s.at[0] + r); ++x) {
                    if (!registry.state(level.block(x, y - 1, z)).has(kStateFullCollision)) continue;
                    int sky = 0, block = 0;
                    world.lightAt(x, y, z, sky, block);
                    const float light = std::max(static_cast<float>(block), static_cast<float>(sky) - darkSteps);
                    if (light <= 3.0f) continue;
                    const float l = light / 15.0f, bright = ambient + (1.0f - ambient) * l / (4.0f - 3.0f * l);
                    const float alpha = std::min(1.0f, static_cast<float>(faded) * 0.5f * bright);
                    const double x0 = std::max<double>(x, s.at[0] - r), x1 = std::min<double>(x + 1, s.at[0] + r);
                    const double z0 = std::max<double>(z, s.at[2] - r), z1 = std::min<double>(z + 1, s.at[2] + r);
                    const auto corner = [&](double px, double pz) {
                        const double k = static_cast<double>(entity_draw::kGlintZ);  // (a little nearer the eyes than the ground it lies on)
                        return entity_draw::Vertex{static_cast<float>((px - camera.x) * k), static_cast<float>((y - camera.y) * k), static_cast<float>((pz - camera.z) * k),
                                                   static_cast<float>((px - s.at[0]) / (2.0 * r) + 0.5), static_cast<float>((pz - s.at[2]) / (2.0 * r) + 0.5), alpha};
                    };
                    const entity_draw::Vertex a = corner(x0, z0), b = corner(x0, z1), c = corner(x1, z1), d = corner(x1, z0);
                    quads.insert(quads.end(), {a, b, c, a, c, d});
                }
            }
        }
    }
    if (quads.empty()) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    if (w.shadow.id() == 0) w.shadow = repeatingPicture("textures/misc/shadow.png");
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::FALSE_);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform3f(w.uTint, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 1.0f);
    w.shadow.bind(0);
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(quads.size() * sizeof(entity_draw::Vertex)), quads.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(quads.size()));
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 0.0f);
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

void Particles::renderBeams(WorldRenderer& world, const Camera& camera, const std::vector<Beam>& beams) {
    if (beams.empty()) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);  // (the picture's clear parts: the shader keeps them, so they are blended away)
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::FALSE_);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    w.beam.bind(0);
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    for (const Beam& b : beams) {
        const double dx = b.to[0] - b.from[0], dy = b.to[1] - b.from[1], dz = b.to[2] - b.from[2];
        const double n = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (n < 1.0e-3) continue;
        const std::array<double, 3> a{dx / n, dy / n, dz / n};
        // two directions square to the beam
        std::array<double, 3> u = std::abs(a[1]) < 0.99 ? std::array<double, 3>{-a[2], 0.0, a[0]} : std::array<double, 3>{1.0, 0.0, 0.0};
        const double ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        for (double& c : u) c /= ul;
        const std::array<double, 3> v{a[1] * u[2] - a[2] * u[1], a[2] * u[0] - a[0] * u[2], a[0] * u[1] - a[1] * u[0]};
        if (b.crystal) {  // EnderDragonRenderer.renderCrystalBeams: an eight-sided tube 0.75 round, black at the dragon to white at the crystal, scrolling
            const double v0 = -b.time * 0.01, v1 = n / 32.0 - b.time * 0.01;
            std::vector<entity_draw::Vertex> tube;
            const auto ring = [&](int s, double along, double vv, float shade) {
                const double t = static_cast<double>(s) * 3.14159265358979 * 2.0 / 8.0, c = std::cos(t) * 0.75, sn = std::sin(t) * 0.75;
                return entity_draw::Vertex{static_cast<float>(b.from[0] + a[0] * along + u[0] * c + v[0] * sn - camera.x), static_cast<float>(b.from[1] + a[1] * along + u[1] * c + v[1] * sn - camera.y),
                                           static_cast<float>(b.from[2] + a[2] * along + u[2] * c + v[2] * sn - camera.z), static_cast<float>(s) / 8.0f, static_cast<float>(vv), shade};
            };
            for (int s = 0; s < 8; ++s) {
                const entity_draw::Vertex p0 = ring(s, 0.0, v0, 0.0f), p1 = ring(s + 1, 0.0, v0, 0.0f), p2 = ring(s + 1, n, v1, 1.0f), p3 = ring(s, n, v1, 1.0f);
                tube.insert(tube.end(), {p0, p1, p2, p0, p2, p3});
            }
            w.crystalBeam.bind(0);
            gl::Uniform3f(w.uTint, 1.0f, 1.0f, 1.0f);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(tube.size() * sizeof(entity_draw::Vertex)), tube.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(tube.size()));
            w.beam.bind(0);
            continue;
        }
        const double spin = b.time * 0.05 * -1.5, scroll = std::fmod(b.time * 0.5, 1.0);
        const float v0 = static_cast<float>(-1.0 + scroll), v1 = static_cast<float>(n * 2.5 + -1.0 + scroll);
        std::vector<entity_draw::Vertex> quads;
        for (const double turn : {spin + 3.14159265358979, spin + 3.14159265358979 * 1.5}) {
            const double c = std::cos(turn) * 0.2, sn = std::sin(turn) * 0.2;
            const std::array<double, 3> off{u[0] * c + v[0] * sn, u[1] * c + v[1] * sn, u[2] * c + v[2] * sn};
            const auto at = [&](double along, double side, float uu, float vv) {
                return entity_draw::Vertex{static_cast<float>(b.from[0] + a[0] * along + off[0] * side - camera.x), static_cast<float>(b.from[1] + a[1] * along + off[1] * side - camera.y),
                                           static_cast<float>(b.from[2] + a[2] * along + off[2] * side - camera.z), uu, vv, 1.0f};
            };
            const entity_draw::Vertex p0 = at(n, 1.0, 0.4999f, v1), p1 = at(0.0, 1.0, 0.4999f, v0), p2 = at(0.0, -1.0, 0.0f, v0), p3 = at(n, -1.0, 0.0f, v1);
            quads.insert(quads.end(), {p0, p1, p2, p0, p2, p3});
        }
        {  // the end cap: a square 0.282 from the beam's line at its far end, the picture's right half, flickering between its two rows
            const float row = static_cast<long long>(b.time) % 2 == 0 ? 0.5f : 0.0f;
            const auto corner = [&](double turn, float uu, float vv) {
                const double c = std::cos(spin + turn) * 0.282, sn = std::sin(spin + turn) * 0.282;
                return entity_draw::Vertex{static_cast<float>(b.from[0] + a[0] * n + u[0] * c + v[0] * sn - camera.x), static_cast<float>(b.from[1] + a[1] * n + u[1] * c + v[1] * sn - camera.y),
                                           static_cast<float>(b.from[2] + a[2] * n + u[2] * c + v[2] * sn - camera.z), uu, vv, 1.0f};
            };
            const double q = 3.14159265358979 / 4.0;
            const entity_draw::Vertex c0 = corner(3.0 * q, 0.5f, row + 0.5f), c1 = corner(q, 1.0f, row + 0.5f), c2 = corner(7.0 * q, 1.0f, row), c3 = corner(5.0 * q, 0.5f, row);
            quads.insert(quads.end(), {c0, c1, c2, c0, c2, c3});
        }
        const double k = static_cast<double>(b.charge) * static_cast<double>(b.charge);
        gl::Uniform3f(w.uTint, static_cast<float>((64.0 + k * 191.0) / 255.0), static_cast<float>((32.0 + k * 191.0) / 255.0), static_cast<float>((128.0 - k * 64.0) / 255.0));
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(quads.size() * sizeof(entity_draw::Vertex)), quads.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(quads.size()));
    }
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

// BeaconBlockEntity.tick: a beam block starts a stretch while there are at most one, extends the last one when it has its colour, and
// otherwise starts a stretch of the average of the last colour and its own (ARGB.average, per channel, floored). Any other block that
// light passes extends the last stretch.
std::vector<Particles::BeaconSegment> Particles::beaconBeamSegments(const std::vector<std::optional<std::uint32_t>>& column) {
    std::vector<BeaconSegment> out;
    for (const auto& block : column) {
        if (!block) {
            if (!out.empty()) ++out.back().height;
            continue;
        }
        const std::uint32_t rgb = *block;
        if (out.size() <= 1) {
            out.push_back({rgb, 1});
        } else if (rgb == out.back().rgb) {
            ++out.back().height;
        } else {
            const std::uint32_t last = out.back().rgb;
            std::uint32_t mixed = 0;
            for (const int shift : {16, 8, 0}) mixed |= ((((last >> shift) & 0xFF) + ((rgb >> shift) & 0xFF)) / 2) << shift;
            out.push_back({mixed, 1});
        }
    }
    return out;
}

// BeaconRenderer.renderBeaconBeam: from the beacon's own block straight up, an inner square 0.2 from the middle turning 2.25 degrees a tick with
// its picture running up it, and round it an unturned square 0.25 wide at an eighth of the opacity; full bright. Each stretch of the beam is
// drawn in its own colour, its picture restarting at its bottom.
// ponytail: 512 blocks high (the game's 2048), and the last stretch runs to that height.

void Particles::renderBeaconBeams(WorldRenderer& world, const Camera& camera, const std::vector<BeaconBeam>& beams) {
    if (beams.empty()) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::DepthMask(gl::FALSE_);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform3f(w.uTint, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 1.0f);
    if (w.gatewayBeam.width() == 0 && std::any_of(beams.begin(), beams.end(), [](const BeaconBeam& b) { return b.reach > 0; }))
        w.gatewayBeam = repeatingPicture("textures/entity/end_portal/end_gateway_beam.png");
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    constexpr double kHeight = 512.0, kPi = 3.14159265358979;
    std::vector<entity_draw::Vertex> quads;
    for (const BeaconBeam& b : beams) {
        const std::vector<BeaconSegment> none{{0xFFFFFFu, static_cast<int>(kHeight)}};  // one white stretch
        const std::vector<BeaconSegment>& stretches = b.segments.empty() ? none : b.segments;
        const double t = std::fmod(b.time, 40.0);
        const double turn = (t * 2.25 - 45.0) * kPi / 180.0;
        const double scroll = (-t * 0.2 - std::floor(-t * 0.1)) - std::floor(-t * 0.2 - std::floor(-t * 0.1));
        const double cx = b.base[0] + 0.5 - camera.x, cz = b.base[2] + 0.5 - camera.z;
        (b.reach > 0 ? w.gatewayBeam : w.beacon).bind(0);
        const double total = b.reach > 0 ? b.reach * 2.0 : kHeight, solid = b.reach > 0 ? 0.15 : 0.2, glow = b.reach > 0 ? 0.175 : 0.25;
        double y0 = 0.0, y1 = 0.0;
        const auto face = [&](double ax, double az, double bx, double bz, double v0, double v1, float alpha) {
            const auto at = [&](double x, double y, double z, float u, double v) {
                return entity_draw::Vertex{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), u, static_cast<float>(v), alpha};
            };
            const entity_draw::Vertex p0 = at(cx + ax, y1, cz + az, 1.0f, v1), p1 = at(cx + ax, y0, cz + az, 1.0f, v0), p2 = at(cx + bx, y0, cz + bz, 0.0f, v0),
                                      p3 = at(cx + bx, y1, cz + bz, 0.0f, v1);
            quads.insert(quads.end(), {p0, p1, p2, p0, p2, p3});
        };
        double c[4][2];
        for (int k = 0; k < 4; ++k) {  // the inner square's corners: 135, 45, 225 and 315 degrees on from the turn
            const double a = turn + kPi * (k == 0 ? 0.75 : k == 1 ? 0.25 : k == 2 ? 1.25 : 1.75);
            c[k][0] = std::cos(a) * solid;
            c[k][1] = std::sin(a) * solid;
        }
        const double v0 = -1.0 + scroll;
        double stretchBottom = 0.0;
        for (std::size_t i = 0; i < stretches.size(); ++i) {
            const BeaconSegment& seg = stretches[i];
            const double height = i + 1 == stretches.size() ? total - stretchBottom : seg.height;
            if (height <= 0.0) break;
            quads.clear();
            gl::Uniform3f(w.uTint, ((seg.rgb >> 16) & 0xFF) / 255.0f, ((seg.rgb >> 8) & 0xFF) / 255.0f, (seg.rgb & 0xFF) / 255.0f);
            y0 = b.base[1] - b.reach - camera.y + stretchBottom;
            y1 = y0 + height;
            const double vi = height * static_cast<double>(b.scale) * 0.5 / solid + v0;
            face(c[0][0], c[0][1], c[1][0], c[1][1], v0, vi, 1.0f);
            face(c[3][0], c[3][1], c[2][0], c[2][1], v0, vi, 1.0f);
            face(c[1][0], c[1][1], c[3][0], c[3][1], v0, vi, 1.0f);
            face(c[2][0], c[2][1], c[0][0], c[0][1], v0, vi, 1.0f);
            const double vo = height * static_cast<double>(b.scale) + v0;
            face(-glow, -glow, glow, -glow, v0, vo, 0.125f);
            face(glow, glow, -glow, glow, v0, vo, 0.125f);
            face(glow, -glow, glow, glow, v0, vo, 0.125f);
            face(-glow, glow, -glow, -glow, v0, vo, 0.125f);
            gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(quads.size() * sizeof(entity_draw::Vertex)), quads.data(), gl::STREAM_DRAW);
            gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(quads.size()));
            stretchBottom += seg.height;
        }
    }
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 0.0f);
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::Disable(gl::BLEND);
}

void Particles::renderConduitWind(WorldRenderer& world, const Camera& camera, const std::vector<std::array<int, 3>>& conduits, long long ticks) {
    if (conduits.empty()) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    const int phase = static_cast<int>(ticks / 66 % 3);
    Texture2D& picture = w.wind[phase == 1 ? 1 : 0];
    if (picture.width() == 0) picture = repeatingPicture(phase == 1 ? "textures/entity/conduit/wind_vertical.png" : "textures/entity/conduit/wind.png");
    if (picture.width() == 0 || picture.height() < 32) return;
    const int frames = std::max(1, picture.height() / 32), frame = static_cast<int>(ticks / 3 % frames);
    std::vector<entity_draw::Vertex> quads;
    // One box of 16 pixels, its faces laid out in the picture as every entity box's are; `turn` puts a corner where it goes.
    const auto box = [&](const std::array<int, 3>& pos, double half, const auto& turn) {
        const auto face = [&](std::array<std::array<double, 3>, 4> c, int u, int v) {
            std::array<entity_draw::Vertex, 4> q;
            for (std::size_t i = 0; i < 4; ++i) {
                const std::array<double, 3> at = turn(c[i]);
                const int du = i == 0 || i == 3 ? 16 : 0, dv = i >= 2 ? 16 : 0;
                q[i] = {static_cast<float>(pos[0] + 0.5 + at[0] * half - camera.x), static_cast<float>(pos[1] + 0.5 + at[1] * half - camera.y), static_cast<float>(pos[2] + 0.5 + at[2] * half - camera.z),
                        static_cast<float>(u + du) / 64.0f, static_cast<float>(frame * 32 + v + dv) / static_cast<float>(frames * 32), 1.0f};
            }
            quads.insert(quads.end(), {q[0], q[1], q[2], q[0], q[2], q[3]});
        };
        face({{{1, -1, 1}, {-1, -1, 1}, {-1, -1, -1}, {1, -1, -1}}}, 16, 0);
        face({{{1, 1, -1}, {-1, 1, -1}, {-1, 1, 1}, {1, 1, 1}}}, 32, 0);
        face({{{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}}}, 0, 16);
        face({{{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}}}, 16, 16);
        face({{{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}}}, 32, 16);
        face({{{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}}}, 48, 16);
    };
    for (const auto& pos : conduits) {
        box(pos, 0.5, [&](const std::array<double, 3>& c) {
            return phase == 1 ? std::array<double, 3>{c[0], -c[2], c[1]} : phase == 2 ? std::array<double, 3>{-c[1], c[0], c[2]} : c;  // (a quarter turn about x, about z)
        });
        box(pos, 0.4375, [](const std::array<double, 3>& c) { return std::array<double, 3>{-c[0], c[1], -c[2]}; });
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);  // (an active conduit is lit by itself)
    gl::Uniform3f(w.uTint, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 0.0f);
    picture.bind(0);
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(quads.size() * sizeof(entity_draw::Vertex)), quads.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(quads.size()));
    gl::BindVertexArray(0);
}

void Particles::renderDragonRays(WorldRenderer& world, const Camera& camera, const std::array<double, 3>& at, float progress) {
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    constexpr float kTau = 6.2831853f;
    const float over = std::clamp((progress - 0.8f) / 0.2f, 0.0f, 1.0f);
    std::minstd_rand random(432);  // (the same rays every frame)
    const auto roll = [&] { return static_cast<float>(random() - 1) / 2147483646.0f; };
    std::vector<entity_draw::Vertex> out;
    // White at the heart, clear magenta at the far end: the green goes twice, as one colour a draw is all there is. All of each ray in
    // (1, 0.5, 1), and its near half again in green, which adds up to the game's own fall within a tenth.
    std::vector<entity_draw::Vertex> near;
    const int count = static_cast<int>((progress + progress * progress) / 2.0f * 60.0f);
    for (int i = 0; i < count; ++i) {
        // a random way out, turning a quarter round over the death, and two directions square to it
        const float yaw = roll() * kTau + progress * kTau / 4.0f, up = roll() * 2.0f - 1.0f, flat = std::sqrt(std::max(0.0f, 1.0f - up * up)), spin = roll() * kTau;
        const std::array<float, 3> d{std::cos(yaw) * flat, up, std::sin(yaw) * flat}, a{-std::sin(yaw), 0.0f, std::cos(yaw)};
        const std::array<float, 3> b{d[1] * a[2] - d[2] * a[1], d[2] * a[0] - d[0] * a[2], d[0] * a[1] - d[1] * a[0]};
        const float length = roll() * 20.0f + 5.0f + over * 10.0f, width = roll() * 2.0f + 1.0f + over * 2.0f;
        const auto corner = [&](float across, float along) {
            const float u = (across * std::cos(spin) - along * std::sin(spin)) * width, v = (across * std::sin(spin) + along * std::cos(spin)) * width;
            entity_draw::Vertex p{};
            p.x = static_cast<float>(at[0] - camera.x) + d[0] * length + a[0] * u + b[0] * v;
            p.y = static_cast<float>(at[1] - camera.y) + d[1] * length + a[1] * u + b[1] * v;
            p.z = static_cast<float>(at[2] - camera.z) + d[2] * length + a[2] * u + b[2] * v;
            return p;  // (clear at its far end)
        };
        const entity_draw::Vertex from{static_cast<float>(at[0] - camera.x), static_cast<float>(at[1] - camera.y), static_cast<float>(at[2] - camera.z), 0.0f, 0.0f, 1.0f - over};
        const entity_draw::Vertex p0 = corner(-0.866f, -0.5f), p1 = corner(0.866f, -0.5f), p2 = corner(0.0f, 1.0f);
        out.insert(out.end(), {from, p0, p1, from, p1, p2, from, p2, p0});
        const auto half = [&](entity_draw::Vertex p) {
            p.x = (p.x + from.x) * 0.5f, p.y = (p.y + from.y) * 0.5f, p.z = (p.z + from.z) * 0.5f;
            return p;
        };
        const entity_draw::Vertex h0 = half(p0), h1 = half(p1), h2 = half(p2);
        near.insert(near.end(), {from, h0, h1, from, h1, h2, from, h2, h0});
    }
    if (out.empty()) return;
    const auto whole = static_cast<gl::GLsizei>(out.size());
    out.insert(out.end(), near.begin(), near.end());
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE, gl::ONE, gl::ONE);
    gl::DepthMask(gl::FALSE_);
    w.shader.use();
    gl::UniformMatrix4fv(w.uProj, 1, 0, world.viewProjection().m.data());
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform3f(w.uTint, 1.0f, 0.5f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 1.0f);
    w.white.bind(0);
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(out.size() * sizeof(entity_draw::Vertex)), out.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, whole);
    gl::Uniform3f(w.uTint, 0.0f, 0.5f, 0.0f);
    gl::DrawArrays(gl::TRIANGLES, whole, static_cast<gl::GLsizei>(near.size()));
    gl::Uniform1f(w.shader.uniform("uShadeIsAlpha"), 0.0f);
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::Disable(gl::BLEND);
}

// The faces are cut to the screen and handed over already projected, so a picture fixed to the screen is a plain one on them: no shader of its own,
// and the Wii's GX draws it as it draws any textured triangles. Each layer is one more draw, added on. The block's own quad (block_models.cpp,
// a still picture) lies under it: what is drawn farther than kReach, and on Vulkan.
// FALCON_PORTAL_LAYERS=<n>: that many layers of stars at most (0: the still picture), as each fills the portal's part of the screen again.
void Particles::renderEndPortals(WorldRenderer& world, const Camera& camera, const std::vector<PortalBlock>& blocks, double time) {
    static const int most = [] {
        const char* const v = std::getenv("FALCON_PORTAL_LAYERS");
        return v != nullptr ? std::atoi(v) : 16;
    }();
    constexpr double kReach = 96.0;
    if (blocks.empty() || most <= 0) return;
    const std::array<float, 16>& m = world.viewProjection().m;
    using Clip = std::array<float, 4>;
    std::vector<entity_draw::Vertex> flat, layer;
    std::size_t portalEnd = 0;
    const auto face = [&](const std::array<std::array<float, 3>, 4>& corners, const std::array<int, 3>& pos) {
#ifdef __3DS__  // (its depth goes by the distance, which a face laid out on the screen has lost: the GPU gets the face itself, and where the picture lies by uPicture)
        for (const std::size_t i : {0, 1, 2, 0, 2, 3}) {
            constexpr float kNearer = 0.998f;  // (than the block's own quad)
            const auto& c = corners[i];
            flat.push_back({static_cast<float>(pos[0] + static_cast<double>(c[0]) - camera.x) * kNearer, static_cast<float>(pos[1] + static_cast<double>(c[1]) - camera.y) * kNearer,
                            static_cast<float>(pos[2] + static_cast<double>(c[2]) - camera.z) * kNearer, 0.0f, 0.0f, 1.0f});
        }
        return;
#endif
        std::vector<Clip> shape, cut;
        for (const auto& c : corners) {
            const float x = static_cast<float>(pos[0] + static_cast<double>(c[0]) - camera.x), y = static_cast<float>(pos[1] + static_cast<double>(c[1]) - camera.y),
                        z = static_cast<float>(pos[2] + static_cast<double>(c[2]) - camera.z);
            Clip p{};
            for (std::size_t r = 0; r < 4; ++r) p[r] = m[r] * x + m[4 + r] * y + m[8 + r] * z + m[12 + r];
            shape.push_back(p);
        }
        for (int plane = 0; plane < 5; ++plane) {  // the near plane, then the screen's four edges
            const auto inside = [plane](const Clip& p) {
                return plane == 0 ? p[2] + p[3] - 1.0e-4f : plane == 1 ? p[3] - p[0] : plane == 2 ? p[3] + p[0] : plane == 3 ? p[3] - p[1] : p[3] + p[1];
            };
            cut.clear();
            for (std::size_t i = 0; i < shape.size(); ++i) {
                const Clip &a = shape[i], &b = shape[(i + 1) % shape.size()];
                const float da = inside(a), db = inside(b);
                if (da >= 0.0f) cut.push_back(a);
                if ((da >= 0.0f) != (db >= 0.0f)) {
                    const float t = da / (da - db);
                    Clip c{};
                    for (std::size_t k = 0; k < 4; ++k) c[k] = a[k] + (b[k] - a[k]) * t;
                    cut.push_back(c);
                }
            }
            shape.swap(cut);
            if (shape.size() < 3) return;
        }
        const auto vertex = [](const Clip& p) {
            const float depth = p[2] / p[3];  // (a five-hundredth nearer than the block's own quad)
            return entity_draw::Vertex{p[0] / p[3], p[1] / p[3], depth + (depth - 1.0f) * 0.002f, 0.0f, 0.0f, 1.0f};
        };
        for (std::size_t i = 1; i + 1 < shape.size(); ++i) flat.insert(flat.end(), {vertex(shape[0]), vertex(shape[i]), vertex(shape[i + 1])});
    };
    for (const bool gateways : {false, true}) {
        for (const PortalBlock& b : blocks) {
            const double x = camera.x - b.pos[0], y = camera.y - b.pos[1], z = camera.z - b.pos[2];
            if (b.gateway != gateways || x * x + y * y + z * z > kReach * kReach) continue;
            if (!gateways) {
                face({{{0, 0.75f, 0}, {0, 0.75f, 1}, {1, 0.75f, 1}, {1, 0.75f, 0}}}, b.pos);
                continue;
            }
            if (y > 1.0) face({{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}}, b.pos);
            if (y < 0.0) face({{{0, 0, 0}, {0, 0, 1}, {1, 0, 1}, {1, 0, 0}}}, b.pos);
            if (z < 0.0) face({{{0, 0, 0}, {0, 1, 0}, {1, 1, 0}, {1, 0, 0}}}, b.pos);
            if (z > 1.0) face({{{0, 0, 1}, {0, 1, 1}, {1, 1, 1}, {1, 0, 1}}}, b.pos);
            if (x < 0.0) face({{{0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1}}}, b.pos);
            if (x > 1.0) face({{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}}, b.pos);
        }
        if (!gateways) portalEnd = flat.size();
    }
    if (flat.empty()) return;
    ensureWeatherGl();
    WeatherGl& w = *weatherGl_;
    if (w.endSky.width() == 0) w.endSky = repeatingPicture("textures/environment/end_sky.png");
    if (w.endPortal.width() == 0) w.endPortal = repeatingPicture("textures/entity/end_portal/end_portal.png");
    // rendertype_end_portal: what each layer is multiplied by (the sky under them takes the first).
    static constexpr float kColours[16][3] = {
        {0.022087f, 0.098399f, 0.110818f}, {0.011892f, 0.095924f, 0.089485f}, {0.027636f, 0.101689f, 0.100326f}, {0.046564f, 0.109883f, 0.114838f},
        {0.064901f, 0.117696f, 0.097189f}, {0.063761f, 0.086895f, 0.123646f}, {0.084817f, 0.111994f, 0.166380f}, {0.097489f, 0.154120f, 0.091064f},
        {0.106152f, 0.131144f, 0.195191f}, {0.097721f, 0.110188f, 0.187229f}, {0.133516f, 0.138278f, 0.148582f}, {0.070006f, 0.243332f, 0.235792f},
        {0.196766f, 0.142899f, 0.214696f}, {0.047281f, 0.315338f, 0.321970f}, {0.204675f, 0.390010f, 0.302066f}, {0.080955f, 0.314821f, 0.661491f}};
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::DepthMask(gl::TRUE_);
    w.shader.use();
#ifdef __3DS__
    gl::UniformMatrix4fv(w.uProj, 1, 0, m.data());
#else
    gl::UniformMatrix4fv(w.uProj, 1, 0, Matrix4f::identity().m.data());
#endif
    gl::Uniform1i(w.uSkin, 0);
    gl::Uniform3f(w.uLight, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(w.uHurt, 0.0f);
    gl::BindVertexArray(w.vao);
    gl::BindBuffer(gl::ARRAY_BUFFER, w.vbo);
    const double gameTime = std::fmod(time, 24000.0) / 24000.0;
    for (int n = 0; n <= std::min(most, 16); ++n) {  // 0: the sky; 1 to 15, and 16 on a gateway: the stars
        layer.assign(flat.begin() + static_cast<std::ptrdiff_t>(n == 16 ? portalEnd : 0), flat.end());
        if (layer.empty()) break;
        float c = 1.0f, s = 0.0f, shiftU = 0.0f, shiftV = 0.0f, scale = 1.0f;
        if (n > 0) {
            const double turn = std::fmod((n * n * 4321.0 + n * 9.0) * 2.0, 360.0) * 3.14159265358979 / 180.0;
            c = static_cast<float>(std::cos(turn)), s = static_cast<float>(std::sin(turn));
            scale = (4.5f - static_cast<float>(n) / 4.0f) * 2.0f;
            shiftU = static_cast<float>(17.0 / n);
            shiftV = static_cast<float>(std::fmod((2.0 + n / 1.5) * gameTime * 1.5, 2.0));  // (two whole pictures: halved below)
        }
#ifdef __3DS__
        std::array<float, 16> picture{};  // (from a point's place to the place in the picture, both times its distance)
        for (std::size_t k = 0; k < 4; ++k) {
            const float q = m[4 * k + 3], px = (m[4 * k] + q) * 0.5f, py = (m[4 * k + 1] + q) * 0.5f;
            picture[4 * k] = n == 0 ? px : ((c * px - s * py) * scale + shiftU * q) * 0.5f + 0.25f * q;
            picture[4 * k + 1] = n == 0 ? py : ((s * px + c * py) * scale + shiftV * q) * 0.5f + 0.25f * q;
            picture[4 * k + 2] = q;
        }
        picture[15] = 1.0f;  // (in use)
        gl::UniformMatrix4fv(w.shader.uniform("uPicture"), 1, 0, picture.data());
#else
        for (entity_draw::Vertex& v : layer) {
            const float px = v.x * 0.5f + 0.5f, py = v.y * 0.5f + 0.5f;  // (the place on the screen, 0 to 1)
            v.u = n == 0 ? px : ((c * px - s * py) * scale + shiftU) * 0.5f + 0.25f;
            v.v = n == 0 ? py : ((s * px + c * py) * scale + shiftV) * 0.5f + 0.25f;
        }
#endif
        if (n == 1) {
            gl::Enable(gl::BLEND);
            gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ONE, gl::ONE);
            gl::DepthMask(gl::FALSE_);
        }
        (n == 0 ? w.endSky : w.endPortal).bind(0);
        const float* const colour = kColours[std::max(0, n - 1)];
        gl::Uniform3f(w.uTint, colour[0], colour[1], colour[2]);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(layer.size() * sizeof(entity_draw::Vertex)), layer.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(layer.size()));
    }
#ifdef __3DS__
    constexpr std::array<float, 16> kOff{};
    gl::UniformMatrix4fv(w.shader.uniform("uPicture"), 1, 0, kOff.data());
#endif
    gl::BindVertexArray(0);
    gl::DepthMask(gl::TRUE_);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    gl::Disable(gl::BLEND);
}

}  // namespace falcon
