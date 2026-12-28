#pragma once

#include "falcon/game/game_options.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/experience_orb.hpp"
#include "falcon/util/random_seed.hpp"

#include <array>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <memory>
#include <cstdint>
#include <optional>
#include <random>
#include <unordered_map>
#include <vector>

namespace falcon {

class Texture2D;
class BlockModels;
class WorldRenderer;
struct Camera;

// The particles the client draws: the bits of a block that was broken (ParticleEngine.destroy, TerrainParticle) and the smoke of a lit
// campfire (CampfireBlockEntity.particleTick, CampfireSmokeParticle). Everything else the game makes particles for is not drawn yet.
// A fixed pool: when it is full new particles are not made (the game keeps 16384; this many is plenty for these two kinds, and is
// what a console can afford: about 64 bytes each).
class Particles {
public:
    // One block's own particles (Block.animateTick; a block entity's tickClient calls it every tick, as GameSession does for trial spawners).
    void animateTick(const WorldRenderer& world, int x, int y, int z);
    explicit Particles(BlockModels& models);

    // A block was broken at x, y, z: 4 x 4 x 4 bits of its picture fly out.
    void blockBroken(Block block, int x, int y, int z, ParticleStatus status);
    // One bit of a block's picture at a place ("block", "block_crumble", "dust_pillar", "falling_dust"), thrown at the motion given.
    void blockBit(Block block, double x, double y, double z, double xd, double yd, double zd);
    // Any other kind (particles/<kind>.json): its pictures one after the other over its life, in a colour (white: its own) and a scale. False: no pictures.
    // ponytail: a few lines of size, life and pull a kind (kKinds), not each kind's own class.
    bool generic(const std::string& type, double x, double y, double z, double xd, double yd, double zd, std::uint32_t rgb = 0xFFFFFF, float scale = 1.0f);
    // BreakingItemParticle (an "item" particle): a quarter-wide bit of an item's particle picture (`texture`, "item/potion_overlay"), thrown at
    // (xa, ya, za) plus a little of the usual random motion, falling. Untinted, as the game draws it.
    void itemBit(const std::string& texture, double x, double y, double z, double xa, double ya, double za);
    // A wind charge burst (the explosion's GUST_EMITTER_SMALL, or _LARGE for a radius of 2 or more): an unseen seed that puts three gusts
    // round itself every few ticks (GustSeedParticle), each a still, full-bright puff of the gust pictures over 12 to 15 ticks (GustParticle).
    void gustBurst(double x, double y, double z, bool large);
    // An explosion (EXPLOSION_EMITTER when large: an unseen seed that puts six puffs within four blocks each tick for eight; else the one
    // EXPLOSION puff). FALCON_EXPLOSION_PUFFS=<n> puffs a tick instead of six (0: none), for what the screen's fill can take.
    void explosion(double x, double y, double z, bool large);
    // A potion's swirl (SpellParticle, "entity_effect"): a small see-through square in the potion's colour (0xRRGGBB) that drifts up.
    void effect(double x, double y, double z, double xd, double yd, double zd, std::uint32_t rgb);
    // One game tick (20 a second): moves every particle, lit campfires near (px, py, pz) give off smoke, and the blocks round the player
    // make their own (ClientLevel.animateTick: 667 random blocks within 16 and 667 within 32 a tick; torches, lit furnaces, lava).
    void tick(const WorldRenderer& world, double px, double py, double pz);
    // One particle of a kind by its id ("flame", "soul_fire_flame", "copper_fire_flame", "smoke", "lava", "campfire_cosy_smoke"), moving
    // at (xd, yd, zd) a tick: /particle. False for a kind not drawn here.
    bool spawn(const std::string& type, double x, double y, double z, double xd, double yd, double zd);
    // TrackingEmitter ("crit", "enchanted_hit"): a burst of them out of the box of what was struck, round its middle (x, y, z).
    void hitBurst(const char* type, double x, double y, double z, double width, double height, int tries = 48);
    // What drifts in the air of the place the player is in (a biome's ambient particle: "ash", "white_ash", "crimson_spore", "warped_spore";
    // empty: nothing) and its chance in each of the cells looked at a tick.
    void setAir(const std::string& type, double chance) {
        air_ = type;
        // The game's own thickness; FALCON_AIR=<share> sets less. It takes at most three quarters of the pool (tick), so that a basalt delta's
        // leaves room for smoke and chips: ponytail: there the Wii's pool of 1024 still shows less of it than the game.
        static const char* const share = std::getenv("FALCON_AIR");
        airChance_ = type.empty() ? 0.0 : share != nullptr ? chance * std::atof(share) : chance;
    }
    void setSkyDark(float steps) { fireflySky_ = steps; }
    // A firework rocket went off (FireworkParticles.Starter): one explosion every other tick, its bang at the first (large_blast for a
    // large ball; the far ones past 16 blocks), sparks in its shape and colours, a flash, and the twinkle's crackle at the end.
    struct FireworkExplosion {
        enum class Shape : std::uint8_t { SmallBall, LargeBall, Star, Creeper, Burst } shape = Shape::SmallBall;
        std::vector<std::uint32_t> colors, fadeColors;  // 0xRRGGBB
        bool trail = false, twinkle = false;
    };
    void fireworks(double x, double y, double z, double xd, double yd, double zd, std::vector<FireworkExplosion> explosions);
    // The sounds those blocks make now and then (a furnace's crackle, lava's pops): set by the session.
    std::function<void(const char* event, double x, double y, double z, float volume, float pitch)> playSound;
    // Draws them (after the world, before the hand). `partialTick` is how far the frame is into the next tick.
    void render(WorldRenderer& world, const Camera& camera, double partialTick);
    // Draws the experience orbs (ExperienceOrbRenderer): a small square facing the camera, its picture by the orb's size, its colour
    // cycling between green and yellow, a little brighter than the light where it is.
    void renderOrbs(WorldRenderer& world, const Camera& camera, double partialTick, const std::vector<ExperienceOrb>& orbs);
    // The rain and snow round the camera (WeatherEffectRenderer): a column of falling streaks or flakes from `lower` to `upper` in each open
    // column, as many as the rain level says; and the lightning bolts (a jagged white line up from where each struck).
    void reloadPictures() { weatherGl_.reset(); }  // other resource packs are on: the rain, clouds, beams and so on are read again

    struct WeatherColumn {
        int x, z, lower, upper;
        bool snow;
        std::uint8_t sky, block;  // the light where it falls
    };
    struct BoltDraw {
        double x, y, z;
        std::uint64_t seed;
    };
    void renderWeather(WorldRenderer& world, const Camera& camera, double partialTick, const std::vector<WeatherColumn>& columns, float rain, long long ticks,
                       const std::vector<BoltDraw>& bolts, float gamma);
    // The clouds (CloudRenderer): environment/clouds.png over the sky, a texel to a 12 x 12 cell, drifting west 0.03 blocks a tick, at
    // `height`; `fancy` 4-block boxes, else flat. `color` rgba (the day's and the weather's cloud colour), `rangeChunks` the Cloud Distance.
    void renderClouds(WorldRenderer& world, const Camera& camera, double partialTick, long long ticks, bool fancy, int rangeChunks,
                      const std::array<float, 4>& color, float height, const std::array<float, 3>& fogColor);
    // The world border's walls (WorldBorderRenderer) when the camera is within `renderDistance` blocks of one; `rgb` its state's colour
    // (0x20A0FF still, 0x40FF80 growing, 0xFF3030 shrinking), `millis` the clock for its scroll.
    struct BorderDraw {
        double minX, maxX, minZ, maxZ, renderDistance;
        std::uint32_t rgb;
        long long millis;
    };
    void renderBorder(WorldRenderer& world, const Camera& camera, const BorderDraw& border);
    // A guardian's beam (GuardianRenderer): from its eye to its target, `charge` 0..1 through the attack, `time` the game time with the part tick.
    struct Beam {
        std::array<double, 3> from, to;
        float charge;
        double time;
        bool crystal = false;  // an end crystal's beam to the dragon (from the dragon to the crystal) instead of a guardian's
    };
    void renderBeams(WorldRenderer& world, const Camera& camera, const std::vector<Beam>& beams);
    // The round shadows under things (ShadowFeatureRenderer): `at` the feet, `radius` in blocks. `darkSteps` the levels of sky light the night
    // takes away, `ambient` the dimension's own light.
    struct Shadow {
        std::array<double, 3> at;
        float radius, strength;
    };
    void renderShadows(WorldRenderer& world, const Camera& camera, const std::vector<Shadow>& shadows, float darkSteps, float ambient);
    // Beacons' beams (BeaconRenderer): `base` the beacon block's corner, `time` the game time with the frame's part of a tick.
    // A stretch of a beam in one colour (BeaconBlockEntity.tick); `rgb` is 0xRRGGBB, `height` in blocks.
    struct BeaconSegment {
        std::uint32_t rgb;
        int height;
    };
    struct BeaconBeam {
        std::array<int, 3> base;
        double time;
        std::vector<BeaconSegment> segments;  // empty: one white stretch
        // An End gateway's (TheEndGatewayRenderer): `reach` blocks up and down from its block, thinner, its own picture stretched by `scale`; 0: a beacon's.
        int reach = 0;
        float scale = 1.0f;
    };
    // BeaconBlockEntity.tick: `column[0]` is the beacon's own block, then each block above it: its beam colour (the beacon, stained glass
    // or pane), or nullopt for any other block that light passes. Returns the stretches from the bottom up.
    [[nodiscard]] static std::vector<BeaconSegment> beaconBeamSegments(const std::vector<std::optional<std::uint32_t>>& column);
    // The rays out of the dying dragon (EnderDragonRenderer.renderRays): `progress` 0 to 1 over its death.
    void renderDragonRays(WorldRenderer& world, const Camera& camera, const std::array<double, 3>& at, float progress);
    // The End portals and gateways near the camera (AbstractEndPortalRenderer): layers of stars, each fixed to the screen, over the End's sky, seen
    // through the blocks' faces as through a window. `time` in ticks.
    struct PortalBlock {
        std::array<int, 3> pos;
        bool gateway;
    };
    void renderEndPortals(WorldRenderer& world, const Camera& camera, const std::vector<PortalBlock>& blocks, double time);
    void renderBeaconBeams(WorldRenderer& world, const Camera& camera, const std::vector<BeaconBeam>& beams);
    // The wind round active conduits (ConduitRenderer): a box a block wide of it, turned another way every 66 ticks, and a smaller one inside.
    void renderConduitWind(WorldRenderer& world, const Camera& camera, const std::vector<std::array<int, 3>>& conduits, long long ticks);
    // The leads (LeashFeatureRenderer): a sagging brown cord from `from` (the mob) to `to` (the holder) in 24 pieces, a little darker every
    // other piece.
    struct Rope {
        std::array<double, 3> from, to;
        // The height of the cord above `from` at t (0 to 1 along it) for a lead's height difference `dy`: the game's slack curve (a lead
        // is always slack here; a quad lead is straight, and Falcon has none). Zero at t = 0, `dy` at t = 1.
        [[nodiscard]] static double drop(double dy, double t) { return dy > 0.0 ? dy * t * t : dy - dy * (1.0 - t) * (1.0 - t); }
    };
    void renderLeashes(WorldRenderer& world, const Camera& camera, const std::vector<Rope>& ropes);
    // The fishing bobber (FishingHookRenderer: its picture facing the camera, half a block across) where the hook is this tick, `was` last tick;
    // it goes when it is not given again.
    void bobber(const std::array<double, 3>& was, const std::array<double, 3>& at);
    [[nodiscard]] std::size_t count() const { return live_.size(); }
    void clear() {
        live_.clear();
        starters_.clear();
    }

    // The pool (a large firework ball alone is ~400 sparks, twice that with a trail); FALCON_LOW_MEM keeps it smaller.
    const std::size_t kMaxParticles = std::getenv("FALCON_LOW_MEM") != nullptr ? 1024 : 4096;

private:
    struct Particle {
        double x, y, z, xo, yo, zo, xd, yd, zd;
        float size;            // half the width of its square, in blocks
        float gravity;         // per tick, times 0.04 (terrain) or a fixed tiny pull (smoke)
        int age, lifetime;     // ticks
        std::uint16_t layer;   // block texture array layer
        std::uint8_t uo, vo;   // terrain bits: which quarter of the picture, 0..3 across and down (smoke: the whole picture, 255)
        std::array<std::uint8_t, 3> rgb;
        bool smoke;
        bool onGround;
        bool spell = false;  // (drawn with the smoke, without its slow fade)
        // The ambient kinds (drawn with the smoke, whole pictures): FlameParticle (bright, shrinking to half), SmokeParticle (dark, rising,
        // its picture by age), LavaParticle (bright, falling, shrinking, leaving smoke).
        enum class Kind : std::uint8_t { Other, Flame, AshSmoke, Lava, Heart, Wake, Splash, Bubble, Bobber, Spark, Flash, Drip, Portal, Suspended, GustSeed, Gust, BoomSeed, Boom, Crit, Sweep, Leaf, Letter, Firefly, Sheet } kind = Kind::Other;
        // Drip: 0 hanging, 1 falling, 2 landed (`lands`: a falling one lands, else it is gone on the ground; `cooling`: lava's hanging drop darkens).
        // Portal: where it homes in to (sx, sy, sz) and its full size. GustSeed: its delay between bursts (phase) and scale (baseSize).
        std::uint8_t phase = 0;
        bool lands = false, cooling = false;
        float baseSize = 0.0f;
        double sx = 0.0, sy = 0.0, sz = 0.0;
        // FireworkParticles.SparkParticle: the colour it fades to (after half its life), another spark left behind every other tick while
        // young, blinking in its last two thirds.
        std::array<std::uint8_t, 3> fade{};
        bool hasFade = false, trail = false, twinkle = false;
    };
    struct Starter {
        double x, y, z, xd, yd, zd;
        std::vector<FireworkExplosion> explosions;
        int life = 0, lifetime = 0;
        bool twinkle = false;
    };
    std::vector<Starter> starters_;
    std::array<std::uint16_t, 8> sparkLayers_{};
    std::uint16_t flashLayer_ = 0;
    void tickStarter(Starter& s, double px, double py, double pz);
    void addSpark(double x, double y, double z, double xd, double yd, double zd, const FireworkExplosion* from);
    void addFlame(double x, double y, double z, std::uint16_t layer);
    void addAshSmoke(double x, double y, double z, double xa, double ya, double za);
    void addLava(double x, double y, double z);
    void addCrit(double x, double y, double z, double xa, double ya, double za, std::uint16_t layer, std::array<double, 3> tint);
    void addLeaf(const std::string& leaves, double x, double y, double z, std::array<std::uint8_t, 3> rgb);
    void addLetter(double x, double y, double z, double xd, double yd, double zd);
    struct Sheet {
        std::vector<std::uint16_t> layers;
        int traits = 0;
    };
    std::vector<Sheet> sheets_;  // (Kind::Sheet: `phase` is its place here)
    std::unordered_map<std::string, int> sheetOf_;
    std::string air_;
    float fireflySky_ = 0.0f;  // how much of the sky's light the time of day takes away (setSkyDark)
    double airChance_ = 0.0;
    void addHeart(double x, double y, double z, std::uint16_t layer);
    // A plain sprite particle (dust, portal, end rod glitter, spores, drips): its picture, colour, size, life and pull, drawn whole.
    void addSprite(double x, double y, double z, double xd, double yd, double zd, std::uint16_t layer, std::uint32_t rgb, float size, int lifetime, float gravity);
    std::uint16_t dripHangLayer_ = 0, dripFallLayer_ = 0, dripLandLayer_ = 0, glitterLayer_ = 0;
    void addDrip(double x, double y, double z, bool hanging, std::uint32_t rgb, bool lands, bool cooling, float fallGravity);
    void addPortal(double x, double y, double z, double xd, double yd, double zd);
    void addSporeAir(double x, double y, double z);
    std::uint16_t glintLayer_ = 0;  // (composter: particle/glint)
    void addWater(Particle::Kind kind, double x, double y, double z, double xa, double ya, double za);
    std::array<std::uint16_t, 4> splashLayers_{};
    std::uint16_t bubbleLayer_ = 0, bobberLayer_ = 0;
    std::array<std::uint16_t, 8> genericLayers_{};  // particle/generic_0..7
    std::uint16_t flameLayer_ = 0, soulFlameLayer_ = 0, copperFlameLayer_ = 0, lavaLayer_ = 0, heartLayer_ = 0, angryLayer_ = 0;
    bool ambientLoaded_ = false;
    void loadAmbient();
    [[nodiscard]] std::uint16_t particleLayerOf(Block block, std::array<std::uint8_t, 3>& rgb, int x, int y, int z);
    [[nodiscard]] bool solid(const WorldRenderer& world, double x, double y, double z) const;
    void move(const WorldRenderer& world, Particle& p);
    void addSmoke(double x, double y, double z);
    // 0 to 1 from one 24-bit draw (the 53-bit double of uniform_real_distribution takes two, slowly on a Wii: only looks depend on it).
    [[nodiscard]] double random() { return static_cast<double>(rng_() >> 8) * (1.0 / 16777216.0); }
    // Whether animateTick can ever do anything for a state (worked out once a state: 0 not yet, 1 never, 2 maybe).
    std::vector<std::uint8_t> animates_;
    [[nodiscard]] bool mayAnimate(Block b);

    BlockModels& models_;
    struct WeatherGl;                      // the rain and snow pictures and the entity shader that draws them (made the first time)
    std::shared_ptr<WeatherGl> weatherGl_;
    void ensureWeatherGl();
    [[nodiscard]] Texture2D repeatingPicture(const char* path);
    std::vector<Particle> live_;
    struct Random {  // (xorshift: 8000 numbers a tick, for which the Mersenne twister took ~4% of the Wii's main thread)
        using result_type = std::uint32_t;
        std::uint32_t state;
        static constexpr result_type min() { return 1; }
        static constexpr result_type max() { return 0xFFFFFFFFu; }
        result_type operator()() { return state ^= state << 13, state ^= state >> 17, state ^= state << 5; }
    };
    Random rng_{static_cast<std::uint32_t>(randomSeed()) | 1u};
    struct LayerTint {
        std::uint16_t layer;
        int tintIndex;
    };
    std::unordered_map<std::uint16_t, LayerTint> layerOf_;  // per block state
    std::array<std::uint16_t, 12> smokeLayers_{};
    std::array<std::uint16_t, 8> effectLayers_{};
    bool effectLoaded_ = false;
    std::array<std::uint16_t, 12> gustLayers_{};  // particle/gust_0..11 (read with the first burst)
    bool gustLoaded_ = false;
    void addGust(double x, double y, double z);
    std::array<std::uint16_t, 16> boomLayers_{};  // particle/explosion_0..15 (read with the first explosion)
    bool boomLoaded_ = false;
    void addBoom(double x, double y, double z, float size);
    bool smokeLoaded_ = false;
    std::array<std::uint16_t, 11> orbLayers_{};
    std::uint16_t whiteLayer_ = 0;
    bool whiteLoaded_ = false;
    bool orbsLoaded_ = false;
    std::vector<std::array<int, 3>> campfires_;  // the lit campfires near the player, found every second
    int tickCount_ = 0;
};

}  // namespace falcon
