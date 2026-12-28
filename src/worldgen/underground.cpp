#include "falcon/util/packed_key_hash.hpp"
#include "falcon/worldgen/underground.hpp"
#include "falcon/util/console.hpp"

#include "falcon/assets/data_packs.hpp"
#include "falcon/util/log.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/json_tree.hpp"
#include "falcon/worldgen/java_math.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/random.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <string>

namespace falcon::worldgen {

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr int kSeaLevel = 63;
constexpr int kMaxY = 319;  // (the old ore blobs)
constexpr int kTunnelRange = (4 * 2 - 1) * 16;  // CaveWorldCarver: the longest tunnel, 112 blocks

// WorldgenRandom.setLargeFeatureSeed.
void setLargeFeatureSeed(LegacyRandomSource& random, std::int64_t seed, int chunkX, int chunkZ) {
    random.setSeed(seed);
    const std::uint64_t a = static_cast<std::uint64_t>(random.nextLong());
    const std::uint64_t b = static_cast<std::uint64_t>(random.nextLong());
    random.setSeed(static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>(chunkX)) * a ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(chunkZ)) * b ^
                                              static_cast<std::uint64_t>(seed)));
}

// UniformFloat.sample.
float uniformFloat(RandomSource& r, float min, float max) { return r.nextFloat() * (max - min) + min; }
// (a - b) * c with the draws in the order Java makes them.
float wobble(RandomSource& r, float scale) {
    const float a = r.nextFloat();
    const float b = r.nextFloat();
    const float c = r.nextFloat();
    return (a - b) * c * scale;
}

// The number providers the carvers' files use (FloatProvider, IntProvider, HeightProvider), with the game's draws.
struct FloatValue {
    enum class Kind { Constant, Uniform, Trapezoid, ClampedNormal } kind = Kind::Constant;
    float a = 0.0f, b = 0.0f, c = 0.0f, d = 0.0f;
    [[nodiscard]] float sample(RandomSource& r) const {
        switch (kind) {
            case Kind::Constant: return a;
            case Kind::Uniform: return r.nextFloat() * (b - a) + a;
            case Kind::Trapezoid: {  // a..b, plateau c
                const float range = b - a, side = (range - c) / 2.0f;
                const float first = r.nextFloat() * (range - side);
                return a + first + r.nextFloat() * side;
            }
            case Kind::ClampedNormal: {  // mean a, deviation b, c..d (MarsagliaPolarGaussian's first of two)
                double u, v, q;
                do {
                    u = 2.0 * r.nextDouble() - 1.0;
                    v = 2.0 * r.nextDouble() - 1.0;
                    q = u * u + v * v;
                } while (q >= 1.0 || q == 0.0);
                return std::clamp(a + static_cast<float>(u * std::sqrt(-2.0 * std::log(q) / q)) * b, c, d);
            }
        }
        return a;
    }
};

float numberOf(const JsonValue& js, const char* key, float fallback) {
    float f = fallback;
    if (const JsonValue* v = js.find(key)) (void)v->toFloat(f);
    return f;
}
std::string typeName(const JsonValue& js) {
    const JsonValue* t = js.find("type");
    if (t == nullptr) return {};
    return t->text.rfind("minecraft:", 0) == 0 ? t->text.substr(10) : t->text;
}

FloatValue floatValue(const JsonValue* v, float fallback) {
    FloatValue p;
    p.a = fallback;
    if (v == nullptr) return p;
    if (v->isNumber()) {
        (void)v->toFloat(p.a);
        return p;
    }
    const std::string type = typeName(*v);
    if (type == "uniform") {
        p = {FloatValue::Kind::Uniform, numberOf(*v, "min_inclusive", 0), numberOf(*v, "max_exclusive", 0)};
    } else if (type == "trapezoid") {
        p = {FloatValue::Kind::Trapezoid, numberOf(*v, "min", 0), numberOf(*v, "max", 0), numberOf(*v, "plateau", 0)};
    } else if (type == "clamped_normal") {
        p = {FloatValue::Kind::ClampedNormal, numberOf(*v, "mean", 0), numberOf(*v, "deviation", 0), numberOf(*v, "min", 0), numberOf(*v, "max", 0)};
    } else {
        p.a = numberOf(*v, "value", fallback);
    }
    return p;
}

// count: an int, or uniform / biased_to_bottom / very_biased_to_bottom.
struct CountValue {
    int kind = 0, lo = 0, hi = 0;
    [[nodiscard]] int sample(RandomSource& r) const {
        if (kind == 0 || hi < lo) return lo;
        const int n = hi - lo + 1;
        if (kind == 1) return lo + r.nextInt(n);
        if (kind == 2) return lo + r.nextInt(r.nextInt(n) + 1);
        return lo + r.nextInt(r.nextInt(r.nextInt(n) + 1) + 1);
    }
};
CountValue countValue(const JsonValue* v) {
    CountValue p;
    if (v == nullptr) return p;
    if (v->isNumber()) {
        (void)v->toInt(p.lo);
        return p;
    }
    const std::string type = typeName(*v);
    p.kind = type == "uniform" ? 1 : type == "biased_to_bottom" ? 2 : type == "very_biased_to_bottom" ? 3 : 0;
    p.lo = static_cast<int>(numberOf(*v, p.kind == 0 ? "value" : "min_inclusive", 0));
    p.hi = static_cast<int>(numberOf(*v, "max_inclusive", 0));
    return p;
}

// HeightProvider, its anchors against the generator's own range.
struct HeightValue {
    int kind = 0;  // 0 constant, 1 uniform, 2 trapezoid, 3 biased to bottom, 4 very biased to bottom
    int lo = 0, hi = 0, plateau = 0;  // (plateau: the biased ones' "inner")
    [[nodiscard]] int sample(RandomSource& r) const {
        const auto between = [&r](int a, int b) { return a >= b ? a : r.nextIntBetweenInclusive(a, b); };
        if (kind == 0 || lo > hi) return lo;
        if (kind >= 3) {
            if (hi - lo - plateau + 1 <= 0) return lo;
            if (kind == 3) {
                const int first = r.nextInt(hi - lo - plateau + 1);
                return r.nextInt(first + plateau) + lo;
            }
            const int first = between(lo + plateau, hi);
            const int second = between(lo, first - 1);
            return between(lo, second - 1 + plateau);
        }
        const int range = hi - lo;
        if (kind == 1 || plateau >= range) return r.nextIntBetweenInclusive(lo, hi);
        const int side = (range - plateau) / 2;
        const int first = r.nextIntBetweenInclusive(0, range - side);
        return lo + first + r.nextIntBetweenInclusive(0, side);
    }
};
HeightValue heightValue(const JsonValue* v, int minY, int height) {
    const auto anchor = [&](const JsonValue* a) {
        if (a == nullptr) return 0;
        if (a->find("above_bottom")) return minY + static_cast<int>(numberOf(*a, "above_bottom", 0));
        if (a->find("below_top")) return minY + height - 1 - static_cast<int>(numberOf(*a, "below_top", 0));
        return static_cast<int>(numberOf(*a, "absolute", 0));
    };
    HeightValue h;
    if (v == nullptr) return h;
    const std::string type = typeName(*v);
    if (type.empty()) {
        h.lo = anchor(v);
        return h;
    }
    h.lo = anchor(v->find("min_inclusive"));
    h.hi = anchor(v->find("max_inclusive"));
    h.kind = type == "uniform" ? 1 : type == "trapezoid" ? 2 : type == "biased_to_bottom" ? 3 : type == "very_biased_to_bottom" ? 4 : 0;
    h.plateau = static_cast<int>(h.kind == 2 ? numberOf(*v, "plateau", 0) : numberOf(*v, "inner", 1));
    return h;
}

// A small generator for the ore veins: each vein has its own, so any chunk can work out any vein it needs without playing the others first.
struct VeinRandom {
    std::uint64_t s;
    explicit VeinRandom(std::uint64_t seed) : s(seed) {}
    std::uint64_t next() {
        s += 0x9E3779B97F4A7C15ULL;
        std::uint64_t z = s;
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }
    int nextInt(int bound) { return static_cast<int>(next() % static_cast<std::uint64_t>(bound)); }
    float nextFloat() { return static_cast<float>(next() >> 40) * 5.9604645E-8f; }
    double nextDouble() { return static_cast<double>(next() >> 11) * 1.1102230246251565E-16; }
};
std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
    a ^= b + 0x9E3779B97F4A7C15ULL + (a << 6) + (a >> 2);
    a = (a ^ (a >> 30)) * 0xBF58476D1CE4E5B9ULL;
    return a ^ (a >> 27);
}

}  // namespace

struct Underground::Carver {
    bool canyon = false;
    float probability = 0.0f;
    HeightValue y;
    FloatValue thickness;
    // cave
    CountValue count;
    FloatValue horizontal, vertical, startVertical, floorLevel, roomVertical;
    bool weirdThickness = false;
    // canyon
    FloatValue rotation, distance, yScale, horizontalFactor;
    int widthSmoothness = 1;
    float verticalDefault = 1.0f, verticalCentre = 0.0f;
};

struct Underground::Config {
    std::vector<Carver> carvers;
    std::vector<std::vector<int>> lists;  // the carvers of a biome, as indices into carvers (-1: one that could not be read; it keeps its place)
    std::vector<std::uint8_t> ofBiome;    // by biome id: an index into lists
    int only = -1;                        // >= 0: every biome the world has uses this list, so none is looked up
    const OverworldGenerator* generator = nullptr;
    int minY = 0, height = 0;             // the generator's range
};

void Underground::load(const OverworldGenerator& generator) const {
    auto config = std::make_shared<Config>();
    config->generator = &generator;
    config->minY = generator.router().settings().minY;
    config->height = std::min(generator.router().settings().height, kHeight);
    std::vector<std::string> names;
    const auto carverOf = [&](const std::string& name) -> int {
        const auto found = std::find(names.begin(), names.end(), name);
        if (found != names.end()) return static_cast<int>(found - names.begin());
        JsonValue js;
        std::string error;
        const std::string_view file = name.rfind("minecraft:", 0) == 0 ? std::string_view(name).substr(10) : std::string_view(name);
        if (!parseJsonFile(datapacks::in(generator.worldgenDir() / "carver", file), js, error)) {
            falcon::log::line("carver %s: %s\n", name.c_str(), error.c_str());
            return -1;
        }
        Carver c;
        const std::string type = typeName(js);
        c.canyon = type == "canyon";
        c.probability = type == "cave" || c.canyon ? numberOf(js, "probability", 0) : 0.0f;  // (a type this does not know cuts nothing)
        c.y = heightValue(js.find("y"), generator.router().settings().fullMinY, generator.router().settings().fullHeight);
        if (!c.canyon) {
            c.count = countValue(js.find("count"));
            c.thickness = floatValue(js.find("thickness"), 0);
            const JsonValue* weird = js.find("weird_thickness_bias");
            c.weirdThickness = weird != nullptr && weird->boolean;
            c.horizontal = floatValue(js.find("horizontal_radius_multiplier"), 1);
            c.vertical = floatValue(js.find("vertical_radius_multiplier"), 1);
            c.startVertical = floatValue(js.find("start_vertical_radius_multiplier"), 1);
            c.roomVertical = floatValue(js.find("room_vertical_radius_multiplier"), 1);
            c.floorLevel = floatValue(js.find("floor_level"), 0);
        } else {
            c.rotation = floatValue(js.find("vertical_rotation"), 0);
            const JsonValue empty;
            const JsonValue* found2 = js.find("shape");
            const JsonValue& shape = found2 != nullptr ? *found2 : empty;
            c.distance = floatValue(shape.find("distance_factor"), 1);
            c.thickness = floatValue(shape.find("thickness"), 0);
            c.yScale = floatValue(shape.find("y_scale"), 1);
            c.horizontalFactor = floatValue(shape.find("horizontal_radius_factor"), 1);
            c.widthSmoothness = std::max(1, static_cast<int>(numberOf(shape, "width_smoothness", 1)));
            c.verticalDefault = numberOf(shape, "vertical_radius_default_factor", 1);
            c.verticalCentre = numberOf(shape, "vertical_radius_center_factor", 0);
        }
        names.push_back(name);
        config->carvers.push_back(c);
        return static_cast<int>(names.size()) - 1;
    };
    const BiomeRegistry& biomes = generator.biomes();
    std::vector<std::vector<std::string>> named;
    config->ofBiome.assign(biomes.size(), 0);
    for (const BiomeId id : generator.biomeSource().possibleBiomes()) {
        const std::vector<std::string>& list = biomes.info(id).carvers;
        auto found = std::find(named.begin(), named.end(), list);
        if (found == named.end()) {
            named.push_back(list);
            config->lists.emplace_back();
            for (const std::string& name : list) config->lists.back().push_back(carverOf(name));
            found = named.end() - 1;
        }
        config->ofBiome[id] = static_cast<std::uint8_t>(found - named.begin());
    }
    if (config->lists.size() == 1) config->only = 0;
    config_ = std::move(config);
}

struct Underground::Context {
    std::vector<Block>& blocks;
    int minX, minZ;                       // the chunk's corner
    [[nodiscard]] static std::size_t index(int lx, int y, int lz) { return static_cast<std::size_t>(y - kMinY) + static_cast<std::size_t>(kHeight) * static_cast<std::size_t>(lx + 16 * lz); }
};

// ---------------------------------------------------------------------------------------------------------------
// Carvers

// What the carvers of one chunk do, worked out once. A cave's tunnels and rooms start from a seed that depends on the chunk they start in and on nothing else, so every chunk
// that replays them (the 17 x 17 chunks round it do) gets the same walk; only whether a step of a walk reaches the chunk being made depends on that chunk. So the walks are made
// here, once per starting chunk, and each chunk keeps the steps that reach it (carve below) exactly as the game's loops would have.
struct Underground::SourcePlan {
    struct Shape {
        double x, y, z, hr, vr;
    };
    struct Step : Shape {
        int j;  // the step's number in its tunnel (canReach looks at how far the tunnel has come)
    };
    struct Tunnel {
        int distance = 0;
        float thickness = 0.0f;
        std::vector<Step> steps;       // the steps that carve, in order (a step the walk skips is not here)
        std::vector<Tunnel> children;  // the two branches after a split (the walk of this tunnel ends there), or none
    };
    struct Cave {
        double floorLevel = 0.0;
        bool hasRoom = false;
        Shape room{};
        std::vector<Tunnel> tunnels;
    };
    struct Canyon {
        int distance = 0;
        float thickness = 0.0f;
        std::vector<Step> steps;
        std::vector<float> widthFactors;  // (one a layer of the world)
    };
    std::vector<Cave> caves;
    std::vector<Canyon> canyons;  // (few plans have one)
};

// The plans of the chunks that were asked for lately, shared by the threads that make chunks. The oldest are dropped when a part is full; a dropped one is only made again.
class Underground::PlanCache {
public:
    std::shared_ptr<const SourcePlan> find(std::uint64_t key) {
        Shard& s = shardOf(key);
        std::lock_guard<std::mutex> lock(s.mutex);
        const auto it = s.map.find(key);
        return it == s.map.end() ? nullptr : it->second;
    }
    void put(std::uint64_t key, std::shared_ptr<const SourcePlan> plan) {
        Shard& s = shardOf(key);
        std::lock_guard<std::mutex> lock(s.mutex);
        if (!s.map.emplace(key, std::move(plan)).second) return;  // another thread made it first
        s.order.push_back(key);
        while (s.order.size() > kPerShard) {
            s.map.erase(s.order.front());
            s.order.pop_front();
        }
    }

    void clear() {
        for (Shard& s : shards_) {
            std::lock_guard<std::mutex> lock(s.mutex);
            s.map.clear();
            s.order.clear();
            s.order.shrink_to_fit();
        }
    }

private:
    static constexpr std::size_t kShards = 16;
#ifdef FALCON_CONSOLE
    static constexpr std::size_t kPerShard = 32;  // 512 (~1.3 MB): what is being made at render distance 3 with the carvers' reach of 8 (6144 would be ~20 MB)
#else
    static constexpr std::size_t kPerShard = 384;  // 6144 chunks' plans: more than the area the workers are making chunks in at any time
#endif
    struct Shard {
        std::mutex mutex;
        std::unordered_map<std::uint64_t, std::shared_ptr<const SourcePlan>, PackedKeyHash> map;
        std::deque<std::uint64_t> order;
    };
    Shard& shardOf(std::uint64_t key) { return shards_[static_cast<std::size_t>((key * 0x9E3779B97F4A7C15ULL) >> 60) % kShards]; }
    std::array<Shard, kShards> shards_;
};

void Underground::forgetPlans() const { plans_->clear(); }

std::shared_ptr<const Underground::SourcePlan> Underground::planFor(int sourceX, int sourceZ) const {
    const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sourceX)) << 32) | static_cast<std::uint32_t>(sourceZ);
    if (std::shared_ptr<const SourcePlan> cached = plans_->find(key)) return cached;
    std::shared_ptr<const SourcePlan> plan = makePlan(sourceX, sourceZ);
    plans_->put(key, plan);
    return plan;
}

// The walks of CaveWorldCarver and CanyonWorldCarver from one chunk, written down (see SourcePlan): the game's random draws, in the game's order.
std::shared_ptr<const Underground::SourcePlan> Underground::makePlan(int sourceX, int sourceZ) const {
    using Plan = SourcePlan;
    auto plan = std::make_shared<Plan>();
    LegacyRandomSource random(0);

    // CaveWorldCarver.createTunnel: a random walk that carves an ellipsoid at most steps, and may split in two once.
    std::function<void(Plan::Tunnel&, std::int64_t, double, double, double, double, double, float, float, float, int, int, double)> tunnel;
    tunnel = [&](Plan::Tunnel& out, std::int64_t tunnelSeed, double x, double y, double z, double hMul, double vMul, float thickness, float yaw, float pitch, int step, int distance,
                 double yScale) {
        out.distance = distance;
        out.thickness = thickness;
        LegacyRandomSource r(tunnelSeed);
        const int splitAt = r.nextInt(distance / 2) + distance / 4;
        const bool steep = r.nextInt(6) == 0;
        float f = 0.0f, g = 0.0f;
        for (int j = step; j < distance; ++j) {
            const double d = 1.5 + static_cast<double>(mthSin(static_cast<float>(j) * kPi / static_cast<float>(distance)) * thickness);
            const double e = d * yScale;
            const float h = mthCos(pitch);
            x += static_cast<double>(mthCos(yaw) * h);
            y += static_cast<double>(mthSin(pitch));
            z += static_cast<double>(mthSin(yaw) * h);
            pitch *= steep ? 0.92f : 0.7f;
            pitch += g * 0.1f;
            yaw += f * 0.1f;
            g *= 0.9f;
            f *= 0.75f;
            g += wobble(r, 2.0f);
            f += wobble(r, 4.0f);
            if (j == splitAt && thickness > 1.0f) {
                // The branches have generators of their own, so both can be drawn for now; they are walked after this tunnel's steps, as in the game.
                const std::int64_t seedA = r.nextLong();
                const float thicknessA = r.nextFloat() * 0.5f + 0.5f;
                const std::int64_t seedB = r.nextLong();
                const float thicknessB = r.nextFloat() * 0.5f + 0.5f;
                out.children.resize(2);
                tunnel(out.children[0], seedA, x, y, z, hMul, vMul, thicknessA, yaw - kPi / 2.0f, pitch / 3.0f, j, distance, 1.0);
                tunnel(out.children[1], seedB, x, y, z, hMul, vMul, thicknessB, yaw + kPi / 2.0f, pitch / 3.0f, j, distance, 1.0);
                out.steps.shrink_to_fit();
                return;
            }
            if (r.nextInt(4) == 0) continue;
            out.steps.push_back({{x, y, z, d * hMul, e * vMul}, j});
        }
        out.steps.shrink_to_fit();  // (the plans are kept: the room doubling left is a third of them)
    };

    // The carvers of the biome at this chunk's corner (NoiseBasedChunkGenerator.applyCarvers), each with a seed of its own by its place in the list.
    const Config& config = *config_;
    const int list = config.only >= 0 ? config.only : config.ofBiome[config.generator->biomeSource().noiseBiome(sourceX * 4, 0, sourceZ * 4)];
    if (list >= static_cast<int>(config.lists.size())) return plan;
    const std::vector<int>& carvers = config.lists[static_cast<std::size_t>(list)];
    for (std::size_t index = 0; index < carvers.size(); ++index) {
        if (carvers[index] < 0) continue;
        const Carver& carver = config.carvers[static_cast<std::size_t>(carvers[index])];
        setLargeFeatureSeed(random, seed_ + static_cast<std::int64_t>(index), sourceX, sourceZ);
        if (!(random.nextFloat() <= carver.probability)) continue;
        if (!carver.canyon) {
            const int count = carver.count.sample(random);
            for (int k = 0; k < count; ++k) {
                Plan::Cave cave;
                const double x = sourceX * 16 + random.nextInt(16);
                const double y = static_cast<double>(carver.y.sample(random));
                const double z = sourceZ * 16 + random.nextInt(16);
                const double hMul = carver.horizontal.sample(random);
                const double vMul = carver.vertical.sample(random);
                const double startVertical = carver.startVertical.sample(random);
                cave.floorLevel = carver.floorLevel.sample(random);
                int tunnels = 1;
                if (random.nextInt(4) == 0) {  // a round room first, then a few more tunnels
                    const double roomVertical = carver.roomVertical.sample(random);
                    const float roomRadius = 1.0f + random.nextFloat() * 6.0f;
                    const double d = 1.5 + static_cast<double>(mthSin(1.5707963705062866f) * roomRadius);
                    cave.hasRoom = true;
                    cave.room = {x + 1.0, y, z, d, d * roomVertical};
                    tunnels += random.nextInt(4);
                }
                cave.tunnels.resize(static_cast<std::size_t>(tunnels));
                for (int p = 0; p < tunnels; ++p) {
                    const float yaw = random.nextFloat() * (kPi * 2.0f);
                    const float pitch = (random.nextFloat() - 0.5f) / 4.0f;
                    float thickness = carver.thickness.sample(random);
                    if (carver.weirdThickness && random.nextInt(10) == 0) {  // one tunnel in ten is much fatter
                        const float a = random.nextFloat();
                        const float b = random.nextFloat();
                        thickness *= a * b * 3.0f + 1.0f;
                    }
                    const int distance = kTunnelRange - random.nextInt(kTunnelRange / 4);
                    const std::int64_t tunnelSeed = random.nextLong();
                    tunnel(cave.tunnels[static_cast<std::size_t>(p)], tunnelSeed, x, y, z, hMul, vMul, thickness, yaw, pitch, 0, distance, startVertical);
                }
                plan->caves.push_back(std::move(cave));
            }
            continue;
        }
        // CanyonWorldCarver: one long, tall, narrow cut with its walls of uneven width.
        const double x = sourceX * 16 + random.nextInt(16);
        const double y = static_cast<double>(carver.y.sample(random));
        const double z = sourceZ * 16 + random.nextInt(16);
        const float yaw = random.nextFloat() * (kPi * 2.0f);
        const float pitch0 = carver.rotation.sample(random);
        const double yScale = carver.yScale.sample(random);
        const float thickness = carver.thickness.sample(random);
        const int distance = static_cast<int>(static_cast<float>(kTunnelRange) * carver.distance.sample(random));
        const std::int64_t canyonSeed = random.nextLong();
        LegacyRandomSource r(canyonSeed);
        Plan::Canyon canyon;
        // initWidthFactors: the squared width of each layer, changing every few layers
        float factor = 1.0f;
        canyon.widthFactors.resize(static_cast<std::size_t>(config.height));
        for (int i = 0; i < config.height; ++i) {
            if (i == 0 || r.nextInt(carver.widthSmoothness) == 0) {
                const float a = r.nextFloat();
                factor = 1.0f + a * r.nextFloat();
            }
            canyon.widthFactors[static_cast<std::size_t>(i)] = factor * factor;
        }
        canyon.distance = distance;
        canyon.thickness = thickness;
        float f = 0.0f, g = 0.0f, pitch = pitch0, yawNow = yaw;
        double px = x, py = y, pz = z;
        for (int step = 0; step < distance; ++step) {
            double hr = 1.5 + static_cast<double>(mthSin(static_cast<float>(step) * kPi / static_cast<float>(distance)) * thickness);
            double vr = hr * yScale;
            hr *= static_cast<double>(carver.horizontalFactor.sample(r));
            // updateVerticalRadius: the middle of the canyon weighs apart from its ends
            const float mid = 1.0f - std::abs(0.5f - static_cast<float>(step) / static_cast<float>(distance)) * 2.0f;
            vr = static_cast<double>(carver.verticalDefault + carver.verticalCentre * mid) * vr * static_cast<double>(uniformFloat(r, 0.75f, 1.0f));
            const float h = mthCos(pitch);
            const float p = mthSin(pitch);
            px += static_cast<double>(mthCos(yawNow) * h);
            py += static_cast<double>(p);
            pz += static_cast<double>(mthSin(yawNow) * h);
            pitch *= 0.7f;
            pitch += g * 0.05f;
            yawNow += f * 0.05f;
            g *= 0.8f;
            f *= 0.5f;
            g += wobble(r, 2.0f);
            f += wobble(r, 4.0f);
            if (r.nextInt(4) == 0) continue;
            canyon.steps.push_back({{px, py, pz, hr, vr}, step});
        }
        canyon.steps.shrink_to_fit();
        plan->canyons.push_back(std::move(canyon));
    }
    return plan;
}

// WorldCarver.carveEllipsoid, marking each cell it keeps. `skip(dx, dy, dz, y)` says which cells of the ellipsoid are left alone.
template <class Skip>
void Underground::carveEllipsoid(CarveMask& mask, int minX, int minZ, double x, double y, double z, double hr, double vr, const Skip& skip) const {
    const int midX = minX + 8, midZ = minZ + 8;
    if (std::abs(x - midX) > 16.0 + hr * 2.0 || std::abs(z - midZ) > 16.0 + hr * 2.0) return;
    const int x0 = std::max(javaFloor(x - hr) - minX - 1, 0), x1 = std::min(javaFloor(x + hr) - minX, 15);
    // From one above the bottom (exclusive, so the lowest cell carved is one higher again) to 7 below the top.
    const int bottom = config_->minY + 1, top = config_->minY + config_->height - 1 - 7;
    const int y0 = std::max(javaFloor(y - vr) - 1, bottom), y1 = std::min(javaFloor(y + vr) + 1, top);
    const int z0 = std::max(javaFloor(z - hr) - minZ - 1, 0), z1 = std::min(javaFloor(z + hr) - minZ, 15);
    if (y1 <= y0) return;
    std::array<double, static_cast<std::size_t>(kHeight)> layers;  // (each layer's dy once: a division and a conversion a cell are slow on the Wii)
    for (int wy = y1; wy > y0; --wy) layers[static_cast<std::size_t>(wy - bottom)] = (wy - 0.5 - y) / vr;
    for (int lx = x0; lx <= x1; ++lx) {
        const double dx = (minX + lx + 0.5 - x) / hr;
        for (int lz = z0; lz <= z1; ++lz) {
            const double dz = (minZ + lz + 0.5 - z) / hr;
            if (dx * dx + dz * dz >= 1.0) continue;
            for (int wy = y1; wy > y0; --wy) {
                if (skip(dx, layers[static_cast<std::size_t>(wy - bottom)], dz, wy)) continue;
                mask.set(lx, wy, lz);
            }
        }
    }
}

void Underground::carveFrom(CarveMask& mask, int minX, int minZ, int sourceX, int sourceZ) const {
    const std::shared_ptr<const SourcePlan> plan = planFor(sourceX, sourceZ);
    const int midX = minX + 8, midZ = minZ + 8;
    // WorldCarver.canReach.
    const auto canReach = [&](double x, double z, int step, int distance, float thickness) {
        const double dx = midX - x, dz = midZ - z;
        const double left = distance - step;
        const double reach = thickness + 2.0f + 16.0f;
        return dx * dx + dz * dz - left * left <= reach * reach;
    };

    for (const SourcePlan::Cave& cave : plan->caves) {
        const double floorLevel = cave.floorLevel;
        const auto skip = [floorLevel](double dx, double dy, double dz, int) { return dy <= floorLevel || dx * dx + dy * dy + dz * dz >= 1.0; };
        if (cave.hasRoom) carveEllipsoid(mask, minX, minZ, cave.room.x, cave.room.y, cave.room.z, cave.room.hr, cave.room.vr, skip);
        // A tunnel that stops reaching the chunk ends there, and its branches (if it has any) are never made.
        std::function<void(const SourcePlan::Tunnel&)> run;
        run = [&](const SourcePlan::Tunnel& tunnel) {
            for (const SourcePlan::Step& s : tunnel.steps) {
                if (!canReach(s.x, s.z, s.j, tunnel.distance, tunnel.thickness)) return;
                carveEllipsoid(mask, minX, minZ, s.x, s.y, s.z, s.hr, s.vr, skip);
            }
            for (const SourcePlan::Tunnel& child : tunnel.children) run(child);
        };
        for (const SourcePlan::Tunnel& tunnel : cave.tunnels) run(tunnel);
    }

    for (const SourcePlan::Canyon& canyon : plan->canyons) {
        const std::vector<float>& widthFactors = canyon.widthFactors;
        const int floor = config_->minY + 1;
        for (const SourcePlan::Step& s : canyon.steps) {
            if (!canReach(s.x, s.z, s.j, canyon.distance, canyon.thickness)) break;
            carveEllipsoid(mask, minX, minZ, s.x, s.y, s.z, s.hr, s.vr, [&widthFactors, floor](double dx, double dy, double dz, int wy) {
                return (dx * dx + dz * dz) * static_cast<double>(widthFactors[static_cast<std::size_t>(wy - floor)]) + dy * dy / 6.0 >= 1.0;
            });
        }
    }
}

Underground::~Underground() = default;

Underground::Underground(const BlockRegistry& registry, std::int64_t seed, bool ores)
    : registry_(registry), seed_(seed), withOres_(ores), plans_(std::make_unique<PlanCache>()) {
    const auto named = [&](const char* text) { return registry.parse(text).value_or(Block::Air); };
    b_.dirt = named("dirt");
    b_.stone = named("stone");
    b_.deepslate = named("deepslate");
    b_.granite = named("granite");
    b_.diorite = named("diorite");
    b_.andesite = named("andesite");
    b_.tuff = named("tuff");
    b_.dirtBlob = b_.dirt;
    b_.gravel = named("gravel");

    using K = Ore::Kind;
    using W = Ore::Where;
    // name, attempts, rarity, size, minY, maxY, triangle, discard, kind, where   (the game's placed features of the same names; see underground.hpp)
    ores_ = {
        {"coal", 30, 0, 17, 136, 320, false, 0.0f, K::Ore, W::Everywhere},      {"coal", 20, 0, 17, 0, 192, true, 0.5f, K::Ore, W::Everywhere},
        {"iron", 90, 0, 9, 80, 384, true, 0.0f, K::Ore, W::Everywhere},         {"iron", 10, 0, 9, -24, 56, true, 0.0f, K::Ore, W::Everywhere},
        {"iron", 10, 0, 4, -64, 72, false, 0.0f, K::Ore, W::Everywhere},        {"copper", 16, 0, 10, -16, 112, true, 0.0f, K::Ore, W::Everywhere},
        {"gold", 4, 0, 9, -64, 32, true, 0.5f, K::Ore, W::Everywhere},          {"gold", 1, 2, 9, -64, -48, false, 0.5f, K::Ore, W::Everywhere},
        {"gold", 50, 0, 9, 32, 256, false, 0.0f, K::Ore, W::Badlands},          {"redstone", 4, 0, 8, -64, 15, false, 0.0f, K::Ore, W::Everywhere},
        {"redstone", 8, 0, 8, -96, -32, true, 0.0f, K::Ore, W::Everywhere},     {"lapis", 2, 0, 7, -32, 32, true, 0.0f, K::Ore, W::Everywhere},
        {"lapis", 4, 0, 7, -64, 64, false, 1.0f, K::Ore, W::Everywhere},        {"diamond", 7, 0, 4, -144, 16, true, 0.5f, K::Ore, W::Everywhere},
        {"diamond", 1, 9, 12, -144, 16, true, 0.7f, K::Ore, W::Everywhere},     {"diamond", 4, 0, 8, -144, 16, true, 1.0f, K::Ore, W::Everywhere},
        {"emerald", 100, 0, 3, -16, 480, true, 0.0f, K::Ore, W::Windswept},     {"dirt", 7, 0, 33, 0, 160, false, 0.0f, K::Dirt, W::Everywhere},
        {"gravel", 14, 0, 33, -64, 320, false, 0.0f, K::Gravel, W::Everywhere}, {"granite", 1, 6, 64, 64, 128, false, 0.0f, K::Granite, W::Everywhere},
        {"granite", 2, 0, 64, 0, 60, false, 0.0f, K::Granite, W::Everywhere},   {"diorite", 1, 6, 64, 64, 128, false, 0.0f, K::Diorite, W::Everywhere},
        {"diorite", 2, 0, 64, 0, 60, false, 0.0f, K::Diorite, W::Everywhere},   {"andesite", 1, 6, 64, 64, 128, false, 0.0f, K::Andesite, W::Everywhere},
        {"andesite", 2, 0, 64, 0, 60, false, 0.0f, K::Andesite, W::Everywhere}, {"tuff", 2, 0, 64, -64, 0, false, 0.0f, K::Tuff, W::Everywhere},
    };
    // sin(pi * i / size) of every step of every vein, worked out once: the same expression as the loop used to evaluate (std::sin on a float goes through the slow long double
    // sine on this compiler's runtime, and it was a few percent of making a chunk).
    oreSines_.resize(ores_.size());
    for (std::size_t i = 0; i < ores_.size(); ++i) {
        for (int step = 0; step < ores_[i].size; ++step) {
            const float t = static_cast<float>(step) / static_cast<float>(ores_[i].size);
            oreSines_[i].push_back(static_cast<double>(std::sin(kPi * t)));
        }
    }
    oreBlocks_.resize(ores_.size());
    for (std::size_t i = 0; i < ores_.size(); ++i) {
        if (ores_[i].kind != Ore::Kind::Ore) continue;
        const std::string stem = ores_[i].name;
        oreBlocks_[i].stone = named((stem + "_ore").c_str());
        oreBlocks_[i].deepslate = named(("deepslate_" + stem + "_ore").c_str());
        if (registry.isAir(oreBlocks_[i].deepslate)) oreBlocks_[i].deepslate = oreBlocks_[i].stone;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Ores and blobs

void Underground::placeOres(Context& c, int sourceX, int sourceZ, const OverworldGenerator& generator) const {
    const std::string_view biome = generator.biomeNameAt(sourceX * 16 + 8, 64, sourceZ * 16 + 8);
    const bool badlands = biome.find("badlands") != std::string_view::npos;
    const bool windswept = biome.find("windswept") != std::string_view::npos;
    for (std::size_t o = 0; o < ores_.size(); ++o) {
        const Ore& ore = ores_[o];
        if ((ore.where == Ore::Where::Badlands && !badlands) || (ore.where == Ore::Where::Windswept && !windswept)) continue;
        VeinRandom chance(mix(mix(static_cast<std::uint64_t>(seed_), static_cast<std::uint64_t>(static_cast<std::int64_t>(sourceX)) * 0x9E3779B1ULL ^ static_cast<std::uint64_t>(static_cast<std::int64_t>(sourceZ)) * 0x85EBCA6BULL), o + 1));
        const int attempts = ore.rarity > 0 ? (chance.nextInt(ore.rarity) == 0 ? ore.count : 0) : ore.count;
        for (int attempt = 0; attempt < attempts; ++attempt) {
            VeinRandom r(mix(chance.next(), static_cast<std::uint64_t>(attempt)));
            const int ox = sourceX * 16 + r.nextInt(16);
            const int oz = sourceZ * 16 + r.nextInt(16);
            // Nearly every vein of a chunk beside this one is nowhere near this chunk, and the first two draws say where it starts: the line of a vein reaches at most size / 8
            // from there, and a blob at most size / 16 + 0.5 from the line. Those are far fewer draws and no trigonometry for the veins that are not wanted (the draws that
            // follow are this vein's own, so leaving them out changes nothing else).
            const double near = ore.size / 8.0 + ore.size / 16.0 + 0.51;
            if (ox + near < c.minX || ox - near >= c.minX + 16 || oz + near < c.minZ || oz - near >= c.minZ + 16) continue;
            int oy;
            if (ore.triangle) {
                const int span = ore.maxY - ore.minY;
                const int j = span / 2;
                const int first = r.nextInt(span - j + 1);  // (sequenced: Java draws left to right, C++ leaves it open)
                oy = ore.minY + first + r.nextInt(j + 1);
            } else {
                oy = ore.minY + r.nextInt(ore.maxY - ore.minY + 1);
            }
            // OreFeature.doPlace: a line through the origin, with a blob at every step along it.
            const float angle = r.nextFloat() * kPi;
            const float f = static_cast<float>(ore.size) / 8.0f;
            const double x1 = ox + mthSin(angle) * f, x2 = ox - mthSin(angle) * f;
            const double z1 = oz + mthCos(angle) * f, z2 = oz - mthCos(angle) * f;
            const double y1 = oy + r.nextInt(3) - 2, y2 = oy + r.nextInt(3) - 2;
            // Most veins of the chunks beside this one do not reach it. No blob is further from the line than the largest radius, (2 * size / 16 + 1) / 2, so a vein whose line
            // (with that much round it) misses the chunk changes nothing here: skip its blobs. (Its random numbers are its own, so nothing else is affected.)
            const double reach = ore.size / 16.0 + 0.51;
            if (std::max(x1, x2) + reach < c.minX || std::min(x1, x2) - reach >= c.minX + 16 || std::max(z1, z2) + reach < c.minZ || std::min(z1, z2) - reach >= c.minZ + 16) continue;
            for (int i = 0; i < ore.size; ++i) {
                const float t = static_cast<float>(i) / static_cast<float>(ore.size);
                const double bx = x1 + (x2 - x1) * t, by = y1 + (y2 - y1) * t, bz = z1 + (z2 - z1) * t;
                const double radius = ((oreSines_[o][static_cast<std::size_t>(i)] + 1.0) * (r.nextDouble() * ore.size / 16.0) + 1.0) / 2.0;
                const int lx0 = std::max(javaFloor(bx - radius) - c.minX, 0), lx1 = std::min(javaFloor(bx + radius) - c.minX, 15);
                const int lz0 = std::max(javaFloor(bz - radius) - c.minZ, 0), lz1 = std::min(javaFloor(bz + radius) - c.minZ, 15);
                const int y0 = std::max(javaFloor(by - radius), kMinY), y1c = std::min(javaFloor(by + radius), kMaxY);
                for (int lx = lx0; lx <= lx1; ++lx) {
                    const double dx = (c.minX + lx + 0.5 - bx) / radius;
                    for (int lz = lz0; lz <= lz1; ++lz) {
                        const double dz = (c.minZ + lz + 0.5 - bz) / radius;
                        for (int wy = y0; wy <= y1c; ++wy) {
                            const double dy = (wy + 0.5 - by) / radius;
                            if (dx * dx + dy * dy + dz * dz >= 1.0) continue;
                            Block& cell = c.blocks[Context::index(lx, wy, lz)];
                            Block put = Block::Air;
                            const bool inStone = cell == b_.stone || cell == b_.granite || cell == b_.diorite || cell == b_.andesite;
                            const bool inDeepslate = cell == b_.deepslate;
                            switch (ore.kind) {
                                case Ore::Kind::Ore: put = inStone ? oreBlocks_[o].stone : inDeepslate ? oreBlocks_[o].deepslate : Block::Air; break;
                                case Ore::Kind::Granite: put = inStone ? b_.granite : Block::Air; break;
                                case Ore::Kind::Diorite: put = inStone ? b_.diorite : Block::Air; break;
                                case Ore::Kind::Andesite: put = inStone ? b_.andesite : Block::Air; break;
                                case Ore::Kind::Tuff: put = (inStone || inDeepslate) ? b_.tuff : Block::Air; break;
                                case Ore::Kind::Dirt: put = (inStone || inDeepslate || cell == b_.tuff) ? b_.dirtBlob : Block::Air; break;
                                case Ore::Kind::Gravel: put = (inStone || inDeepslate || cell == b_.tuff) ? b_.gravel : Block::Air; break;
                            }
                            if (registry_.isAir(put)) continue;
                            if (ore.discard > 0.0f && r.nextFloat() < ore.discard) {  // next to air: left out (OreFeature.canPlaceOre)
                                bool touchesAir = false;
                                static constexpr int kNeighbours[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                                for (const auto& n : kNeighbours) {
                                    const int nx = lx + n[0], ny = wy + n[1], nz = lz + n[2];
                                    if (nx < 0 || nx > 15 || nz < 0 || nz > 15 || ny < kMinY || ny > kMaxY) continue;
                                    if (registry_.isAir(c.blocks[Context::index(nx, ny, nz)])) touchesAir = true;
                                }
                                if (touchesAir) continue;
                            }
                            cell = put;
                        }
                    }
                }
            }
        }
    }
}

void Underground::carve(CarveMask& mask, int chunkX, int chunkZ) const {
    for (int dz = -8; dz <= 8; ++dz) {  // the carvers of every chunk within eight, as the game replays them
        for (int dx = -8; dx <= 8; ++dx) carveFrom(mask, chunkX * 16, chunkZ * 16, chunkX + dx, chunkZ + dz);
    }
}

void Underground::attach(OverworldGenerator& generator, std::shared_ptr<const Underground> keep) const {
    load(generator);
    if (config_->carvers.empty() && !withOres_) {  // (the End: no biome has any)
        generator.setCarver(nullptr);
        return generator.setChunkStage(nullptr);
    }
    generator.setCarver([this, keep](CarveMask& mask, int chunkX, int chunkZ) { carve(mask, chunkX, chunkZ); });
    if (!withOres_) return generator.setChunkStage(nullptr);
    generator.setChunkStage([this, keep, &generator](std::vector<Block>& blocks, int chunkX, int chunkZ) {
        Context c{blocks, chunkX * 16, chunkZ * 16};
        for (int dz = -1; dz <= 1; ++dz) {  // the veins of the chunks beside this one reach into it
            for (int dx = -1; dx <= 1; ++dx) placeOres(c, chunkX + dx, chunkZ + dz, generator);
        }
    });
}

}  // namespace falcon::worldgen
