#include "falcon/assets/data_packs.hpp"
#include "falcon/world/features.hpp"
#include "falcon/util/thread_local.hpp"

#include "falcon/world/block_support.hpp"
#include "falcon/world/java_hash_set.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/nether_decoration.hpp"  // endSpikes
#include "falcon/world/sculk_spread.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/worldgen/json_tree.hpp"
#include "falcon/worldgen/legacy_noise.hpp"
#include "falcon/worldgen/noise.hpp"
#include "player_internal.hpp"  // mthSin (Mth.sin's table)

#include <algorithm>
#include <chrono>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>

namespace falcon {

using worldgen::JsonValue;

// ---------------------------------------------------------------------------------------------------------------
// WorldgenRandom

std::int32_t WorldgenRandom::nextInt(std::int32_t bound) {
    if ((bound & (bound - 1)) == 0) return static_cast<std::int32_t>((static_cast<std::int64_t>(bound) * static_cast<std::int64_t>(next(31))) >> 31);
    std::int32_t bits = 0, value = 0;
    do {
        bits = next(31);
        value = bits % bound;
    } while (static_cast<std::int32_t>(static_cast<std::uint32_t>(bits) - static_cast<std::uint32_t>(value) + static_cast<std::uint32_t>(bound - 1)) < 0);  // (Java int overflow)
    return value;
}

double WorldgenRandom::nextGaussian() {  // MarsagliaPolarGaussian
    if (haveNextGaussian_) {
        haveNextGaussian_ = false;
        return nextGaussian_;
    }
    double a = 0, b = 0, s = 0;
    do {
        a = 2.0 * nextDouble() - 1.0;
        b = 2.0 * nextDouble() - 1.0;
        s = a * a + b * b;
    } while (s >= 1.0 || s == 0.0);
    const double m = std::sqrt(-2.0 * std::log(s) / s);
    nextGaussian_ = b * m;
    haveNextGaussian_ = true;
    return a * m;
}

std::int64_t WorldgenRandom::setDecorationSeed(std::int64_t worldSeed, std::int32_t minX, std::int32_t minZ) {
    setSeed(worldSeed);
    const std::uint64_t a = static_cast<std::uint64_t>(nextLong() | 1), b = static_cast<std::uint64_t>(nextLong() | 1);
    const auto seed = static_cast<std::int64_t>((static_cast<std::uint64_t>(static_cast<std::int64_t>(minX)) * a + static_cast<std::uint64_t>(static_cast<std::int64_t>(minZ)) * b) ^
                                                static_cast<std::uint64_t>(worldSeed));
    setSeed(seed);
    return seed;
}

void WorldgenRandom::setFeatureSeed(std::int64_t decorationSeed, std::int32_t index, std::int32_t step) {
    setSeed(static_cast<std::int64_t>(static_cast<std::uint64_t>(decorationSeed) + static_cast<std::uint64_t>(static_cast<std::int64_t>(index)) +
                                      static_cast<std::uint64_t>(static_cast<std::int64_t>(10000 * step))));
}

// ---------------------------------------------------------------------------------------------------------------
// DecorationRegion

void DecorationRegion::load(int chunkX, int chunkZ, const std::array<const Block*, 9>& chunks, const std::array<const std::int16_t*, 9>& worldSurface,
                            const std::array<const std::int16_t*, 9>& oceanFloor) {
    begin(chunkX, chunkZ, chunks, worldSurface, oceanFloor, true);
}

void DecorationRegion::begin(int chunkX, int chunkZ, const std::array<const Block*, 9>& chunks, const std::array<const std::int16_t*, 9>& worldSurface,
                             const std::array<const std::int16_t*, 9>& oceanFloor, bool clear) {
    chunkX_ = chunkX;
    chunkZ_ = chunkZ;
    regionRandom_.reset();  // (each chunk has its own)
    minX_ = (chunkX - 1) * 16;
    minZ_ = (chunkZ - 1) * 16;
    if (blocks_ == nullptr) {
        own_.resize(kBlocks);
        blocks_ = own_.data();
    }
    if (clear) std::fill_n(blocks_, kBlocks, Block::Air);
    writes_.clear();
    loot_.clear();
    gateways_.clear();
    borderJoins_.clear();
    for (auto& map : live_) map.fill(kUnknown);
    for (int dz = 0; dz < 3; ++dz) {
        for (int dx = 0; dx < 3; ++dx) {
            const std::size_t c = static_cast<std::size_t>(dx + 3 * dz);
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    const std::size_t at = static_cast<std::size_t>((dz * 16 + z) * kSpan + dx * 16 + x);
                    worldSurface_[at] = worldSurface[c] ? worldSurface[c][x + 16 * z] : static_cast<std::int16_t>(kMinY);
                    oceanFloor_[at] = oceanFloor[c] ? oceanFloor[c][x + 16 * z] : static_cast<std::int16_t>(kMinY);
                }
            }
            const Block* src = chunks[c];
            if (!src) continue;
            for (int y = 0; y < kWorldHeight; ++y) {
                for (int z = 0; z < 16; ++z) {
                    std::memcpy(&blocks_[(static_cast<std::size_t>(y) * kSpan + static_cast<std::size_t>(dz * 16 + z)) * kSpan + static_cast<std::size_t>(dx * 16)],
                                &src[(static_cast<std::size_t>(y) * 16 + static_cast<std::size_t>(z)) * 16], 16 * sizeof(Block));
                }
            }
        }
    }
}

void DecorationRegion::loadSections(int chunkX, int chunkZ, const std::array<const Chunk*, 9>& chunks, const std::array<const std::int16_t*, 9>& worldSurface,
                                    const std::array<const std::int16_t*, 9>& oceanFloor) {
    begin(chunkX, chunkZ, {}, worldSurface, oceanFloor, false);  // (the heights; the blocks are all written below)
    for (int dz = 0; dz < 3; ++dz) {
        for (int dx = 0; dx < 3; ++dx) {
            const Chunk* chunk = chunks[static_cast<std::size_t>(dx + 3 * dz)];
            for (int sy = 0; sy < kSectionCount; ++sy) {
                const SectionData* const s = chunk != nullptr ? chunk->sections[static_cast<std::size_t>(sy)].get() : nullptr;  // (null: air)
                for (int y = 0; y < 16; ++y) {
                    for (int z = 0; z < 16; ++z) {
                        Block* const to = &blocks_[(static_cast<std::size_t>(sy * 16 + y) * kSpan + static_cast<std::size_t>(dz * 16 + z)) * kSpan + static_cast<std::size_t>(dx * 16)];
                        if (s != nullptr) s->copyRow(0, y, z, 16, to);
                        else std::fill_n(to, 16, Block::Air);
                    }
                }
            }
        }
    }
}

void DecorationRegion::set(int x, int y, int z, Block b) {
    if (!inside(x, y, z)) return;
    blocks_[index(x, y, z)] = b;
    writes_.push_back({x, y, z, b});
    for (auto& map : live_) map[static_cast<std::size_t>((z - minZ_) * kSpan + (x - minX_))] = kUnknown;  // (worked out again when next asked)
}

int DecorationRegion::storedHeight(Heightmap h, int x, int z) const {
    if (!insideColumns(x, z)) return kMinY;
    const std::size_t at = static_cast<std::size_t>((z - minZ_) * kSpan + (x - minX_));
    return h == Heightmap::WorldSurfaceWG ? worldSurface_[at] : oceanFloor_[at];
}

// ---------------------------------------------------------------------------------------------------------------
// The data

namespace {

std::string stripNs(const std::string& s) { return s.rfind("minecraft:", 0) == 0 ? s.substr(10) : s; }
std::string typeOf(const JsonValue* v) {
    const JsonValue* t = v ? v->find("type") : nullptr;
    return t && t->isString() ? stripNs(t->text) : std::string();
}
int intOf(const JsonValue* v, int fallback = 0) {
    std::int32_t out = fallback;
    if (v != nullptr && v->toInt(out)) return out;
    return fallback;
}
float floatOf(const JsonValue* v, float fallback = 0.0f) {
    float out = fallback;
    if (v != nullptr && v->toFloat(out)) return out;
    return fallback;
}
double doubleOf(const JsonValue* v, double fallback = 0.0) {
    double out = fallback;
    if (v != nullptr && v->toDouble(out)) return out;
    return fallback;
}
std::array<int, 3> offsetOf(const JsonValue* v) {
    std::array<int, 3> o{};
    if (v != nullptr && v->isArray()) {
        for (std::size_t i = 0; i < 3 && i < v->items.size(); ++i) o[i] = intOf(&v->items[i]);
    }
    return o;
}

// IntProvider.
// A part few of its owners have: a pointer until it is written, the default until then. A data pack has thousands of the structs below and most of
// their fields stand empty: Terralith's placements and trees took 2 MB more on the consoles with everything in place.
template <class T>
class Rare {
public:
    Rare() = default;
    Rare(const Rare& other) : own_(other.own_ ? std::make_unique<T>(*other.own_) : nullptr) {}
    Rare(Rare&&) noexcept = default;
    Rare& operator=(Rare other) noexcept {
        own_ = std::move(other.own_);
        return *this;
    }
    Rare& operator=(T value) {
        own_ = std::make_unique<T>(std::move(value));
        return *this;
    }
    [[nodiscard]] const T& operator*() const {
        static const T kNone{};
        return own_ ? *own_ : kNone;
    }
    [[nodiscard]] const T* operator->() const { return &**this; }
    operator const T&() const { return **this; }
    [[nodiscard]] T& edit() {
        if (!own_) own_ = std::make_unique<T>();
        return *own_;
    }

private:
    std::unique_ptr<T> own_;
};

struct IntProvider {
    enum class Kind { Constant, Uniform, BiasedToBottom, VeryBiasedToBottom, Clamped, Trapezoid, Weighted, ClampedNormal } kind = Kind::Constant;
    bool ok = true;
    int a = 0, b = 0, plateau = 0;
    struct More {
        float mean = 0, deviation = 0;
        std::vector<IntProvider> children;  // Clamped: [source]; Weighted: the entries
        std::vector<int> weights;
        int totalWeight = 0;
    };
    Rare<More> more;

    [[nodiscard]] int sample(WorldgenRandom& r) const {
        switch (kind) {
            case Kind::Constant: return a;
            case Kind::Uniform: return r.nextIntBetweenInclusive(a, b);
            case Kind::BiasedToBottom: return a + r.nextInt(r.nextInt(b - a + 1) + 1);
            case Kind::VeryBiasedToBottom: return a + r.nextInt(r.nextInt(r.nextInt(b - a + 1) + 1) + 1);
            case Kind::Clamped: return std::clamp(more->children[0].sample(r), a, b);
            case Kind::Trapezoid: {
                // (TrapezoidInt: a symmetric one with no plateau is the difference of two rolls; a plateau over the whole range is one roll)
                if (plateau == 0 && b == -a) {
                    const int left = r.nextInt(b + 1);
                    return left - r.nextInt(b + 1);
                }
                if (plateau == b - a) return r.nextIntBetweenInclusive(a, b);
                const int range = b - a, j = (range - plateau) / 2, k = range - j;
                const int first = r.nextIntBetweenInclusive(0, k);
                return a + first + r.nextIntBetweenInclusive(0, j);
            }
            case Kind::Weighted: {
                int i = r.nextInt(more->totalWeight);
                for (std::size_t e = 0; e < more->children.size(); ++e) {
                    i -= more->weights[e];
                    if (i < 0) return more->children[e].sample(r);
                }
                return 0;
            }
            case Kind::ClampedNormal: {
                const float v = more->mean + static_cast<float>(r.nextGaussian()) * more->deviation;
                return static_cast<int>(std::clamp(v, static_cast<float>(a), static_cast<float>(b)));
            }
        }
        return 0;
    }
};
IntProvider intProvider(const JsonValue* v) {
    IntProvider p;
    if (v == nullptr) {
        p.ok = false;
        return p;
    }
    if (v->isNumber()) {
        p.a = intOf(v);
        return p;
    }
    const std::string t = typeOf(v);
    if (t == "constant") {
        p.a = intOf(v->find("value"));
    } else if (t == "uniform" || t == "biased_to_bottom" || t == "very_biased_to_bottom") {
        p.kind = t == "uniform" ? IntProvider::Kind::Uniform : t == "biased_to_bottom" ? IntProvider::Kind::BiasedToBottom : IntProvider::Kind::VeryBiasedToBottom;
        p.a = intOf(v->find("min_inclusive"));
        p.b = intOf(v->find("max_inclusive"));
    } else if (t == "clamped") {
        p.kind = IntProvider::Kind::Clamped;
        p.a = intOf(v->find("min_inclusive"));
        p.b = intOf(v->find("max_inclusive"));
        p.more.edit().children.push_back(intProvider(v->find("source")));
        p.ok = p.more->children[0].ok;
    } else if (t == "trapezoid") {
        p.kind = IntProvider::Kind::Trapezoid;
        p.a = intOf(v->find("min"));
        p.b = intOf(v->find("max"));
        p.plateau = intOf(v->find("plateau"));
    } else if (t == "weighted_list") {
        p.kind = IntProvider::Kind::Weighted;
        if (const JsonValue* d = v->find("distribution"); d && d->isArray()) {
            for (const JsonValue& e : d->items) {
                IntProvider::More& more = p.more.edit();
                more.children.push_back(intProvider(e.find("data")));
                more.weights.push_back(intOf(e.find("weight"), 1));
                more.totalWeight += more.weights.back();
                p.ok = p.ok && more.children.back().ok;
            }
        }
        p.ok = p.ok && p.more->totalWeight > 0;
    } else if (t == "clamped_normal") {
        p.kind = IntProvider::Kind::ClampedNormal;
        p.more.edit().mean = floatOf(v->find("mean"));
        p.more.edit().deviation = floatOf(v->find("deviation"));
        p.a = intOf(v->find("min_inclusive"));
        p.b = intOf(v->find("max_inclusive"));
    } else {
        p.ok = false;
    }
    return p;
}

// The dimension FeatureSet::load is reading the data for: what VerticalAnchor resolves against (WorldGenerationContext).
FeatureDimension& tLoadDimension() {
    FALCON_THREAD_LOCAL(value, FeatureDimension);
    return value;
}

// VerticalAnchor and HeightProvider.
struct Anchor {
    int y = 0;
    bool ok = true;
};
Anchor anchor(const JsonValue* v) {
    Anchor a;
    if (v == nullptr || !v->isObject()) {
        a.ok = false;
    } else if (const JsonValue* abs = v->find("absolute")) {
        a.y = intOf(abs);
    } else if (const JsonValue* bottom = v->find("above_bottom")) {
        a.y = tLoadDimension().genMinY + intOf(bottom);
    } else if (const JsonValue* top = v->find("below_top")) {
        a.y = tLoadDimension().genMinY + tLoadDimension().genHeight - 1 - intOf(top);  // (genDepth - 1 + minGenY - offset)
    } else if (const JsonValue* sea = v->find("relative_to_sea_level")) {
        a.y = tLoadDimension().seaLevel + intOf(sea);
    } else {
        a.ok = false;
    }
    return a;
}
struct HeightProvider {
    int kind = 0;  // 0 constant, 1 uniform, 2 trapezoid, 3 biased to bottom, 4 very biased to bottom, 5 one of `choices` by weight
    int lo = 0, hi = 0, plateau = 0;  // (plateau: the biased ones' "inner")
    std::vector<std::pair<int, HeightProvider>> choices;  // (weights add up to `hi`)
    bool ok = true;
    [[nodiscard]] int sample(WorldgenRandom& r) const {
        if (kind == 0) return lo;
        if (kind == 5) {
            int i = r.nextInt(hi);
            for (const auto& [weight, provider] : choices) {
                if ((i -= weight) < 0) return provider.sample(r);
            }
            return lo;
        }
        if (kind >= 3) {
            if (hi - lo - plateau + 1 <= 0) return lo;
            if (kind == 3) {
                const int first = r.nextInt(hi - lo - plateau + 1);
                return r.nextInt(first + plateau) + lo;
            }
            const auto between = [&r](int a, int b) { return a >= b ? a : r.nextIntBetweenInclusive(a, b); };  // (Mth.nextInt)
            const int first = between(lo + plateau, hi);
            const int second = between(lo, first - 1);
            return between(lo, second - 1 + plateau);
        }
        if (lo > hi) return lo;
        if (kind == 1) return r.nextIntBetweenInclusive(lo, hi);
        const int range = hi - lo;
        if (plateau >= range) return r.nextIntBetweenInclusive(lo, hi);
        const int j = (range - plateau) / 2, k = range - j;
        const int first = r.nextIntBetweenInclusive(0, k);
        return lo + first + r.nextIntBetweenInclusive(0, j);
    }
};
HeightProvider heightProvider(const JsonValue* v) {
    HeightProvider h;
    if (v == nullptr || !v->isObject()) {
        h.ok = false;
        return h;
    }
    if (v->find("type") == nullptr) {
        const Anchor a = anchor(v);
        h.lo = a.y;
        h.ok = a.ok;
        return h;
    }
    const std::string t = typeOf(v);
    if (t == "constant") return heightProvider(v->find("value"));
    if (t == "weighted_list") {
        h.kind = 5;
        if (const JsonValue* list = v->find("distribution"); list != nullptr && list->isArray()) {
            for (const JsonValue& e : list->items) {
                h.choices.emplace_back(intOf(e.find("weight"), 1), heightProvider(e.find("data")));
                h.hi += h.choices.back().first;
                h.ok = h.ok && h.choices.back().second.ok;
            }
        }
        h.ok = h.ok && h.hi > 0;
        return h;
    }
    const Anchor lo = anchor(v->find("min_inclusive")), hi = anchor(v->find("max_inclusive"));
    h.lo = lo.y;
    h.hi = hi.y;
    h.ok = lo.ok && hi.ok;
    if (t == "uniform") {
        h.kind = 1;
    } else if (t == "trapezoid") {
        h.kind = 2;
        h.plateau = intOf(v->find("plateau"));
    } else if (t == "biased_to_bottom" || t == "very_biased_to_bottom") {
        h.kind = t == "biased_to_bottom" ? 3 : 4;
        h.plateau = intOf(v->find("inner"), 1);
    } else {
        h.ok = false;
    }
    return h;
}

// BlockPredicate.
struct Predicate {
    enum class Kind { True, Blocks, Fluids, Solid, Replaceable, WouldSurvive, InsideWorld, SturdyFace, AnyOf, AllOf, Not, Volume, Height, BelowHeightmap } kind = Kind::True;
    std::array<int, 3> offset{};
    struct Box {
        std::array<int, 3> min{}, max{};
    };
    Rare<Box> volume;  // Volume: children[0] must hold at every offset in the box; Height: y from [0] to [0]
    const std::vector<bool>* blocks = nullptr;  // by block index (owned by the set's tables)
    bool water = false, lava = false, dry = false, sourceOnly = false;  // (dry: no fluid at all)
    int face = 1;                                                       // SturdyFace: an index into kDirs
    Heightmap heightmap = Heightmap::MotionBlocking;  // BelowHeightmap
    Block state = Block::Air;
    std::vector<Predicate> children;
    bool ok = true;
};

// What a predicate says of plain air, where that hangs on nothing but the block at the place itself.
std::optional<bool> atAir(const Predicate& p) {
    if (p.offset != std::array<int, 3>{}) return std::nullopt;
    switch (p.kind) {
        case Predicate::Kind::True: return true;
        case Predicate::Kind::Blocks: return p.blocks != nullptr && !p.blocks->empty() && (*p.blocks)[0];
        case Predicate::Kind::Solid: return false;
        case Predicate::Kind::Not:
            if (const std::optional<bool> is = atAir(p.children[0])) return !*is;
            return std::nullopt;
        case Predicate::Kind::AnyOf:
        case Predicate::Kind::AllOf: {
            const bool any = p.kind == Predicate::Kind::AnyOf;
            bool is = !any;
            for (const Predicate& c : p.children) {
                const std::optional<bool> one = atAir(c);
                if (!one) return std::nullopt;
                is = any ? is || *one : is && *one;
            }
            return is;
        }
        default: return std::nullopt;
    }
}

// RuleTest (the ores' targets, with this version's composites and height_match).
struct Rule {
    enum class Kind { True, Blocks, State, RandomBlocks, RandomState, AnyOf, AllOf, Not, Height } kind = Kind::True;
    const std::vector<bool>* blocks = nullptr;
    Block state = Block::Air;
    float probability = 1.0f;
    int minY = 0, maxY = 0;
    std::vector<Rule> rules;
    bool ok = true;
};

// BlockStateProvider.
struct Provider {
    enum class Kind { Simple, Weighted, RandomizedInt, Rotated, RandomBlock, RuleBased, Noise, NoiseThreshold, DualNoise, CopyProperties } kind = Kind::Simple;
    Block state = Block::Air;  // (NoiseThreshold: the default state)
    bool hasFallback = true;   // RuleBased: false when none of the rules may give nothing (kNoBlock)
    bool ok = true;
    std::vector<Provider> children;  // Weighted: entries; RandomizedInt, Rotated, CopyProperties: [source]; RuleBased: the rules' "then", then the fallback
    struct More {
        // the noise providers: the noise (and the dual one's slow noise) from their fixed seed, the states to choose from
        std::shared_ptr<const worldgen::NormalNoise> noise, slow;
        float scale = 1.0f, slowScale = 1.0f, threshold = 0.0f, highChance = 0.0f;
        std::vector<Block> states, low, high;  // (Noise, DualNoise, RandomBlock: states; NoiseThreshold: low, high)
        int varietyLo = 1, varietyHi = 1;
        std::vector<int> weights;
        int totalWeight = 0;
        std::string property;  // RandomizedInt; Rotated: the direction, empty for a random one
        IntProvider values;
        std::vector<Predicate> conditions;  // RuleBased: the rules' "if_true"
    };
    Rare<More> more;
};
constexpr Block kNoBlock = static_cast<Block>(0xFFFF);  // what a rule-based provider with no fallback gives when no rule holds

// TreeConfiguration (phase 3): the trunk and foliage placers done so far, the minimum size, the decorators.
struct Placed;

struct TreeConfig {
    Provider trunk, foliage, below;
    bool hasBelow = false;
    enum class Trunk { Unsupported, Straight, Fancy, DarkOak, Giant, MegaJungle, Forking, Bending, Cherry, Poplar, UpwardsBranching } trunkType = Trunk::Unsupported;
    // upwards branching (mangroves): its logs may also replace these
    IntProvider extraBranchSteps, extraBranchLength;
    float branchProbability = 0.0f;
    const std::vector<bool>* growThrough = nullptr;
    // the mangrove root placer
    bool hasRoots = false, hasAboveRoot = false;
    IntProvider trunkOffsetY;
    Provider rootProvider, muddyProvider, aboveRootProvider;
    float aboveRootChance = 0.0f, rootSkew = 0.0f;
    const std::vector<bool>* rootsGrowThrough = nullptr;
    const std::vector<bool>* muddyIn = nullptr;
    int maxRootWidth = 8, maxRootLength = 15;
    int baseHeight = 0, randA = 0, randB = 0;
    IntProvider bendLength, branchCount, branchLength, branchEnd, aboveBranches, branchAmount;  // bending, cherry, poplar
    int minHeightForLeaves = 1, branchStartMin = 0, branchStartMax = 0;
    enum class Foliage { Unsupported, Blob, Fancy, DarkOak, Bush, Acacia, Spruce, Pine, MegaPine, Jungle, RandomSpread, Cherry, Poplar } foliageType =
        Foliage::Unsupported;
    IntProvider radius, offset;
    int foliageHeight = 0;     // blob, fancy, bush, jungle: a plain number
    IntProvider heightRoll;    // spruce: trunk_height; pine: height; mega pine: crown_height; random spread: foliage_height; cherry, poplar: height
    int attempts = 0;          // random spread
    float wideHole = 0, cornerHole = 0, hanging = 0, hangingExtension = 0, sideHole = 0;  // cherry, poplar
    bool threeLayers = false;
    int limit = 1, upperLimit = 1, lowerSize = 0, middleSize = 1, upperSize = 1, minClipped = -1;
    bool ignoreVines = false;
    struct Decorator {
        enum class Kind {
            Unsupported, PlaceOnGround, Beehive, TrunkVine, AttachedToLogs, LeaveVine, Cocoa, AlterGround, ShelfMushroom, AttachedToLeaves, CreakingHeart, PaleMoss
        } kind = Kind::Unsupported;
        int exclusionXZ = 0, exclusionY = 0, requiredEmpty = 0;  // AttachedToLeaves
        float trunkChance = 0.0f, groundChance = 0.0f;           // PaleMoss (probability: the leaves')
        const Placed* patch = nullptr;                            // PaleMoss: the moss patch on the ground
        int tries = 128, radius = 2, height = 1;
        Provider provider;
        float probability = 0.0f;
        std::vector<std::array<int, 3>> directions;  // AttachedToLogs
    };
    std::vector<Decorator> decorators;
    [[nodiscard]] int sizeAt(int trunkHeight, int y) const {
        if (!threeLayers) return y < limit ? lowerSize : upperSize;
        if (y < limit) return lowerSize;
        return y >= trunkHeight - upperLimit ? upperSize : middleSize;
    }
};

struct Placed;

// FloatProvider.
struct FloatProvider {
    enum class Kind { Constant, Uniform, ClampedNormal, Trapezoid } kind = Kind::Constant;
    float a = 0, b = 0, mean = 0, deviation = 0, plateau = 0;  // (Uniform, Trapezoid: min, max; ClampedNormal: min, max)
    bool ok = true;
    [[nodiscard]] float sample(WorldgenRandom& r) const {
        switch (kind) {
            case Kind::Constant: return a;
            case Kind::Uniform: return r.nextFloat() * (b - a) + a;
            case Kind::ClampedNormal: {
                const float v = mean + static_cast<float>(r.nextGaussian()) * deviation;
                return v < a ? a : std::min(v, b);
            }
            case Kind::Trapezoid: {
                const float range = b - a, slope = (range - plateau) / 2.0f, middle = range - slope;
                const float first = a + r.nextFloat() * middle;
                return first + r.nextFloat() * slope;
            }
        }
        return a;
    }
};
FloatProvider floatProvider(const JsonValue* v) {
    FloatProvider p;
    if (v == nullptr) {
        p.ok = false;
    } else if (v->isNumber()) {
        p.a = floatOf(v);
    } else if (const std::string t = typeOf(v); t == "constant") {
        p.a = floatOf(v->find("value"));
    } else if (t == "uniform") {
        p.kind = FloatProvider::Kind::Uniform;
        p.a = floatOf(v->find("min_inclusive"));
        p.b = floatOf(v->find("max_exclusive"));
    } else if (t == "clamped_normal") {
        p.kind = FloatProvider::Kind::ClampedNormal;
        p.mean = floatOf(v->find("mean"));
        p.deviation = floatOf(v->find("deviation"));
        p.a = floatOf(v->find("min"));
        p.b = floatOf(v->find("max"));
    } else if (t == "trapezoid") {
        p.kind = FloatProvider::Kind::Trapezoid;
        p.a = floatOf(v->find("min"));
        p.b = floatOf(v->find("max"));
        p.plateau = floatOf(v->find("plateau"));
    } else {
        p.ok = false;
    }
    return p;
}

// IntProvider.getMinValue / getMaxValue for the kinds dripstone's column radius uses.
std::pair<int, int> boundsOf(const IntProvider& p) {
    switch (p.kind) {
        case IntProvider::Kind::Constant: return {p.a, p.a};
        case IntProvider::Kind::Clamped: {
            const auto [lo, hi] = boundsOf(p.more->children[0]);
            return {std::max(p.a, lo), std::min(p.b, hi)};
        }
        default: return {p.a, p.b};
    }
}

// SpeleothemClusterConfiguration and LargeSpeleothemFeature.
struct DripstoneConfig {
    Block base = Block::Air, pointed = Block::Air;
    const std::vector<bool>* replaceable = nullptr;
    int searchRange = 30;
    // cluster
    IntProvider height, radius, layerThickness;
    int maxHeightDiff = 0, heightDeviation = 1, maxDistanceFromEdge = 1, maxDistanceFromCenter = 1;
    FloatProvider density, wetness;
    float chanceAtMaxDistance = 0.0f;
    bool onFloor = true, onCeiling = true, inWater = true, attached = false;  // (placement_options; attached: the piece at the base is set so)
    // large
    IntProvider columnRadius;
    FloatProvider heightScale, stalactiteBluntness, stalagmiteBluntness, windSpeed;
    float maxRadiusRatio = 0.33f, minBluntnessForWind = 0.6f;
    int minRadiusForWind = 4;
    // a single one
    float tallerChance = 0.2f, spreadChance = 0.7f, spread2Chance = 0.5f, spread3Chance = 0.5f;
};

// CrevasseFeature (the Ice Caves' cracks).
struct CrevasseConfig {
    int maxWidth = 1, maxLength = 1, minFootprint = 0, cursorSearch = 1, columnSearch = 1;
    float twistiness = 0.0f, tapering = 0.0f, turnFactor = 0.0f;
    IntProvider carveDepth, fillDepth;
    Provider surface, fill;
    Predicate carvable, barrier;
};

// RootSystemConfiguration.
struct RootConfig {
    const Placed* tree = nullptr;
    Predicate allowedTreePosition;
    const std::vector<bool>* rootReplaceable = nullptr;
    Provider rootProvider, hangingProvider;
    int requiredVerticalSpace = 0, allowedWater = 0, rootColumnMaxHeight = 0, rootRadius = 1, rootAttempts = 0;
    int hangingRadius = 1, hangingSpan = 1, hangingAttempts = 0, levelTestDistance = 0, maxLevelDeviation = 0;
};

// GeodeConfiguration.
struct GeodeConfig {
    Provider filling, inner, alternateInner, middle, outer;
    std::vector<Block> innerPlacements;
    const std::vector<bool>* cannotReplace = nullptr;
    const std::vector<bool>* invalid = nullptr;
    double layers[4] = {1.7, 2.2, 3.2, 4.2};  // filling, inner, middle, outer
    double crackChance = 1.0, baseCrackSize = 2.0, potentialChance = 0.35, alternateChance = 0.0, noiseMultiplier = 0.05;
    int crackPointOffset = 2, minGenOffset = -16, maxGenOffset = 16, invalidThreshold = 0;
    bool requireAlternate = true;
    IntProvider outerWallDistance, distributionPoints, pointOffset;
    int outerWallMax = 5;  // outerWallDistance's largest value
};

struct Feature {
    enum class Type {
        Unsupported, NoOp, Ore, SimpleBlock, BlockColumn, Disk, RandomSelector, SimpleRandomSelector, RandomBooleanSelector, WeightedSelector, Tree, FallenTree, Bamboo,
        VegetationPatch, HugeMushroom,
        // phase 4
        Spring, FreezeTopLayer, BlueIce, BlockBlob, Vines, UnderwaterMagma, Spike, Lake, MonsterRoom, Iceberg, MultifaceGrowth, Geode,
        SpeleothemCluster, LargeSpeleothem, Speleothem, CoralTree, CoralClaw, Sequence, Overlay, RootSystem, SculkPatch, StructureTemplate, BlockPile,
        // the Nether and the End (world/features_nether_end.inc)
        HugeFungus, Delta, ReplaceBlobs, ScatteredOre, NeighborSpread, Pillar, PatchySquare, SteppedColumns, EndSpike, EndPlatform, EndGateway,
        ChorusPlant, EndIsland, Crevasse,
        // only in data packs
        ReplaceSingleBlock, FillLayer, VoidStartPlatform
    } type = Type::Unsupported;
    // huge_fungus: state (stem), state2 (hat), state3 (decor), baseBlock, predicate (replaceable_blocks); delta: state (contents),
    // state2 (rim), heights {size, rim_size}; netherrack_replace_blobs: state, state2 (the target), heights {radius};
    // random_neighbor_spread: providers {block}, replaceableSet (accepted neighbours), predicate (can_replace), heights {attempts,
    // xz_offset, y_offset}; single_block_pillar: providers {block}, predicate (can_replace), direction, probability (chance to
    // continue), choices {cap}; projected_random_patchy_square: providers {block}, predicate (project_through), heights {size}, size
    // (max projection); stepped_column_cluster: providers {block}, predicate (continue_through), predicate2 (can_replace),
    // replaceableSet (cannot_place_on), heights {cluster_reach, column_count, column_reach, height}
    Block state2 = Block::Air, state3 = Block::Air;
    int baseBlock = -1;
    std::shared_ptr<const void> prepared;  // StructureTemplate: the structure system's own form of it
    int chargeCount = 0, amountPerCharge = 0, spreadAttempts = 0, growthRounds = 0, spreadRounds = 0;  // sculk_patch
    std::shared_ptr<const RootConfig> roots;
    std::shared_ptr<const GeodeConfig> geode;
    std::shared_ptr<const DripstoneConfig> dripstone;
    std::shared_ptr<const CrevasseConfig> crevasse;
    std::shared_ptr<const TreeConfig> tree;  // Tree; FallenTree: trunk, radius (the log length), and the decorators: stump ones, then log ones
    int stumpDecorators = 0;                 // FallenTree: how many of tree->decorators are the stump's
    std::string typeName;
    // end_gateway: the exit its block entity carries (the feature's "exit" and "exact"; end_gateway_return's leads back to the End's spawn)
    std::array<std::int32_t, 3> gatewayExit{};
    bool gatewayExitValid = false, gatewayExact = false;
    // ore
    struct Target {
        Rule rule;
        Block state;
    };
    std::vector<Target> targets;
    int size = 0;
    float discardOnAir = 0.0f;  // ore; bamboo: the chance of podzol
    // simple_block, disk (the provider), block_column (one per layer)
    std::vector<Provider> providers;
    std::vector<IntProvider> heights;  // block_column layers; disk: [radius]
    Rare<Predicate> predicate;         // block_column: allowed_placement; disk: target
    int direction = 1;                 // block_column: +1 up, -1 down
    bool prioritizeTip = false;
    int halfHeight = 0;
    // selectors
    std::vector<const Placed*> choices;
    std::vector<float> chances;
    std::vector<int> weights;
    int totalWeight = 0;
    const Placed* fallback = nullptr;
    // vegetation_patch: providers {ground}, heights {xz_radius, depth}, choices {vegetation}
    const std::vector<bool>* replaceableSet = nullptr;
    bool waterlogged = false;              // waterlogged_vegetation_patch: the ground's top becomes a pool
    int verticalRange = 0, surface = -1;  // -1: on floors (the ground below), +1: on ceilings
    float vegetationChance = 0.0f, extraEdge = 0.0f, extraBottom = 0.0f;
    // huge mushrooms: providers {cap, stem}, predicate (can_place_on), size (foliage radius)
    bool red = false;
    // phase 4. spring: state (the fluid), replaceableSet (valid_blocks), rocks, holes, requiresBelow; block_blob: state, predicate
    // (can_place_on); spike: state, predicate (can_place_on), predicate2 (can_replace); underwater_magma: searchRange, radius, probability;
    // lake: providers {fluid, barrier}, predicate (can_place_feature), predicate2 (air or fluid), predicate3 (barrier); iceberg: state
    // multiface_growth: state (the block), replaceableSet (can_be_placed_on), directions (kDirs indices), probability (chance of
    // spreading), searchRange, sculk (sculk vein's own spreading rules)
    Block state = Block::Air;
    Rare<Predicate> predicate2, predicate3;
    std::vector<int> directions;
    bool sculk = false;
    int rocks = 4, holes = 1, searchRange = 0, radius = 0;
    bool requiresBelow = true;
    float probability = 0.0f;
};

struct Modifier {
    enum class Type {
        Count, Rarity, InSquare, HeightRange, Biome, HeightmapAt, Offset, RandomOffset, Filter, SurfaceWaterDepth, SurfaceRelative, EnvironmentScan, NoiseThreshold, NoiseBased,
        RandomChance, RandomlySelected, CountOnEveryLayer, Fixed, Cuboid
    } type = Type::Count;
    Rare<std::vector<std::array<int, 3>>> positions;  // Fixed
    float probability = 1.0f;        // RandomChance
    Rare<std::vector<Modifier>> options;   // RandomlySelected
    IntProvider count;  // Count; Offset/RandomOffset x (and z for random_offset)
    Rare<IntProvider> y, z;   // Offset/RandomOffset
    int chance = 1;
    Rare<HeightProvider> height;
    Heightmap heightmap = Heightmap::MotionBlocking;
    Rare<Predicate> predicate, allowed;  // Filter / EnvironmentScan target, EnvironmentScan allowed
    int a = 0, b = 0;              // SurfaceWaterDepth: max; SurfaceRelative: min, max; EnvironmentScan: direction (+1 / -1), max steps; NoiseThreshold: below, above
    bool throughAir = false;       // EnvironmentScan: air is searched through and is no target, wherever it is (an End pack scans 32 blocks of it thousands of times a chunk)
    struct Noise {
        double level = 0, factor = 1, offset = 0;
    };
    Rare<Noise> noise;
};

struct Placed {
    std::string name;
    std::vector<Modifier> modifiers;
    std::shared_ptr<const Feature> feature;
    bool runnable = false;  // every modifier understood
};

// The order a java.util.HashSet<BlockPos> gives its positions back in, added in this one.
std::vector<std::array<int, 3>> javaSetOrder(const std::vector<std::array<int, 3>>& added) {
    JavaHashSet set;
    for (const auto& p : added) set.add(p);
    return set.order();
}

// Direction.Plane.HORIZONTAL: north, east, south, west (x, z).
constexpr int kHorizontal[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};
// Direction.values(): down, up, north, south, west, east (the opposite of d is d ^ 1).
constexpr int kDirs[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};

bool heightmapOf(const std::string& name, Heightmap& out) {
    static const std::pair<const char*, Heightmap> kNames[] = {{"WORLD_SURFACE_WG", Heightmap::WorldSurfaceWG}, {"OCEAN_FLOOR_WG", Heightmap::OceanFloorWG},
                                                               {"WORLD_SURFACE", Heightmap::WorldSurface},       {"OCEAN_FLOOR", Heightmap::OceanFloor},
                                                               {"MOTION_BLOCKING", Heightmap::MotionBlocking},   {"MOTION_BLOCKING_NO_LEAVES", Heightmap::MotionBlockingNoLeaves}};
    for (const auto& [n, h] : kNames) {
        if (name == n) {
            out = h;
            return true;
        }
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The set

struct FeatureSet::Impl {
    const BlockRegistry* registry = nullptr;
    const BlockSupport* support = nullptr;
    std::vector<std::uint8_t> solid;        // by state id: BlockStateBase.isSolid
    std::vector<std::uint8_t> motion;       // by state id: blocksMotion (solid, but not cobweb or bamboo sapling)
    const std::vector<bool>* leaves = nullptr;
    const std::vector<bool>* dirt = nullptr;
    const std::vector<bool>* sand = nullptr;
    const std::vector<bool>* bambooGround = nullptr;
    const std::vector<bool>* bambooPodzolReplaceable = nullptr;
    Block bambooTrunk = Block::Air, bambooTopSmall = Block::Air, bambooTopLarge = Block::Air, bambooFinal = Block::Air, podzol = Block::Air;
    int sugarCane = -1, cactus = -1, brownMushroom = -1, redMushroom = -1, frostedIce = -1, leafLitter = -1, vine = -1, lilyPad = -1;
    const std::vector<bool>* logs = nullptr;
    const std::vector<bool>* replaceableByTrees = nullptr;
    Block beeNest = Block::Air;
    std::deque<std::vector<bool>> sets;     // the block sets predicates and rules point at
    std::deque<Placed> placed;              // the top-level placed features (by index of first appearance), then nested ones
    std::size_t topCount = 0;
    std::vector<std::vector<int>> steps;    // per step: top-level placed features in the game's order (the index is the position)
    std::vector<std::vector<std::vector<int>>> biomeSteps;  // per biome, per step: its placed features, by their place in `steps`
    std::vector<std::vector<bool>> biomeHas;                // per biome: which top-level placed features it has (any step)
    std::unordered_map<std::string, const Placed*> byName;  // every placed feature of the data, by name without the namespace
    std::unordered_map<std::string, std::shared_ptr<const Feature>> configuredByName;  // every configured feature, likewise

    // ---- blocks ----
    [[nodiscard]] std::size_t blockOf(Block b) const { return registry->state(b).block; }
    [[nodiscard]] bool in(const std::vector<bool>* set, Block b) const {
        const std::size_t i = blockOf(b);
        return set != nullptr && i < set->size() && (*set)[i];
    }
    [[nodiscard]] bool isSolid(Block b) const { return solid[stateId(b)] != 0; }
    [[nodiscard]] bool water(Block b) const { return registry->state(b).has(kStateWater); }
    [[nodiscard]] bool lava(Block b) const { return registry->state(b).has(kStateLava); }
    // A block with a fluid in it: is that fluid a source? Waterlogged blocks always hold one.
    [[nodiscard]] bool fluidSource(Block b) const {
        const int block = static_cast<int>(blockOf(b));
        if (block != waterBlock && block != lavaBlock) return true;
        return b == registry->defaultState(block);
    }

    // BlockState.canSurvive: sugar cane, cacti and mushrooms here; the plants that need soil (and two-block plants) from BlockSupport.
    [[nodiscard]] bool canSurvive(Block s, int x, int y, int z, const DecorationRegion& region) const {
        const int block = static_cast<int>(blockOf(s));
        const Block below = region.get(x, y - 1, z);
        if (block == sugarCane) {
            if (static_cast<int>(blockOf(below)) == sugarCane) return true;
            if (!in(dirt, below) && !in(sand, below)) return false;
            for (const auto& [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                const Block side = region.get(x + dx, y - 1, z + dz);
                if (water(side) || static_cast<int>(blockOf(side)) == frostedIce) return true;
            }
            return false;
        }
        if (block == cactus) {
            for (const auto& [dx, dz] : {std::pair{1, 0}, std::pair{-1, 0}, std::pair{0, 1}, std::pair{0, -1}}) {
                const Block side = region.get(x + dx, y, z + dz);
                if (isSolid(side) || lava(side)) return false;
            }
            return (static_cast<int>(blockOf(below)) == cactus || in(sand, below)) && !registry->state(region.get(x, y + 1, z)).has(kStateLiquid);
        }
        if (block == lilyPad) {  // WaterlilyBlock.mayPlaceOn: still water or ice below, nothing liquid where it goes
            const bool stillWater = water(below) && registry->state(below).fluidLevel == 0;
            return (stillWater || registry->type(below).name == "ice") && !registry->state(region.get(x, y, z)).has(kStateLiquid);
        }
        if (block == leafLitter) {
            return sturdy(below, 1);
        }
        if (block == brownMushroom || block == redMushroom) {
            // (MushroomBlock: anything that holds the middle of its top face. Its need of the dark is the placed features' own predicate since 26.4.)
            // ponytail: a full block that is not leaves stands in for "supports the centre".
            const auto& under = registry->state(below);
            return (under.has(kStateOpaqueCube) || under.has(kStateFullCollision)) && !in(leaves, below);
        }
        return support == nullptr || support->stands(s, x, y, z, [&region](int ax, int ay, int az) { return region.get(ax, ay, az); });
    }
    // BlockState.isFaceSturdy (`d` an index into kDirs). Without the game's support data, a full opaque cube stands in for it.
    [[nodiscard]] bool sturdy(Block b, int d) const {
        static constexpr int kFace[6] = {3, 2, 5, 4, 1, 0};  // (BlockSupport's order: east, west, up, down, south, north)
        return support != nullptr ? support->sturdy(b, kFace[d]) : registry->state(b).has(kStateOpaqueCube);
    }

    // ---- heightmaps ----
    [[nodiscard]] int height(const DecorationRegion& region, Heightmap h, int x, int z) const {
        if (h == Heightmap::WorldSurfaceWG || h == Heightmap::OceanFloorWG) return region.storedHeight(h, x, z);
        if (!region.insideColumns(x, z)) return kMinY;
        std::int16_t& cached = region.liveHeight(h, x, z);
        if (cached != DecorationRegion::kUnknown) return cached;
        cached = static_cast<std::int16_t>(kMinY);
        for (int y = kMaxY - 1; y >= kMinY; --y) {
            const Block b = region.get(x, y, z);
            bool counts = false;
            switch (h) {
                case Heightmap::WorldSurface: counts = !registry->isAir(b); break;
                case Heightmap::OceanFloor: counts = motion[stateId(b)] != 0; break;
                case Heightmap::MotionBlocking: counts = motion[stateId(b)] != 0 || registry->state(b).has(kStateLiquid) || water(b); break;
                case Heightmap::MotionBlockingNoLeaves: counts = (motion[stateId(b)] != 0 || registry->state(b).has(kStateLiquid) || water(b)) && !in(leaves, b); break;
                default: break;
            }
            if (counts) {
                cached = static_cast<std::int16_t>(y + 1);
                break;
            }
        }
        return cached;
    }

    // ---- predicates, rules, providers ----
    [[nodiscard]] bool test(const Predicate& p, const DecorationRegion& region, int x, int y, int z) const {
        const int px = x + p.offset[0], py = y + p.offset[1], pz = z + p.offset[2];
        switch (p.kind) {
            case Predicate::Kind::True: return true;
            case Predicate::Kind::Blocks: return in(p.blocks, region.get(px, py, pz));
            case Predicate::Kind::Fluids: {
                const Block b = region.get(px, py, pz);
                return ((p.water && water(b)) || (p.lava && lava(b)) || (p.dry && !water(b) && !lava(b))) && (!p.sourceOnly || fluidSource(b));
            }
            case Predicate::Kind::Solid: return isSolid(region.get(px, py, pz));
            case Predicate::Kind::Replaceable: return registry->state(region.get(px, py, pz)).has(kStateReplaceable);
            case Predicate::Kind::WouldSurvive: return canSurvive(p.state, px, py, pz, region);
            case Predicate::Kind::InsideWorld: return py >= dim.levelMinY && py < dim.levelMinY + dim.levelHeight;
            case Predicate::Kind::BelowHeightmap: return py < height(region, p.heightmap, px, pz);
            case Predicate::Kind::Height: return py >= p.volume->min[0] && py <= p.volume->max[0];
            case Predicate::Kind::SturdyFace: return sturdy(region.get(px, py, pz), p.face);
            case Predicate::Kind::AnyOf:
                for (const Predicate& c : p.children) {
                    if (test(c, region, x, y, z)) return true;
                }
                return false;
            case Predicate::Kind::AllOf:
                for (const Predicate& c : p.children) {
                    if (!test(c, region, x, y, z)) return false;
                }
                return true;
            case Predicate::Kind::Not: return !test(p.children[0], region, x, y, z);
            case Predicate::Kind::Volume:
                for (int dx = p.volume->min[0]; dx <= p.volume->max[0]; ++dx) {  // (x, z, y)
                    for (int dz = p.volume->min[2]; dz <= p.volume->max[2]; ++dz) {
                        for (int dy = p.volume->min[1]; dy <= p.volume->max[1]; ++dy) {
                            if (!test(p.children[0], region, x + dx, y + dy, z + dz)) return false;
                        }
                    }
                }
                return true;
        }
        return false;
    }

    [[nodiscard]] bool test(const Rule& rule, Block state, int y, WorldgenRandom& r) const {
        switch (rule.kind) {
            case Rule::Kind::True: return true;
            case Rule::Kind::Blocks: return in(rule.blocks, state);
            case Rule::Kind::State: return state == rule.state;
            case Rule::Kind::RandomBlocks: return in(rule.blocks, state) && r.nextFloat() < rule.probability;
            case Rule::Kind::RandomState: return state == rule.state && r.nextFloat() < rule.probability;
            case Rule::Kind::AnyOf:
                for (const Rule& sub : rule.rules) {
                    if (test(sub, state, y, r)) return true;
                }
                return false;
            case Rule::Kind::AllOf:
                for (const Rule& sub : rule.rules) {
                    if (!test(sub, state, y, r)) return false;
                }
                return true;
            case Rule::Kind::Not: return !test(rule.rules[0], state, y, r);
            case Rule::Kind::Height: return y >= rule.minY && y <= rule.maxY;
        }
        return false;
    }

    [[nodiscard]] Block stateFrom(const Provider& p, WorldgenRandom& r, const DecorationRegion& region, int x, int y, int z) const {
        switch (p.kind) {
            case Provider::Kind::Simple: return p.state;
            case Provider::Kind::Weighted: {
                int i = r.nextInt(p.more->totalWeight);
                for (std::size_t e = 0; e < p.children.size(); ++e) {
                    i -= p.more->weights[e];
                    if (i < 0) return stateFrom(p.children[e], r, region, x, y, z);
                }
                return Block::Air;
            }
            case Provider::Kind::RandomizedInt: {
                const Block s = stateFrom(p.children[0], r, region, x, y, z);
                return registry->with(s, p.more->property, std::to_string(p.more->values.sample(r)));
            }
            case Provider::Kind::Rotated: {
                static const char* const kNames[6] = {"down", "up", "north", "south", "west", "east"};
                const std::string facing = p.more->property.empty() ? kNames[r.nextInt(6)] : p.more->property;
                Block s = stateFrom(p.children[0], r, region, x, y, z);
                const bool upright = facing == "down" || facing == "up";
                for (const BlockProperty& prop : registry->type(s).properties) {
                    if (prop.name == "axis") s = registry->with(s, "axis", upright ? "y" : facing == "north" || facing == "south" ? "z" : "x");
                    if (prop.name == "facing" && (!upright || prop.values.size() == 6)) s = registry->with(s, "facing", facing);
                }
                return s;
            }
            case Provider::Kind::CopyProperties: {  // (BlockState.withPropertiesOf the block that is there)
                Block s = stateFrom(p.children[0], r, region, x, y, z);
                const Block there = region.get(x, y, z);
                if (s == kNoBlock) return s;
                for (const BlockProperty& prop : registry->type(there).properties) {
                    const std::string value(registry->get(there, prop.name));
                    for (const BlockProperty& own : registry->type(s).properties) {
                        if (own.name == prop.name && std::find(own.values.begin(), own.values.end(), value) != own.values.end()) s = registry->with(s, prop.name, value);
                    }
                }
                return s;
            }
            case Provider::Kind::RandomBlock: return p.more->states.empty() ? kNoBlock : p.more->states[static_cast<std::size_t>(r.nextInt(static_cast<int>(p.more->states.size())))];
            case Provider::Kind::RuleBased:
                for (std::size_t i = 0; i < p.more->conditions.size(); ++i) {
                    if (test(p.more->conditions[i], region, x, y, z)) return stateFrom(p.children[i], r, region, x, y, z);
                }
                return p.hasFallback ? stateFrom(p.children.back(), r, region, x, y, z) : kNoBlock;
            case Provider::Kind::Noise:
            case Provider::Kind::NoiseThreshold:
            case Provider::Kind::DualNoise: {  // NoiseProvider, NoiseThresholdProvider, DualNoiseProvider
                const auto index = [](float n, std::size_t count) {
                    return static_cast<std::size_t>(std::clamp((1.0f + n) / 2.0f, 0.0f, 0.9999f) * static_cast<float>(count));
                };
                const auto fast = [&] {
                    const double s = p.more->scale;
                    return p.more->noise->get(x * s, y * s, z * s);
                };
                if (p.kind == Provider::Kind::Noise) return p.more->states[index(fast(), p.more->states.size())];
                if (p.kind == Provider::Kind::NoiseThreshold) {
                    if (fast() < p.more->threshold) return p.more->low[static_cast<std::size_t>(r.nextInt(static_cast<int>(p.more->low.size())))];
                    if (r.nextFloat() < p.more->highChance) return p.more->high[static_cast<std::size_t>(r.nextInt(static_cast<int>(p.more->high.size())))];
                    return p.state;
                }
                const auto slowAt = [&](int sx, int sy, int sz) {
                    return p.more->slow->get(static_cast<double>(static_cast<float>(sx) * p.more->slowScale), static_cast<double>(static_cast<float>(sy) * p.more->slowScale),
                                       static_cast<double>(static_cast<float>(sz) * p.more->slowScale));
                };
                const double fraction = (static_cast<double>(slowAt(x, y, z)) + 1.0) / 2.0;
                const double lo = p.more->varietyLo, hi = p.more->varietyHi + 1;
                const int count = static_cast<int>(fraction < 0.0 ? lo : fraction > 1.0 ? hi : lo + fraction * (hi - lo));
                if (count <= 0) return Block::Air;
                const int selected = static_cast<int>(index(fast(), static_cast<std::size_t>(count)));
                return p.more->states[index(slowAt(x + selected * 54545, y, z + selected * 34234), p.more->states.size())];
            }
        }
        return Block::Air;
    }

    // ---- features ----
    void placeMossyCarpet(DecorationRegion& region, int x, int y, int z) const;
    int mossyCarpet = -1;
    bool placeOre(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const;
    bool placeTree(const TreeConfig& t, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const;
    bool placeFallenTree(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const;
    // `patch`: the writes of the moss patch at a pale oak's foot, a feature of its own: they are not the tree's (first, one past the last).
    void updateLeafDistance(const std::vector<std::array<int, 3>>& logList, std::size_t firstWrite, std::pair<std::size_t, std::size_t> patch, DecorationRegion& region) const;
    void updateEdges(std::size_t firstWrite, std::pair<std::size_t, std::size_t> patch, DecorationRegion& region) const;
    bool placeMangroveRoots(const TreeConfig& t, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz, int trunkY) const;
    // TreeDecorator.place for each decorator: `logs` and `leaves` in the order the game's sets give them, stably sorted by height.
    std::pair<std::size_t, std::size_t> decorate(const std::vector<TreeConfig::Decorator>& decorators, std::size_t first, std::size_t end, const std::vector<std::array<int, 3>>& logs,
                  const std::vector<std::array<int, 3>>& leaves, DecorationRegion& region, WorldgenRandom& r) const;
    Block vineDefault = Block::Air, cocoa = Block::Air, shelfMushroom = Block::Air;
    int shelfMushroomBlock = -1;
    Block creakingHeart = Block::Air, paleMossTip = Block::Air, paleMossMiddle = Block::Air;
    const std::vector<bool>* mushroomReplaceable = nullptr;
    const std::vector<bool>* replaceable = nullptr;
    // ---- phase 4 ----
    const worldgen::BiomeRegistry* biomes = nullptr;
    const StructureSystem* structures = nullptr;  // (fossils and other template features)
    // By state id, bit d set when the collision shape covers the whole face toward Direction d (0 down, 1 up, 2 north, 3 south,
    // 4 west, 5 east). ponytail: the collision shape stands in for the support and occlusion shapes; they differ for a few blocks.
    std::vector<std::uint8_t> faceFull;
    [[nodiscard]] bool fullFace(Block b, int d) const { return ((faceFull[stateId(b)] >> d) & 1) != 0; }
    int waterBlock = -1, packedIceBlock = -1, iceBlock = -1, blueIceBlock = -1, snowLayerBlock = -1;
    Block ice = Block::Air, blueIce = Block::Air, snowLayer = Block::Air, magma = Block::Air;
    const std::vector<bool>* snowCannot = nullptr;
    const std::vector<bool>* snowOverride = nullptr;
    const std::vector<bool>* featuresCannotReplace = nullptr;
    int chestBlock = -1, spawnerBlock = -1, snowBlockBlock = -1;
    Block caveAir = Block::Air, cobblestone = Block::Air, mossyCobblestone = Block::Air, chest = Block::Air, spawner = Block::Air, air = Block::Air,
          waterSource = Block::Air, snowBlock = Block::Air;
    bool placeIceberg(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int z) const;
    bool placeMultiface(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    bool placeGeode(const GeodeConfig& g, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    bool placeSculkPatch(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    const std::vector<bool>* sculkReplaceable = nullptr;
    const std::vector<bool>* sculkReplaceableWorldGen = nullptr;
    const std::vector<bool>* sculkInhibitors = nullptr;
    int sculkVeinBlock = -1;
    SculkVeins sculkVeins;
    Block sculk = Block::Air, sculkVein = Block::Air, sculkSensor = Block::Air, sculkShrieker = Block::Air;
    bool placeSpeleothemCluster(const DripstoneConfig& c, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    bool placeCrevasse(const CrevasseConfig& c, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    bool placeLargeSpeleothem(const DripstoneConfig& c, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    bool placeSpeleothem(const DripstoneConfig& c, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const;
    void growSpeleothem(const DripstoneConfig& c, DecorationRegion& region, int x, int y, int z, bool up, int height, bool merged) const;
    [[nodiscard]] bool speleothemBase(const DripstoneConfig& c, Block b) const { return blockOf(b) == blockOf(c.base) || in(c.replaceable, b); }
    template <class Grow>
    bool placeCoral(bool claw, WorldgenRandom& r, int x, int y, int z, const Grow& grow) const;
    const std::vector<bool>* baseStoneOverworld = nullptr;
    int lavaBlock = -1;
    const std::vector<bool>* fire = nullptr;
    int sculkBlock = -1, sculkCatalystBlock = -1, movingPistonBlock = -1;
    // A water source as a fluid: still water, or a block waterlogged with it.
    [[nodiscard]] bool isWaterSource(Block b) const {
        return water(b) && (static_cast<int>(blockOf(b)) != waterBlock || registry->state(b).fluidLevel == 0);
    }
    bool placeMore(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z,
                   const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const;
    // ---- the Nether and the End (world/features_nether_end.inc) ----
    FeatureDimension dim;
    static constexpr int kNoGround = std::numeric_limits<int>::max();
    [[nodiscard]] int groundAt(const DecorationRegion& region, int x, int y, int z, int layer) const;
    bool placeNetherEnd(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z, std::size_t top,
                        const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const;
    int bedrockBlock = -1, netherWartBlock = -1, chorusPlantBlock = -1, chorusFlowerBlock = -1;
    Block weepingVines = Block::Air, weepingVinesPlant = Block::Air, obsidian = Block::Air, ironBars = Block::Air, bedrock = Block::Air,
          fireState = Block::Air, endGateway = Block::Air, endStone = Block::Air, chorusFlower = Block::Air;
    std::array<Block, 64> chorusPlant{};
    const std::vector<bool>* chorusSupport = nullptr;
    std::vector<bool> deltaBlocked;  // DeltaFeature.CANNOT_REPLACE, by block
    bool trace = std::getenv("FALCON_TREE_TRACE") != nullptr;  // (the compare tool: every tree tried)
    // TreeFeature.validTreePos / TrunkPlacer.isFree.
    [[nodiscard]] bool validTreePos(const DecorationRegion& region, int x, int y, int z) const {
        const Block b = region.get(x, y, z);
        return registry->isAir(b) || in(replaceableByTrees, b);
    }

    bool place(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z, std::size_t top,
               const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const {
        switch (f.type) {
            case Feature::Type::Unsupported:
            case Feature::Type::NoOp: return false;
            case Feature::Type::Ore: return placeOre(f, region, r, x, y, z);
            case Feature::Type::SimpleBlock: {
                const Block s = stateFrom(f.providers[0], r, region, x, y, z);
                if (s == kNoBlock || !canSurvive(s, x, y, z, region)) return false;
                if (support != nullptr && support->isLowerHalf(s)) {  // DoublePlantBlock.placeAt
                    if (!upperHalfFits(*registry, s, region.get(x, y + 1, z))) return false;
                    const auto soaked = [&](Block b, int by) {  // (copyWaterloggedFrom)
                        return registry->get(b, "waterlogged").empty() ? b : registry->with(b, "waterlogged", water(region.get(x, by, z)) ? "true" : "false");
                    };
                    region.set(x, y, z, soaked(s, y));
                    region.set(x, y + 1, z, soaked(support->upperHalf(s), y + 1));
                } else if (support != nullptr && static_cast<int>(blockOf(s)) == mossyCarpet) {
                    placeMossyCarpet(region, x, y, z);
                } else {
                    region.set(x, y, z, s);
                    if (registry->type(s).name == "potent_sulfur") region.addLoot(x, y, z, "geyser:");  // (the game session ticks it)
                }
                return true;
            }
            case Feature::Type::BlockColumn: {
                const std::size_t layers = f.heights.size();
                std::vector<int> heights(layers);
                int total = 0;
                for (std::size_t i = 0; i < layers; ++i) {
                    heights[i] = f.heights[i].sample(r);
                    total += heights[i];
                }
                if (total == 0) return false;
                for (int k = 0; k < total; ++k) {
                    if (!test(f.predicate, region, x, y + f.direction * (k + 1), z)) {  // (from the block after the first)
                        int cut = total - k;
                        const int stepDir = f.prioritizeTip ? 1 : -1;
                        for (int o = f.prioritizeTip ? 0 : static_cast<int>(layers) - 1; o != (f.prioritizeTip ? static_cast<int>(layers) : -1) && cut > 0; o += stepDir) {
                            const int take = std::min(heights[static_cast<std::size_t>(o)], cut);
                            cut -= take;
                            heights[static_cast<std::size_t>(o)] -= take;
                        }
                        break;
                    }
                }
                int at = y;
                for (std::size_t i = 0; i < layers; ++i) {
                    for (int l = 0; l < heights[i]; ++l) {
                        if (const Block s = stateFrom(f.providers[i], r, region, x, at, z); s != kNoBlock) region.set(x, at, z, s);
                        at += f.direction;
                    }
                }
                return true;
            }
            case Feature::Type::Disk: {
                bool placedAny = false;
                const int topY = y + f.halfHeight, bottomY = y - f.halfHeight - 1;
                const int radius = f.heights[0].sample(r);
                for (int pz = z - radius; pz <= z + radius; ++pz) {  // (BlockPos.betweenClosed: x fastest)
                    for (int px = x - radius; px <= x + radius; ++px) {
                        const int dx = px - x, dz = pz - z;
                        if (dx * dx + dz * dz > radius * radius) continue;
                        for (int py = topY; py > bottomY; --py) {
                            if (!test(f.predicate, region, px, py, pz)) continue;
                            if (const Block s = stateFrom(f.providers[0], r, region, px, py, pz); s != kNoBlock) region.set(px, py, pz, s);
                            placedAny = true;
                        }
                    }
                }
                return placedAny;
            }
            case Feature::Type::RandomSelector:
                for (std::size_t i = 0; i < f.choices.size(); ++i) {
                    if (r.nextFloat() < f.chances[i]) return run(*f.choices[i], 0, x, y, z, region, r, top, biomeAt);
                }
                return f.fallback != nullptr && run(*f.fallback, 0, x, y, z, region, r, top, biomeAt);
            case Feature::Type::SimpleRandomSelector: {
                if (f.choices.empty()) return false;
                const int i = r.nextInt(static_cast<int>(f.choices.size()));
                return run(*f.choices[static_cast<std::size_t>(i)], 0, x, y, z, region, r, top, biomeAt);
            }
            case Feature::Type::RandomBooleanSelector: {
                const bool which = r.nextBoolean();
                return run(*f.choices[which ? 0 : 1], 0, x, y, z, region, r, top, biomeAt);
            }
            case Feature::Type::Spring:
            case Feature::Type::FreezeTopLayer:
            case Feature::Type::BlueIce:
            case Feature::Type::BlockBlob:
            case Feature::Type::Vines:
            case Feature::Type::UnderwaterMagma:
            case Feature::Type::Spike:
            case Feature::Type::Lake:
            case Feature::Type::MonsterRoom:
            case Feature::Type::Iceberg: return placeMore(f, region, r, x, y, z, biomeAt);
            case Feature::Type::MultifaceGrowth: return placeMultiface(f, region, r, x, y, z);
            case Feature::Type::Geode: return placeGeode(*f.geode, region, r, x, y, z);
            case Feature::Type::Crevasse: return placeCrevasse(*f.crevasse, region, r, x, y, z);
            case Feature::Type::SpeleothemCluster: return placeSpeleothemCluster(*f.dripstone, region, r, x, y, z);
            case Feature::Type::LargeSpeleothem: return placeLargeSpeleothem(*f.dripstone, region, r, x, y, z);
            case Feature::Type::Speleothem: return placeSpeleothem(*f.dripstone, region, r, x, y, z);
            case Feature::Type::CoralTree:
            case Feature::Type::CoralClaw:
                return placeCoral(f.type == Feature::Type::CoralClaw, r, x, y, z, [&](int cx, int cy, int cz) { return run(*f.choices[0], 0, cx, cy, cz, region, r, top, biomeAt); });
            case Feature::Type::Tree: return placeTree(*f.tree, region, r, x, y, z);
            case Feature::Type::FallenTree: return placeFallenTree(f, region, r, x, y, z);
            case Feature::Type::VegetationPatch: {  // VegetationPatchFeature: a disk of ground (moss, ...) with plants on some of it
                const int rx = f.heights[0].sample(r) + 1;
                const int rz = f.heights[0].sample(r) + 1;
                const int in_ = f.surface, out = -f.surface;  // the step into the surface, and back out of it
                std::vector<std::array<int, 3>> surface;
                for (int dx = -rx; dx <= rx; ++dx) {
                    const bool xEdge = dx == -rx || dx == rx;
                    for (int dz = -rz; dz <= rz; ++dz) {
                        const bool zEdge = dz == -rz || dz == rz;
                        const bool corner = xEdge && zEdge, edge = (xEdge || zEdge) && !corner;
                        if (corner || (edge && !(f.extraEdge != 0.0f && r.nextFloat() <= f.extraEdge))) continue;
                        const int px = x + dx, pz = z + dz;
                        int py = y;
                        for (int n = 0; registry->isAir(region.get(px, py, pz)) && n < f.verticalRange; ++n) py += in_;
                        for (int n = 0; !registry->isAir(region.get(px, py, pz)) && n < f.verticalRange; ++n) py += out;
                        const int gy = py + in_;
                        if (!registry->isAir(region.get(px, py, pz)) || !sturdy(region.get(px, gy, pz), out > 0 ? 1 : 0)) continue;
                        const int depthBase = f.heights[1].sample(r);
                        const int depth = depthBase + (f.extraBottom > 0.0f && r.nextFloat() < f.extraBottom ? 1 : 0);
                        bool ground = true;
                        for (int i = 0, cy = gy; i < depth; ++i) {
                            const Block s = stateFrom(f.providers[0], r, region, px, cy, pz);
                            const Block existing = region.get(px, cy, pz);
                            if (blockOf(s) == blockOf(existing)) continue;
                            if (!in(f.replaceableSet, existing)) {
                                ground = i != 0;
                                break;
                            }
                            region.set(px, cy, pz, s);
                            cy += in_;
                        }
                        if (ground) surface.push_back({px, gy, pz});
                    }
                }
                surface = javaSetOrder(surface);
                if (f.waterlogged) {  // WaterloggedVegetationPatchFeature: water in the ground wherever it is closed in at the sides and below
                    const auto open = [&](const std::array<int, 3>& q) {
                        for (const int d : {2, 5, 3, 4, 0}) {
                            if (!sturdy(region.get(q[0] + kDirs[d][0], q[1] + kDirs[d][1], q[2] + kDirs[d][2]), d ^ 1)) return true;
                        }
                        return false;
                    };
                    std::erase_if(surface, open);
                    surface = javaSetOrder(surface);
                    for (const auto& q : surface) region.set(q[0], q[1], q[2], waterSource);
                }
                for (const auto& q : surface) {
                    if (f.vegetationChance > 0.0f && r.nextFloat() < f.vegetationChance && !f.choices.empty()) {
                        const int vy = q[1] + (f.waterlogged ? 0 : out);  // (in a pool, in the water itself)
                        if (!run(*f.choices[0], 0, q[0], vy, q[2], region, r, top, biomeAt) || !f.waterlogged) continue;
                        const Block s = region.get(q[0], vy, q[2]);
                        if (registry->get(s, "waterlogged") == "false") region.set(q[0], vy, q[2], registry->with(s, "waterlogged", "true"));
                    }
                }
                return !surface.empty();
            }
            case Feature::Type::HugeMushroom: {
                int tall = r.nextInt(3) + 4;
                if (r.nextInt(12) == 0) tall *= 2;
                if (y < kMinY + 1 || y + tall + 1 > kMaxY) return false;
                if (!test(f.predicate, region, x, y - 1, z)) return false;
                const int fr = f.size;
                for (int dy = 0; dy <= tall; ++dy) {  // (the game asks the cap's radius for a height of -1: red ones check the stem only)
                    const int radius = f.red ? 0 : dy <= 3 ? 0 : fr;
                    for (int dx = -radius; dx <= radius; ++dx) {
                        for (int dz = -radius; dz <= radius; ++dz) {
                            const Block b = region.get(x + dx, y + dy, z + dz);
                            if (!registry->isAir(b) && !in(leaves, b)) return false;
                        }
                    }
                }
                const auto put = [&](int px, int py, int pz, Block s) {
                    const Block here = region.get(px, py, pz);
                    if (registry->isAir(here) || in(mushroomReplaceable, here)) region.set(px, py, pz, s);
                };
                const auto faces = [&](Block s, std::initializer_list<std::pair<const char*, bool>> list) {
                    for (const auto& [name, on] : list) {
                        if (registry->get(s, name).empty()) return s;
                    }
                    for (const auto& [name, on] : list) s = registry->with(s, name, on ? "true" : "false");
                    return s;
                };
                if (f.red) {
                    for (int dy = tall - 3; dy <= tall; ++dy) {
                        const int radius = dy < tall ? fr : fr - 1, inner = fr - 2;
                        for (int dx = -radius; dx <= radius; ++dx) {
                            for (int dz = -radius; dz <= radius; ++dz) {
                                const bool xEdge = dx == -radius || dx == radius, zEdge = dz == -radius || dz == radius;
                                if (!(dy >= tall || xEdge != zEdge)) continue;
                                const Block s = stateFrom(f.providers[0], r, region, x, y, z);
                                put(x + dx, y + dy, z + dz,
                                    faces(s, {{"west", dx < -inner}, {"east", dx > inner}, {"north", dz < -inner}, {"south", dz > inner}, {"up", dy >= tall - 1}}));
                            }
                        }
                    }
                } else {
                    for (int dx = -fr; dx <= fr; ++dx) {
                        for (int dz = -fr; dz <= fr; ++dz) {
                            const bool minX = dx == -fr, maxX = dx == fr, minZ = dz == -fr, maxZ = dz == fr;
                            const bool xEdge = minX || maxX, zEdge = minZ || maxZ;
                            if (xEdge && zEdge) continue;
                            const Block s = stateFrom(f.providers[0], r, region, x, y, z);
                            put(x + dx, y + tall, z + dz,
                                faces(s, {{"west", minX || (zEdge && dx == 1 - fr)}, {"east", maxX || (zEdge && dx == fr - 1)},
                                          {"north", minZ || (xEdge && dz == 1 - fr)}, {"south", maxZ || (xEdge && dz == fr - 1)}}));
                        }
                    }
                }
                for (int dy = 0; dy < tall; ++dy) put(x, y + dy, z, stateFrom(f.providers[1], r, region, x, y, z));
                return true;
            }
            case Feature::Type::Bamboo: {  // BambooFeature: a stalk of 5 to 16, sometimes on a disk of podzol
                if (!registry->isAir(region.get(x, y, z))) return false;
                if (!in(bambooGround, region.get(x, y - 1, z))) return true;
                const int tall = r.nextInt(12) + 5;
                if (r.nextFloat() < f.discardOnAir) {
                    const int radius = r.nextInt(4) + 1;
                    for (int px = x - radius; px <= x + radius; ++px) {
                        for (int pz = z - radius; pz <= z + radius; ++pz) {
                            if ((px - x) * (px - x) + (pz - z) * (pz - z) > radius * radius) continue;
                            const int py = height(region, Heightmap::WorldSurface, px, pz) - 1;
                            if (in(bambooPodzolReplaceable, region.get(px, py, pz))) region.set(px, py, pz, podzol);
                        }
                    }
                }
                int tip = y;
                for (int i = 0; i < tall && registry->isAir(region.get(x, tip, z)); ++i) region.set(x, tip++, z, bambooTrunk);
                if (tip - y >= 3) {
                    region.set(x, tip, z, bambooFinal);
                    region.set(x, tip - 1, z, bambooTopLarge);
                    region.set(x, tip - 2, z, bambooTopSmall);
                }
                return true;
            }
            case Feature::Type::RootSystem: {  // RootSystemFeature: a tree (or a spring) up the shaft above, rooted dirt down to here
                const RootConfig& c = *f.roots;
                if (!registry->isAir(region.get(x, y, z))) return false;
                const auto spaceForTree = [&](int px, int py, int pz) {
                    for (int i = 1; i <= c.requiredVerticalSpace; ++i) {
                        const Block b = region.get(px, py + i, pz);
                        if (!registry->isAir(b) && !(i < c.allowedWater && water(b))) return false;
                    }
                    if (c.levelTestDistance > 0) {
                        for (const int d : {3, 4, 2, 5}) {  // (Direction.from2DDataValue: south, west, north, east)
                            const int cx = px + kDirs[d][0] * c.levelTestDistance, cz = pz + kDirs[d][2] * c.levelTestDistance;
                            if (registry->isAir(region.get(cx, py - c.maxLevelDeviation, cz)) || !registry->isAir(region.get(cx, py + c.maxLevelDeviation, cz))) return false;
                        }
                    }
                    return true;
                };
                const auto twoRolls = [&r](int bound) {
                    const int a = r.nextInt(bound);
                    return a - r.nextInt(bound);
                };
                bool grown = false;
                for (int i = 0, py = y; i < c.rootColumnMaxHeight; ++i) {
                    ++py;
                    if (height(region, Heightmap::WorldSurface, x, z) < py) break;
                    if (!test(c.allowedTreePosition, region, x, py, z) || !spaceForTree(x, py, z)) continue;
                    const Block below = region.get(x, py - 1, z);
                    if (lava(below) || !isSolid(below)) break;
                    if (run(*c.tree, 0, x, py, z, region, r, top, biomeAt)) {
                        for (int level = y; level < y + i; ++level) {
                            for (int a = 0; a < c.rootAttempts; ++a) {
                                const int dx = twoRolls(c.rootRadius);
                                const int dz = twoRolls(c.rootRadius);
                                if (in(c.rootReplaceable, region.get(x + dx, level, z + dz))) {
                                    region.set(x + dx, level, z + dz, stateFrom(c.rootProvider, r, region, x + dx, level, z + dz));
                                }
                            }
                        }
                        grown = true;
                        break;
                    }
                }
                if (grown) {
                    for (int a = 0; a < c.hangingAttempts; ++a) {
                        const int dx = twoRolls(c.hangingRadius);
                        const int dy = twoRolls(c.hangingSpan);
                        const int dz = twoRolls(c.hangingRadius);
                        const int px = x + dx, py = y + dy, pz = z + dz;
                        if (!registry->isAir(region.get(px, py, pz))) continue;
                        const Block s = stateFrom(c.hangingProvider, r, region, px, py, pz);
                        if (canSurvive(s, px, py, pz, region) && fullFace(region.get(px, py + 1, pz), 0)) region.set(px, py, pz, s);
                    }
                }
                return true;
            }
            case Feature::Type::SculkPatch: return placeSculkPatch(f, region, r, x, y, z);
            case Feature::Type::BlockPile: {  // BlockPileFeature (hay, melons, pumpkins, snow and ice in villages)
                if (y < kMinY + 5) return false;
                const int rx = 2 + r.nextInt(2);
                const int rz = 2 + r.nextInt(2);
                const int path = registry->findBlock("dirt_path").value_or(-1);
                for (int pz = z - rz; pz <= z + rz; ++pz) {  // (BlockPos.betweenClosed: x fastest, then y)
                    for (int py = y; py <= y + 1; ++py) {
                        for (int px = x - rx; px <= x + rx; ++px) {
                            const float distance = static_cast<float>((x - px) * (x - px) + (z - pz) * (z - pz));
                            const float a = r.nextFloat() * 10.0f;
                            const float threshold = a - r.nextFloat() * 6.0f;
                            if (!(distance <= threshold || static_cast<double>(r.nextFloat()) < 0.031)) continue;
                            if (!registry->isAir(region.get(px, py, pz))) continue;
                            const Block support = region.get(px, py - 1, pz);
                            const bool allowed = static_cast<int>(blockOf(support)) == path ? r.nextBoolean() : fullFace(support, 1);
                            if (allowed) region.set(px, py, pz, stateFrom(f.providers[0], r, region, px, py, pz));
                        }
                    }
                }
                return true;
            }
            case Feature::Type::StructureTemplate: return structures != nullptr && structures->placeFeature(f.prepared.get(), region, r, x, y, z);
            case Feature::Type::HugeFungus:
            case Feature::Type::Delta:
            case Feature::Type::ReplaceBlobs:
            case Feature::Type::ScatteredOre:
            case Feature::Type::NeighborSpread:
            case Feature::Type::Pillar:
            case Feature::Type::PatchySquare:
            case Feature::Type::SteppedColumns:
            case Feature::Type::EndSpike:
            case Feature::Type::EndPlatform:
            case Feature::Type::EndGateway:
            case Feature::Type::ChorusPlant:
            case Feature::Type::EndIsland: return placeNetherEnd(f, region, r, x, y, z, top, biomeAt);
            case Feature::Type::ReplaceSingleBlock: {  // ReplaceBlockFeature: the first target that fits the block there
                const Block there = region.get(x, y, z);
                for (const Feature::Target& t : f.targets) {
                    if (!test(t.rule, there, y, r)) continue;
                    region.set(x, y, z, t.state);
                    break;
                }
                return true;
            }
            case Feature::Type::FillLayer:  // FillLayerFeature: 16 x 16 of the layer `size` above the bottom, where it is air
                for (int dx = 0; dx < 16; ++dx) {
                    for (int dz = 0; dz < 16; ++dz) {
                        if (registry->isAir(region.get(x + dx, dim.levelMinY + f.size, z + dz))) region.set(x + dx, dim.levelMinY + f.size, z + dz, f.state);
                    }
                }
                return true;
            case Feature::Type::VoidStartPlatform: {  // VoidStartPlatformFeature: stone within 16 of (8, 3, 8) above the origin, cobblestone in its middle
                const int cx = x >> 4, cz = z >> 4;
                if (std::max(std::abs(cx), std::abs(cz)) > 1) return true;
                for (int pz = cz * 16; pz < cz * 16 + 16; ++pz) {
                    for (int px = cx * 16; px < cx * 16 + 16; ++px) {
                        if (std::max(std::abs(px - 8), std::abs(pz - 8)) <= 16) region.set(px, y + 3, pz, px == 8 && pz == 8 ? cobblestone : f.state);
                    }
                }
                return true;
            }
            case Feature::Type::Sequence:  // (stops at the first that places nothing)
                for (const Placed* c : f.choices) {
                    if (!run(*c, 0, x, y, z, region, r, top, biomeAt)) return false;
                }
                return true;
            case Feature::Type::Overlay: {
                bool any = false;
                for (const Placed* c : f.choices) any |= run(*c, 0, x, y, z, region, r, top, biomeAt);
                return any;
            }
            case Feature::Type::WeightedSelector: {
                if (f.totalWeight <= 0) return false;
                int i = r.nextInt(f.totalWeight);
                for (std::size_t e = 0; e < f.choices.size(); ++e) {
                    i -= f.weights[e];
                    if (i < 0) return run(*f.choices[e], 0, x, y, z, region, r, top, biomeAt);
                }
                return false;
            }
        }
        return false;
    }

    // PlacedFeature.placeWithContext: the modifiers as a lazy stream, depth first, then the feature at each position. `top`: the top-level
    // placed feature (the biome filter's "topFeature").
    bool run(const Placed& p, std::size_t m, int x, int y, int z, DecorationRegion& region, WorldgenRandom& r, std::size_t top,
             const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const {
        if (m == p.modifiers.size()) {
            const bool placedIt = place(*p.feature, region, r, x, y, z, top, biomeAt);
            if (trace && (p.feature->type == Feature::Type::Tree || p.feature->type == Feature::Type::FallenTree)) {
                std::printf("[tree] %d,%d %s %d,%d,%d %d\n", region.chunkX(), region.chunkZ(), p.name.c_str(), x, y, z, placedIt ? 1 : 0);
            }
            return placedIt;
        }
        return apply(p.modifiers[m], x, y, z, region, r, top, biomeAt, [&](int nx, int ny, int nz) { return run(p, m + 1, nx, ny, nz, region, r, top, biomeAt); });
    }

    // One placement modifier at a position: `next` takes each position it gives.
    template <class Next>
    bool apply(const Modifier& mod, int x, int y, int z, DecorationRegion& region, WorldgenRandom& r, std::size_t top,
               const std::function<worldgen::BiomeId(int, int, int)>& biomeAt, const Next& next) const {
        bool any = false;
        switch (mod.type) {
            case Modifier::Type::RandomChance: return r.nextFloat() < mod.probability && next(x, y, z);
            case Modifier::Type::RandomlySelected: {
                const int i = r.nextInt(static_cast<int>(mod.options->size()));
                return apply((*mod.options)[static_cast<std::size_t>(i)], x, y, z, region, r, top, biomeAt, next);
            }
            case Modifier::Type::Count: {
                const int n = mod.count.sample(r);
                for (int i = 0; i < n; ++i) any |= next(x, y, z);
                return any;
            }
            case Modifier::Type::Rarity: return r.nextFloat() < 1.0f / static_cast<float>(mod.chance) && next(x, y, z);
            case Modifier::Type::CountOnEveryLayer: {  // CountOnEveryLayerPlacement: every position is found first, then each goes on
                std::vector<std::array<int, 3>> found;
                for (int layer = 0;; ++layer) {
                    bool onLayer = false;
                    for (int j = 0; j < mod.count.sample(r); ++j) {  // (the count is drawn again at every test, as in the game)
                        const int nx = r.nextInt(16) + x;
                        const int nz = r.nextInt(16) + z;
                        const int g = groundAt(region, nx, height(region, Heightmap::MotionBlocking, nx, nz), nz, layer);
                        if (g == kNoGround) continue;
                        found.push_back({nx, g, nz});
                        onLayer = true;
                    }
                    if (!onLayer) break;
                }
                for (const auto& p : found) any |= next(p[0], p[1], p[2]);
                return any;
            }
            case Modifier::Type::Fixed:  // FixedPlacement: the listed positions in this chunk
                for (const auto& p : *mod.positions) {
                    if ((p[0] >> 4) == (x >> 4) && (p[2] >> 4) == (z >> 4)) any |= next(p[0], p[1], p[2]);
                }
                return any;
            case Modifier::Type::Cuboid: {  // CuboidPlacement: a box from here, with or without its edges and its inside
                const int h = mod.y->sample(r), w = mod.count.sample(r), d = mod.count.sample(r);
                for (int i = 0; i < w; ++i) {
                    for (int j = 0; j < h; ++j) {
                        for (int k = 0; k < d; ++k) {
                            const int sides = (i == 0 || i == w - 1) + (j == 0 || j == h - 1) + (k == 0 || k == d - 1);
                            if ((sides >= 2 && mod.a == 0) || (sides == 0 && mod.b == 0)) continue;
                            any |= next(x + i, y + j, z + k);
                        }
                    }
                }
                return any;
            }
            case Modifier::Type::InSquare: {
                const int nx = r.nextInt(16) + x;
                const int nz = r.nextInt(16) + z;
                return next(nx, y, nz);
            }
            case Modifier::Type::HeightRange: return next(x, mod.height->sample(r), z);
            case Modifier::Type::Biome: {
                // (BiomeFilter; ChunkAccess.getBiome: above the world the biome is that of its top block. Emeralds are tried up to y 480.)
                const worldgen::BiomeId b = biomeAt(x, std::clamp(y, dim.levelMinY, dim.levelMinY + dim.levelHeight - 1), z);
                return b < biomeHas.size() && top < biomeHas[b].size() && biomeHas[b][top] && next(x, y, z);
            }
            case Modifier::Type::HeightmapAt: {
                const int h = height(region, mod.heightmap, x, z);
                return h > dim.levelMinY && next(x, h, z);
            }
            case Modifier::Type::Offset:
            case Modifier::Type::RandomOffset: {
                const int nx = x + mod.count.sample(r);
                const int ny = y + mod.y->sample(r);
                const int nz = z + (mod.type == Modifier::Type::Offset ? *mod.z : mod.count).sample(r);
                return next(nx, ny, nz);
            }
            case Modifier::Type::Filter: return test(mod.predicate, region, x, y, z) && next(x, y, z);
            case Modifier::Type::SurfaceWaterDepth:
                return height(region, Heightmap::WorldSurface, x, z) - height(region, Heightmap::OceanFloor, x, z) <= mod.a && next(x, y, z);
            case Modifier::Type::SurfaceRelative: {
                const std::int64_t h = height(region, mod.heightmap, x, z);
                return h + mod.a <= y && y <= h + mod.b && next(x, y, z);
            }
            case Modifier::Type::EnvironmentScan: {
                int sy = y;
                if (!test(mod.allowed, region, x, sy, z)) return false;
                for (int i = 0; i < mod.b; ++i) {
                    if (mod.throughAir && region.get(x, sy, z) == Block::Air) {  // (nothing to stop at, and on it goes)
                        sy += mod.a;
                        if (sy < kMinY || sy >= kMaxY) return false;
                        if (region.get(x, sy, z) != Block::Air && !test(mod.allowed, region, x, sy, z)) break;
                        continue;
                    }
                    if (test(mod.predicate, region, x, sy, z)) return next(x, sy, z);
                    sy += mod.a;
                    if (sy < kMinY || sy >= kMaxY) return false;
                    if (!test(mod.allowed, region, x, sy, z)) break;
                }
                return test(mod.predicate, region, x, sy, z) && next(x, sy, z);
            }
            case Modifier::Type::NoiseThreshold:
            case Modifier::Type::NoiseBased: {
                const worldgen::BiomeTemperatureNoise& noise = worldgen::BiomeTemperatureNoise::instance();
                int n = 0;
                if (mod.type == Modifier::Type::NoiseThreshold) {
                    n = noise.biomeInfo(static_cast<double>(x) / 200.0, static_cast<double>(z) / 200.0) < mod.noise->level ? mod.a : mod.b;
                } else {
                    const double d = noise.biomeInfo(static_cast<double>(x) / mod.noise->factor, static_cast<double>(z) / mod.noise->factor);
                    n = static_cast<int>(std::ceil((d + mod.noise->offset) * static_cast<double>(mod.a)));
                }
                for (int i = 0; i < n; ++i) any |= next(x, y, z);
                return any;
            }
        }
        return false;
    }
};

// TreeFeature.place / doPlace, the trunk and foliage placers and the decorators done so far (docs/decoration-pipeline.md).
bool FeatureSet::Impl::placeTree(const TreeConfig& t, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    if (t.trunkType == TreeConfig::Trunk::Unsupported || t.foliageType == TreeConfig::Foliage::Unsupported) return false;
    // (two draws in separate declarations: in one `a + b` expression C++ may take them in either order, and MSVC took them backwards)
    const int trunkA = r.nextInt(t.randA + 1), trunkB = r.nextInt(t.randB + 1);
    const int trunkHeight = t.baseHeight + trunkA + trunkB;
    const std::size_t firstWrite = region.writes().size();
    int foliageHeight = t.foliageHeight;  // FoliagePlacer.foliageHeight
    switch (t.foliageType) {
        case TreeConfig::Foliage::Acacia: foliageHeight = 0; break;
        case TreeConfig::Foliage::DarkOak: foliageHeight = 4; break;
        case TreeConfig::Foliage::Spruce: foliageHeight = std::max(4, trunkHeight - t.heightRoll.sample(r)); break;
        case TreeConfig::Foliage::Pine:
        case TreeConfig::Foliage::MegaPine:
        case TreeConfig::Foliage::RandomSpread:
        case TreeConfig::Foliage::Cherry:
        case TreeConfig::Foliage::Poplar: foliageHeight = t.heightRoll.sample(r); break;
        default: break;
    }
    int foliageRadius = t.radius.sample(r);
    if (t.foliageType == TreeConfig::Foliage::Pine) foliageRadius += r.nextInt(std::max(trunkHeight - foliageHeight + 1, 1));
    // The mangrove's trunk starts above its roots.
    const int rootY = oy;
    if (t.hasRoots) oy += t.trunkOffsetY.sample(r);
    if (std::min(rootY, oy) < kMinY + 1 || std::max(rootY, oy) + trunkHeight + 1 > kMaxY) return false;
    const auto growsThrough = [&](Block b) { return t.growThrough != nullptr && in(t.growThrough, b); };
    // getMaxFreeTreeHeight
    int maxFree = trunkHeight;
    for (int i = 0; i <= trunkHeight + 1 && maxFree == trunkHeight; ++i) {
        const int j = t.sizeAt(trunkHeight, i);
        for (int k = -j; k <= j && maxFree == trunkHeight; ++k) {
            for (int l = -j; l <= j; ++l) {
                const Block b = region.get(ox + k, oy + i, oz + l);
                const bool free = registry->isAir(b) || in(replaceableByTrees, b) || in(logs, b) || growsThrough(b);
                if (!free || (!t.ignoreVines && static_cast<int>(blockOf(b)) == vine)) {
                    maxFree = i - 2;
                    break;
                }
            }
        }
    }
    if (!(maxFree >= trunkHeight || (t.minClipped >= 0 && maxFree >= t.minClipped))) return false;
    if (t.hasRoots && !placeMangroveRoots(t, region, r, ox, rootY, oz, oy)) return false;

    std::vector<std::array<int, 3>> logList, leafList;
    const auto setLog = [&](int x, int y, int z, Block s) {
        region.set(x, y, z, s);
        logList.push_back({x, y, z});
    };
    const auto placeLog = [&](int x, int y, int z, const char* axis = nullptr) {
        if (!validTreePos(region, x, y, z) && !growsThrough(region.get(x, y, z))) return false;
        Block s = stateFrom(t.trunk, r, region, x, y, z);
        if (axis != nullptr) s = registry->with(s, "axis", axis);
        setLog(x, y, z, s);
        return true;
    };
    const auto belowTrunk = [&](int x, int y, int z) {
        if (!t.hasBelow) return;
        const Block s = stateFrom(t.below, r, region, x, y, z);
        if (s != kNoBlock) setLog(x, y, z, s);
    };
    struct Attachment {
        int x, y, z, radiusOffset;
        bool doubleTrunk;
    };
    std::vector<Attachment> attachments;

    switch (t.trunkType) {
        case TreeConfig::Trunk::Straight:
            belowTrunk(ox, oy - 1, oz);
            for (int i = 0; i < maxFree; ++i) placeLog(ox, oy + i, oz);
            attachments.push_back({ox, oy + maxFree, oz, 0, false});
            break;
        case TreeConfig::Trunk::Fancy: {
            const int height = maxFree + 2;
            const int trunkTop = static_cast<int>(std::floor(static_cast<double>(height) * 0.618));
            belowTrunk(ox, oy - 1, oz);
            const int branchTop = oy + trunkTop;
            struct Coords {
                int x, y, z, branchBase;
            };
            std::vector<Coords> coords{{ox, oy + height - 5, oz, branchTop}};
            const auto treeShape = [](int h, int y) {
                if (static_cast<float>(y) < static_cast<float>(h) * 0.3f) return -1.0f;
                const float half = static_cast<float>(h) / 2.0f, d = half - static_cast<float>(y);
                float w = static_cast<float>(std::sqrt(static_cast<double>(half * half - d * d)));
                if (d == 0.0f) w = half;
                else if (std::fabs(d) >= half) return 0.0f;
                return w * 0.5f;
            };
            // FancyTrunkPlacer.makeLimb: place, or only check that the line is free.
            const auto limb = [&](int ax, int ay, int az, int bx, int by, int bz, bool place) {
                if (!place && ax == bx && ay == by && az == bz) return true;
                const int cx = bx - ax, cy = by - ay, cz = bz - az;
                const int steps = std::max({std::abs(cx), std::abs(cy), std::abs(cz)});
                const float fx = static_cast<float>(cx) / static_cast<float>(steps), fy = static_cast<float>(cy) / static_cast<float>(steps),
                            fz = static_cast<float>(cz) / static_cast<float>(steps);
                for (int j = 0; j <= steps; ++j) {
                    const int dx = ax + static_cast<int>(std::floor(0.5f + static_cast<float>(j) * fx));
                    const int dy = ay + static_cast<int>(std::floor(0.5f + static_cast<float>(j) * fy));
                    const int dz = az + static_cast<int>(std::floor(0.5f + static_cast<float>(j) * fz));
                    if (place) {
                        const int ix = std::abs(dx - ax), iz = std::abs(dz - az), most = std::max(ix, iz);
                        placeLog(dx, dy, dz, most > 0 ? (ix == most ? "x" : "z") : "y");
                    } else {
                        const Block b = region.get(dx, dy, dz);
                        if (!(registry->isAir(b) || in(replaceableByTrees, b) || in(logs, b))) return false;
                    }
                }
                return true;
            };
            for (int n = height - 5; n >= 0; --n) {
                const float shape = treeShape(height, n);
                if (shape < 0.0f) continue;
                for (int o = 0; o < 1; ++o) {  // (the game's Math.min(1, ...): one limb a layer)
                    const double reach = 1.0 * static_cast<double>(shape) * (static_cast<double>(r.nextFloat()) + 0.328);
                    const double angle = static_cast<double>(r.nextFloat() * 2.0f) * 3.141592653589793;
                    const int bx = ox + static_cast<int>(std::floor(reach * std::sin(angle) + 0.5));
                    const int by = oy + n - 1;
                    const int bz = oz + static_cast<int>(std::floor(reach * std::cos(angle) + 0.5));
                    if (!limb(bx, by, bz, bx, by + 5, bz, false)) continue;
                    const int dx = ox - bx, dz = oz - bz;
                    const double base = static_cast<double>(by) - std::sqrt(static_cast<double>(dx * dx + dz * dz)) * 0.381;
                    const int baseY = base > static_cast<double>(branchTop) ? branchTop : static_cast<int>(base);
                    if (limb(ox, baseY, oz, bx, by, bz, false)) coords.push_back({bx, by, bz, baseY});
                }
            }
            limb(ox, oy, oz, ox, oy + trunkTop, oz, true);
            for (const Coords& c : coords) {  // makeBranches
                if (!(ox == c.x && c.branchBase == c.y && oz == c.z) && static_cast<double>(c.branchBase - oy) >= static_cast<double>(height) * 0.2) {
                    limb(ox, c.branchBase, oz, c.x, c.y, c.z, true);
                }
            }
            for (const Coords& c : coords) {
                if (static_cast<double>(c.branchBase - oy) >= static_cast<double>(height) * 0.2) attachments.push_back({c.x, c.y, c.z, 0, false});
            }
            break;
        }
        case TreeConfig::Trunk::DarkOak: {
            belowTrunk(ox, oy - 1, oz);
            belowTrunk(ox + 1, oy - 1, oz);
            belowTrunk(ox, oy - 1, oz + 1);
            belowTrunk(ox + 1, oy - 1, oz + 1);
            static constexpr int kDirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // north, east, south, west
            const int dir = r.nextInt(4);
            const int bendAt = maxFree - r.nextInt(4);
            int bend = 2 - r.nextInt(3);
            int x = ox, z = oz;
            const int top = oy + maxFree - 1;
            for (int q = 0; q < maxFree; ++q) {
                if (q >= bendAt && bend > 0) {
                    x += kDirs[dir][0];
                    z += kDirs[dir][1];
                    --bend;
                }
                const int y = oy + q;
                const Block b = region.get(x, y, z);
                if (registry->isAir(b) || in(leaves, b)) {
                    placeLog(x, y, z);
                    placeLog(x + 1, y, z);
                    placeLog(x, y, z + 1);
                    placeLog(x + 1, y, z + 1);
                }
            }
            attachments.push_back({x, top, z, 0, true});
            for (int q = -1; q <= 2; ++q) {
                for (int w = -1; w <= 2; ++w) {
                    if ((q < 0 || q > 1 || w < 0 || w > 1) && r.nextInt(3) <= 0) {
                        const int length = r.nextInt(3) + 2;
                        for (int k = 0; k < length; ++k) placeLog(ox + q, top - k - 1, oz + w);
                        attachments.push_back({ox + q, top, oz + w, 0, false});
                    }
                }
            }
            break;
        }
        case TreeConfig::Trunk::Giant:
        case TreeConfig::Trunk::MegaJungle: {
            for (int q = 0; q < 4; ++q) belowTrunk(ox + (q & 1), oy - 1, oz + (q >> 1));
            for (int i = 0; i < maxFree; ++i) {
                placeLog(ox, oy + i, oz);
                if (i < maxFree - 1) {
                    placeLog(ox + 1, oy + i, oz);
                    placeLog(ox + 1, oy + i, oz + 1);
                    placeLog(ox, oy + i, oz + 1);
                }
            }
            attachments.push_back({ox, oy + maxFree, oz, 0, true});
            if (t.trunkType == TreeConfig::Trunk::Giant) break;
            // The jungle giant's side branches: five logs out along a random angle, each with a small crown.
            for (int i = maxFree - 2 - r.nextInt(4); i > maxFree / 2;) {
                const float angle = r.nextFloat() * 6.2831855f;
                int bx = 0, bz = 0;
                for (int l = 0; l < 5; ++l) {
                    bx = static_cast<int>(1.5f + mthCos(static_cast<double>(angle)) * static_cast<float>(l));
                    bz = static_cast<int>(1.5f + mthSin(static_cast<double>(angle)) * static_cast<float>(l));
                    placeLog(ox + bx, oy + i - 3 + l / 2, oz + bz);
                }
                attachments.push_back({ox + bx, oy + i, oz + bz, -2, false});
                i -= 2 + r.nextInt(4);
            }
            break;
        }
        case TreeConfig::Trunk::Forking: {  // acacia: the trunk leans one way near the top, and may fork off another way
            belowTrunk(ox, oy - 1, oz);
            const int lean = r.nextInt(4);
            const int leanFrom = maxFree - r.nextInt(4) - 1;
            int leanSteps = 3 - r.nextInt(3);
            int x = ox, z = oz, top = 0;
            bool any = false;
            for (int i = 0; i < maxFree; ++i) {
                if (i >= leanFrom && leanSteps > 0) {
                    x += kHorizontal[lean][0];
                    z += kHorizontal[lean][1];
                    --leanSteps;
                }
                if (placeLog(x, oy + i, z)) {
                    any = true;
                    top = oy + i + 1;
                }
            }
            if (any) attachments.push_back({x, top, z, 1, false});
            x = ox;
            z = oz;
            const int fork = r.nextInt(4);
            if (fork != lean) {
                const int forkFrom = leanFrom - r.nextInt(2) - 1;
                int forkSteps = 1 + r.nextInt(3);
                any = false;
                for (int i = forkFrom; i < maxFree && forkSteps > 0; ++i, --forkSteps) {
                    if (i < 1) continue;
                    x += kHorizontal[fork][0];
                    z += kHorizontal[fork][1];
                    if (placeLog(x, oy + i, z)) {
                        any = true;
                        top = oy + i + 1;
                    }
                }
                if (any) attachments.push_back({x, top, z, 0, false});
            }
            break;
        }
        case TreeConfig::Trunk::Bending: {  // azalea: up, a step sideways near the top, then a bent arm; leaves along all of it
            const int dir = r.nextInt(4);
            const int top = maxFree - 1;
            int x = ox, y = oy, z = oz;
            belowTrunk(x, y - 1, z);
            for (int j = 0; j <= top; ++j) {
                if (j + 1 >= top + r.nextInt(2)) {
                    x += kHorizontal[dir][0];
                    z += kHorizontal[dir][1];
                }
                placeLog(x, y, z);
                if (j >= t.minHeightForLeaves) attachments.push_back({x, y, z, 0, false});
                ++y;
            }
            const int bend = t.bendLength.sample(r);
            for (int k = 0; k <= bend; ++k) {
                placeLog(x, y, z);
                attachments.push_back({x, y, z, 0, false});
                x += kHorizontal[dir][0];
                z += kHorizontal[dir][1];
            }
            break;
        }
        case TreeConfig::Trunk::Cherry: {
            belowTrunk(ox, oy - 1, oz);
            const int first = std::max(0, maxFree - 1 + r.nextIntBetweenInclusive(t.branchStartMin, t.branchStartMax));
            int second = std::max(0, maxFree - 1 + r.nextIntBetweenInclusive(t.branchStartMin, t.branchStartMax - 1));
            if (second >= first) ++second;
            const int count = t.branchCount.sample(r);
            const bool middle = count == 3, both = count >= 2;
            const int trunk = middle ? maxFree : both ? std::max(first, second) + 1 : first + 1;
            for (int i = 0; i < trunk; ++i) placeLog(ox, oy + i, oz);
            if (middle) attachments.push_back({ox, oy + trunk, oz, 0, false});
            const int dir = r.nextInt(4);
            const char* sideways = kHorizontal[dir][0] != 0 ? "x" : "z";
            // A branch: one or two logs out, then towards its end, each step up/down with the chance of how much height is left.
            const auto branch = [&](int d, int from, bool middleContinues) {
                int x = ox, y = oy + from, z = oz;
                const int endOffset = maxFree - 1 + t.branchEnd.sample(r);
                const bool extend = middleContinues || endOffset < from;
                const int distance = t.branchLength.sample(r) + (extend ? 1 : 0);
                const int ex = ox + kHorizontal[d][0] * distance, ey = oy + endOffset, ez = oz + kHorizontal[d][1] * distance;
                for (int k = 0; k < (extend ? 2 : 1); ++k) {
                    x += kHorizontal[d][0];
                    z += kHorizontal[d][1];
                    placeLog(x, y, z, sideways);
                }
                const int vertical = ey > y ? 1 : -1;
                while (true) {
                    const int left = std::abs(x - ex) + std::abs(y - ey) + std::abs(z - ez);
                    if (left == 0) break;
                    const float chance = static_cast<float>(std::abs(ey - y)) / static_cast<float>(left);
                    if (r.nextFloat() < chance) {
                        y += vertical;
                        placeLog(x, y, z);
                    } else {
                        x += kHorizontal[d][0];
                        z += kHorizontal[d][1];
                        placeLog(x, y, z, sideways);
                    }
                }
                attachments.push_back({ex, ey + 1, ez, 0, false});
            };
            branch(dir, first, first < trunk - 1);
            if (both) branch((dir + 2) & 3, second, second < trunk - 1);
            break;
        }
        case TreeConfig::Trunk::Poplar: {  // a straight trunk with a few short side logs at one height
            belowTrunk(ox, oy - 1, oz);
            const int branchesAt = maxFree - t.aboveBranches.sample(r);
            for (int i = 0; i < maxFree; ++i) {
                placeLog(ox, oy + i, oz);
                // All six directions shuffled (down, up, north, south, west, east), then the four horizontal ones kept, in that order.
                static constexpr int kAll[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
                std::array<int, 6> order{0, 1, 2, 3, 4, 5};
                for (int k = 6; k > 1; --k) std::swap(order[static_cast<std::size_t>(k - 1)], order[static_cast<std::size_t>(r.nextInt(k))]);
                if (branchesAt - 1 != i) continue;
                const int branches = t.branchAmount.sample(r);
                int done = 0;
                for (const int o : order) {
                    if (kAll[o][1] != 0) continue;
                    if (done++ >= branches) break;
                    placeLog(ox + kAll[o][0], oy + i, oz + kAll[o][2], kAll[o][0] != 0 ? "x" : "z");
                }
            }
            attachments.push_back({ox, oy + branchesAt, oz, 0, false});
            break;
        }
        case TreeConfig::Trunk::UpwardsBranching:  // mangroves: a straight trunk; some of its logs grow a branch that climbs sideways
            for (int h = 0; h < maxFree; ++h) {
                const int cy = oy + h;
                if (placeLog(ox, cy, oz) && h < maxFree - 1 && r.nextFloat() < t.branchProbability) {
                    const int dir = r.nextInt(4);
                    const int length = t.extraBranchLength.sample(r);
                    const int shorter = t.extraBranchLength.sample(r);
                    const int from = std::max(0, length - shorter - 1);
                    int branchSteps = t.extraBranchSteps.sample(r);
                    int reached = cy + from, lx = ox, lz = oz;
                    for (int i = from; i < maxFree && branchSteps > 0; ++i, --branchSteps) {
                        if (i < 1) continue;
                        lx += kHorizontal[dir][0];
                        lz += kHorizontal[dir][1];
                        reached = cy + i;
                        if (placeLog(lx, cy + i, lz)) ++reached;
                        attachments.push_back({lx, cy + i, lz, 0, false});
                    }
                    if (reached - cy > 1) {
                        attachments.push_back({lx, reached, lz, 0, false});
                        attachments.push_back({lx, reached - 2, lz, 0, false});
                    }
                }
                if (h == maxFree - 1) attachments.push_back({ox, cy + 1, oz, 0, false});
            }
            break;
        case TreeConfig::Trunk::Unsupported: return false;
    }

    // The foliage.
    std::set<std::array<int, 3>> leafSet;  // (what the hanging leaves look at)
    const auto tryLeaf = [&](int x, int y, int z) {  // FoliagePlacer.tryPlaceLeaf
        if (registry->get(region.get(x, y, z), "persistent") == "true" || !validTreePos(region, x, y, z)) return false;
        Block s = stateFrom(t.foliage, r, region, x, y, z);
        if (!registry->get(s, "waterlogged").empty()) {
            const Block here = region.get(x, y, z);
            const bool source = water(here) && registry->get(here, "level") == "0";
            s = registry->with(s, "waterlogged", source ? "true" : "false");
        }
        region.set(x, y, z, s);
        leafList.push_back({x, y, z});
        leafSet.insert({x, y, z});
        return true;
    };
    const auto skip = [&](int dx, int y, int dz, int range, bool doubleTrunk) {
        switch (t.foliageType) {
            case TreeConfig::Foliage::Fancy: {
                const float a = static_cast<float>(dx) + 0.5f, b = static_cast<float>(dz) + 0.5f;
                return a * a + b * b > static_cast<float>(range * range);
            }
            case TreeConfig::Foliage::DarkOak:
                if (y == -1 && !doubleTrunk) return dx == range && dz == range;
                if (y == 1) return dx + dz > range * 2 - 2;
                return false;
            case TreeConfig::Foliage::Bush: return dx == range && dz == range && r.nextInt(2) == 0;
            case TreeConfig::Foliage::Acacia:
                if (y == 0) return (dx > 1 || dz > 1) && dx != 0 && dz != 0;
                return dx == range && dz == range && range > 0;
            case TreeConfig::Foliage::Spruce:
            case TreeConfig::Foliage::Pine: return dx == range && dz == range && range > 0;
            case TreeConfig::Foliage::MegaPine:
            case TreeConfig::Foliage::Jungle: return dx + dz >= 7 || dx * dx + dz * dz > range * range;
            case TreeConfig::Foliage::Cherry: {
                if (y == -1 && (dx == range || dz == range) && r.nextFloat() < t.wideHole) return true;
                const bool corner = dx == range && dz == range;
                if (range > 2) return corner || (dx + dz > range * 2 - 2 && r.nextFloat() < t.cornerHole);
                return corner && r.nextFloat() < t.cornerHole;
            }
            default: return dx == range && dz == range && (r.nextInt(2) == 0 || y == 0);  // blob
        }
    };
    // Cherry: a row, then leaves hanging one or two below its rim (FoliagePlacer.placeLeavesRowWithHangingLeavesBelow).
    const auto hangingRow = [&](const Attachment& a, int cx, int cy, int cz, int range, int y, const auto& rowOf) {
        rowOf(a, cx, cy, cz, range, y);
        const int extra = a.doubleTrunk ? 1 : 0;
        const auto extension = [&](float chance, int x, int py, int z) {
            if (std::abs(x - cx) + std::abs(py - (cy - 1)) + std::abs(z - cz) >= 7) return false;
            if (r.nextFloat() > chance) return false;
            return tryLeaf(x, py, z);
        };
        for (int along = 0; along < 4; ++along) {
            const int edge = (along + 1) & 3;  // clockwise
            const int edgeOffset = edge == 1 || edge == 2 ? range + extra : range;  // (east and south are the positive ones)
            int x = cx + kHorizontal[edge][0] * edgeOffset - kHorizontal[along][0] * range;
            int z = cz + kHorizontal[edge][1] * edgeOffset - kHorizontal[along][1] * range;
            const int py = cy + y - 1;
            for (int k = -range; k < range + extra; ++k) {
                if (leafSet.count({x, py + 1, z}) && extension(t.hanging, x, py, z)) extension(t.hangingExtension, x, py - 1, z);
                x += kHorizontal[along][0];
                z += kHorizontal[along][1];
            }
        }
    };
    const auto row = [&](const Attachment& a, int cx, int cy, int cz, int range, int y) {
        const int extra = a.doubleTrunk ? 1 : 0;
        for (int dx = -range; dx <= range + extra; ++dx) {
            for (int dz = -range; dz <= range + extra; ++dz) {
                if (t.foliageType == TreeConfig::Foliage::DarkOak && y == 0 && a.doubleTrunk && (dx == -range || dx >= range) && (dz == -range || dz >= range)) continue;
                const int jx = a.doubleTrunk ? std::min(std::abs(dx), std::abs(dx - 1)) : std::abs(dx);
                const int jz = a.doubleTrunk ? std::min(std::abs(dz), std::abs(dz - 1)) : std::abs(dz);
                if (skip(jx, y, jz, range, a.doubleTrunk)) continue;
                tryLeaf(cx + dx, cy + y, cz + dz);
            }
        }
    };
    for (const Attachment& a : attachments) {
        const int offset = t.offset.sample(r);
        switch (t.foliageType) {
            case TreeConfig::Foliage::Blob:
                for (int y = offset; y >= offset - foliageHeight; --y) row(a, a.x, a.y, a.z, std::max(foliageRadius + a.radiusOffset - 1 - y / 2, 0), y);
                break;
            case TreeConfig::Foliage::Fancy:
                for (int y = offset; y >= offset - foliageHeight; --y) row(a, a.x, a.y, a.z, foliageRadius + (y != offset && y != offset - foliageHeight ? 1 : 0), y);
                break;
            case TreeConfig::Foliage::DarkOak: {
                const int cy = a.y + offset;
                if (a.doubleTrunk) {
                    row(a, a.x, cy, a.z, foliageRadius + 2, -1);
                    row(a, a.x, cy, a.z, foliageRadius + 3, 0);
                    row(a, a.x, cy, a.z, foliageRadius + 2, 1);
                    if (r.nextBoolean()) row(a, a.x, cy, a.z, foliageRadius, 2);
                } else {
                    row(a, a.x, cy, a.z, foliageRadius + 2, -1);
                    row(a, a.x, cy, a.z, foliageRadius + 1, 0);
                }
                break;
            }
            case TreeConfig::Foliage::Bush:
                for (int y = offset; y >= offset - foliageHeight; --y) row(a, a.x, a.y, a.z, foliageRadius + a.radiusOffset - 1 - y, y);
                break;
            case TreeConfig::Foliage::Acacia: {
                const int cy = a.y + offset;
                row(a, a.x, cy, a.z, foliageRadius + a.radiusOffset, -1 - foliageHeight);
                row(a, a.x, cy, a.z, foliageRadius - 1, -foliageHeight);
                row(a, a.x, cy, a.z, foliageRadius + a.radiusOffset - 1, 0);
                break;
            }
            case TreeConfig::Foliage::Spruce: {  // rings that grow, shrink back to a point, grow one wider, ...
                int range = r.nextInt(2), widest = 1, narrowest = 0;
                for (int y = offset; y >= -foliageHeight; --y) {
                    row(a, a.x, a.y, a.z, range, y);
                    if (range >= widest) {
                        range = narrowest;
                        narrowest = 1;
                        widest = std::min(widest + 1, foliageRadius + a.radiusOffset);
                    } else {
                        ++range;
                    }
                }
                break;
            }
            case TreeConfig::Foliage::Pine: {
                int range = 0;
                for (int y = offset; y >= offset - foliageHeight; --y) {
                    row(a, a.x, a.y, a.z, range, y);
                    if (range >= 1 && y == offset - foliageHeight + 1) --range;
                    else if (range < foliageRadius + a.radiusOffset) ++range;
                }
                break;
            }
            case TreeConfig::Foliage::MegaPine: {  // wider towards the bottom, every other ring a step out
                int previous = 0;
                for (int yy = a.y - foliageHeight + offset; yy <= a.y + offset; ++yy) {
                    const int down = a.y - yy;
                    const int smooth = foliageRadius + a.radiusOffset + static_cast<int>(std::floor(static_cast<float>(down) / static_cast<float>(foliageHeight) * 3.5f));
                    const int range = down > 0 && smooth == previous && (yy & 1) == 0 ? smooth + 1 : smooth;
                    row(a, a.x, yy, a.z, range, 0);
                    previous = smooth;
                }
                break;
            }
            case TreeConfig::Foliage::Jungle: {
                const int layers = a.doubleTrunk ? foliageHeight : 1 + r.nextInt(2);
                for (int y = offset; y >= offset - layers; --y) row(a, a.x, a.y, a.z, foliageRadius + a.radiusOffset + 1 - y, y);
                break;
            }
            case TreeConfig::Foliage::RandomSpread:
                for (int i = 0; i < t.attempts; ++i) {
                    int d[3] = {};
                    for (int k = 0; k < 3; ++k) {  // (each one a draw minus a draw, in that order)
                        const int bound = k == 1 ? foliageHeight : foliageRadius;
                        const int plus = r.nextInt(bound);
                        d[k] = plus - r.nextInt(bound);
                    }
                    tryLeaf(a.x + d[0], a.y + d[1], a.z + d[2]);
                }
                break;
            case TreeConfig::Foliage::Cherry: {
                const int cy = a.y + offset, range = foliageRadius + a.radiusOffset - 1;
                row(a, a.x, cy, a.z, range - 2, foliageHeight - 3);
                row(a, a.x, cy, a.z, range - 1, foliageHeight - 4);
                for (int y = foliageHeight - 5; y >= 0; --y) row(a, a.x, cy, a.z, range, y);
                hangingRow(a, a.x, cy, a.z, range, -1, row);
                hangingRow(a, a.x, cy, a.z, range - 1, -2, row);
                break;
            }
            case TreeConfig::Foliage::Poplar: {
                // A tall rounded column, one diagonal pair of its sides cut in and the other pushed out (which pair: a coin flip);
                // the top two rows trimmed square, holes on the sides by chance, and short log spurs inside one ring.
                const bool flip = r.nextBoolean();
                const int cy = a.y + offset, range0 = foliageRadius + a.radiusOffset - 1, extra = a.doubleTrunk ? 1 : 0;
                const auto partial = [&](int y) { return y == foliageHeight - 1 || y == foliageHeight - 2; };
                const auto cut = [&](int dx, int dz, int range, bool part) {
                    const bool small = flip ? (dx > 0 && dz > 0) || (dz < 0 && dx < 0) : (dx > 0 && dz < 0) || (dz > 0 && dx < 0);
                    return small ? range - 1 : part ? range + 1 : range;
                };
                const auto within = [](int range, int adx, int adz, int c, int more) { return adx + adz <= range * 2 - (c + more); };
                const auto poplarRow = [&](int range, int y) {
                    for (int dx = -range; dx <= range + extra; ++dx) {
                        for (int dz = -range; dz <= range + extra; ++dz) {
                            const bool part = partial(y);
                            const int c = cut(dx, dz, range, part);
                            const int adx = std::abs(dx), adz = std::abs(dz);
                            if (part && (adx == range || adz == range)) continue;
                            const int hole = r.nextFloat() <= t.sideHole ? 1 : 0;
                            if (within(range, adx, adz, c, hole)) tryLeaf(a.x + dx, cy + y, a.z + dz);
                        }
                    }
                };
                poplarRow(range0 - 2, foliageHeight - 1);
                poplarRow(range0 - 1, foliageHeight - 2);
                poplarRow(range0 - 1, foliageHeight - 3);
                for (int y = foliageHeight - 4; y >= 1; --y) poplarRow(range0, y);
                {  // the log spurs: where a leaf of the foliage's own state stands at least 4 in from the rim along an axis
                    const int y = foliageHeight - 4;
                    for (int dx = -range0; dx <= range0 + extra; ++dx) {
                        for (int dz = -range0; dz <= range0 + extra; ++dz) {
                            const int adx = std::abs(dx), adz = std::abs(dz);
                            if (!within(range0, adx, adz, cut(dx, dz, range0, partial(y)), 2)) continue;
                            if (!((adz == 0 && range0 - adx >= 4) || (adx == 0 && range0 - adz >= 4))) continue;
                            const int x = a.x + dx, py = cy + y, z = a.z + dz;
                            const Block here = region.get(x, py, z);
                            if (here != stateFrom(t.foliage, r, region, x, py, z)) continue;
                            const Block log = stateFrom(t.trunk, r, region, x, py, z);
                            region.set(x, py, z, registry->with(log, "axis", adz == 0 ? "x" : "z"));
                            leafList.push_back({x, py, z});  // (the game files it with the foliage)
                        }
                    }
                }
                poplarRow(range0 - 1, 0);
                poplarRow(std::clamp(range0 - 2, 1, 2), -1);
                break;
            }
            case TreeConfig::Foliage::Unsupported: break;
        }
    }
    if (logList.empty() && leafList.empty()) return true;

    // The decorators see the logs and leaves in the order of the game's hash sets, stably sorted by height (TreeDecorator.Context).
    std::vector<std::array<int, 3>> logOrder = javaSetOrder(logList), leafOrder = javaSetOrder(leafList);
    std::stable_sort(logOrder.begin(), logOrder.end(), [](const auto& a, const auto& b) { return a[1] < b[1]; });
    std::stable_sort(leafOrder.begin(), leafOrder.end(), [](const auto& a, const auto& b) { return a[1] < b[1]; });
    const auto patch = decorate(t.decorators, 0, t.decorators.size(), logOrder, leafOrder, region, r);
    updateLeafDistance(logList, firstWrite, patch, region);
    updateEdges(firstWrite, patch, region);
    return true;
}

// TreeFeature.updateLeaves: the leaves' distance from this tree's logs, six steps out from them through anything with a distance,
// only ever lowered (other trees' leaves in the box round this tree's own blocks included). No draws.
void FeatureSet::Impl::updateLeafDistance(const std::vector<std::array<int, 3>>& logList, std::size_t firstWrite, std::pair<std::size_t, std::size_t> patch, DecorationRegion& region) const {
    static constexpr int kSides[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    const std::set<std::array<int, 3>> logSet(logList.begin(), logList.end());
    std::set<std::array<int, 3>> layer, next;
    std::array<int, 3> least{}, most{};  // the box round everything this tree placed (since `firstWrite`)
    for (std::size_t i = firstWrite; i < region.writes().size(); ++i) {
        if (i >= patch.first && i < patch.second) continue;
        const auto& w = region.writes()[i];
        const std::array<int, 3> p{w.x, w.y, w.z};
        for (std::size_t a = 0; a < 3; ++a) {
            least[a] = i == firstWrite ? p[a] : std::min(least[a], p[a]);
            most[a] = i == firstWrite ? p[a] : std::max(most[a], p[a]);
        }
    }
    const auto boxed = [&](const std::array<int, 3>& p) {
        return p[0] >= least[0] && p[0] <= most[0] && p[1] >= least[1] && p[1] <= most[1] && p[2] >= least[2] && p[2] <= most[2];
    };
    for (const auto& l : logSet) {
        for (const auto& d : kSides) {
            const std::array<int, 3> p{l[0] + d[0], l[1] + d[1], l[2] + d[2]};
            if (logSet.count(p) || !boxed(p)) continue;
            const Block b = region.get(p[0], p[1], p[2]);
            if (registry->get(b, "distance").empty()) continue;
            region.set(p[0], p[1], p[2], registry->with(b, "distance", "1"));  // (also when it is 1 already: written, it counts as the tree's: see updateEdges)
            layer.insert(p);
        }
    }
    for (int step = 1; step < 7 && !layer.empty(); ++step) {
        const std::string value = std::to_string(step + 1);
        for (const auto& q : layer) {
            for (const auto& d : kSides) {
                const std::array<int, 3> p{q[0] + d[0], q[1] + d[1], q[2] + d[2]};
                if (layer.count(p) || next.count(p) || !boxed(p)) continue;
                const Block b = region.get(p[0], p[1], p[2]);
                const std::string_view v = registry->get(b, "distance");
                if (v.empty() || std::stoi(std::string(v)) < step + 1) continue;
                region.set(p[0], p[1], p[2], registry->with(b, "distance", value));
                next.insert(p);
            }
        }
        layer.swap(next);
        next.clear();
    }
}

// StructureTemplate.updateShapeAtEdge, as a tree ends with it: round everything it wrote (since `firstWrite`).
void FeatureSet::Impl::updateEdges(std::size_t firstWrite, std::pair<std::size_t, std::size_t> patch, DecorationRegion& region) const {
    if (support == nullptr) return;
    std::vector<std::array<int, 3>> placed;
    placed.reserve(region.writes().size() - firstWrite);
    for (std::size_t i = firstWrite; i < region.writes().size(); ++i) {
        if (i >= patch.first && i < patch.second) continue;
        placed.push_back({region.writes()[i].x, region.writes()[i].y, region.writes()[i].z});
    }
    support->updateShapeAtEdge(placed, [&region](int x, int y, int z) { return region.get(x, y, z); }, [&region](int x, int y, int z, Block b) { region.set(x, y, z, b); });
}

std::pair<std::size_t, std::size_t> FeatureSet::Impl::decorate(const std::vector<TreeConfig::Decorator>& decorators, std::size_t first, std::size_t end, const std::vector<std::array<int, 3>>& logList,
                                const std::vector<std::array<int, 3>>& leafList, DecorationRegion& region, WorldgenRandom& r) const {
    std::pair<std::size_t, std::size_t> patch{0, 0};
    for (std::size_t di = first; di < end; ++di) {
        const TreeConfig::Decorator& d = decorators[di];
        if (d.kind == TreeConfig::Decorator::Kind::TrunkVine) {
            static constexpr struct {
                int dx, dz;
                const char* face;
            } kSides[4] = {{-1, 0, "east"}, {1, 0, "west"}, {0, -1, "south"}, {0, 1, "north"}};
            for (const auto& l : logList) {
                for (const auto& side : kSides) {
                    if (r.nextInt(3) > 0 && registry->isAir(region.get(l[0] + side.dx, l[1], l[2] + side.dz))) {
                        region.set(l[0] + side.dx, l[1], l[2] + side.dz, registry->with(vineDefault, side.face, "true"));
                    }
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::LeaveVine) {  // vines hanging from the leaves' sides, up to 5 long
            static constexpr struct {
                int dx, dz;
                const char* face;
            } kSides[4] = {{-1, 0, "east"}, {1, 0, "west"}, {0, -1, "south"}, {0, 1, "north"}};
            for (const auto& l : leafList) {
                for (const auto& side : kSides) {
                    if (!(r.nextFloat() < d.probability)) continue;
                    const int x = l[0] + side.dx, z = l[2] + side.dz;
                    int y = l[1];
                    if (!registry->isAir(region.get(x, y, z))) continue;
                    const Block v = registry->with(vineDefault, side.face, "true");
                    region.set(x, y, z, v);
                    for (int left = 4; left > 0 && registry->isAir(region.get(x, y - 1, z)); --left) region.set(x, --y, z, v);
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::Cocoa) {  // pods on the lowest logs, facing the trunk
            if (r.nextFloat() >= d.probability || logList.empty()) continue;
            const int base = logList.front()[1];
            for (const auto& l : logList) {
                if (l[1] - base > 2) continue;
                for (int dir = 0; dir < 4; ++dir) {
                    if (!(r.nextFloat() <= 0.25f)) continue;
                    const int x = l[0] - kHorizontal[dir][0], z = l[2] - kHorizontal[dir][1];
                    if (!registry->isAir(region.get(x, l[1], z))) continue;
                    static const char* const kFacing[4] = {"north", "east", "south", "west"};
                    const std::string age = std::to_string(r.nextInt(3));
                    region.set(x, l[1], z, registry->with(registry->with(cocoa, "age", age), "facing", kFacing[dir]));
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::AlterGround) {  // podzol: four circles round the trunk's foot, and up to five more by chance
            if (logList.empty()) continue;
            const int base = logList.front()[1];
            const auto circle = [&](int cx, int cy, int cz) {
                for (int dx = -2; dx <= 2; ++dx) {
                    for (int dz = -2; dz <= 2; ++dz) {
                        if (std::abs(dx) == 2 && std::abs(dz) == 2) continue;
                        for (int dy = 2; dy >= -3; --dy) {
                            const int x = cx + dx, y = cy + dy, z = cz + dz;
                            if (const Block g = stateFrom(d.provider, r, region, x, y, z); g != kNoBlock) {
                                region.set(x, y, z, g);
                                break;
                            }
                            if (!registry->isAir(region.get(x, y, z)) && dy < 0) break;
                        }
                    }
                }
            };
            for (const auto& l : logList) {
                if (l[1] != base) continue;
                circle(l[0] - 1, l[1], l[2] - 1);
                circle(l[0] + 2, l[1], l[2] - 1);
                circle(l[0] - 1, l[1], l[2] + 2);
                circle(l[0] + 2, l[1], l[2] + 2);
                for (int k = 0; k < 5; ++k) {
                    const int at = r.nextInt(64), px = at % 8, pz = at / 8;
                    if (px == 0 || px == 7 || pz == 0 || pz == 7) circle(l[0] - 3 + px, l[1], l[2] - 3 + pz);
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::ShelfMushroom) {
            if (r.nextFloat() >= d.probability || logList.empty()) continue;
            static const char* const kFacing[4] = {"north", "east", "south", "west"};
            const auto isShelf = [&](int x, int y, int z) { return static_cast<int>(blockOf(region.get(x, y, z))) == shelfMushroomBlock; };
            const auto fits = [&](int x, int y, int z) {  // replaceable, and no water there or beside it
                if (!in(replaceable, region.get(x, y, z))) return false;
                static constexpr int kNear[5][2] = {{0, 0}, {1, 0}, {-1, 0}, {0, -1}, {0, 1}};
                for (const auto& n : kNear) {
                    if (water(region.get(x + n[0], y, z + n[1]))) return false;
                }
                return true;
            };
            const auto besideShelf = [&](int x, int y, int z) {
                for (const auto& h : kHorizontal) {
                    if (isShelf(x + h[0], y, z + h[1])) return true;
                }
                return false;
            };
            const auto put = [&](int x, int y, int z, int dir) {
                const std::string age = std::to_string(r.nextInt(2));
                region.set(x, y, z, registry->with(registry->with(shelfMushroom, "age", age), "facing", kFacing[dir]));
            };
            const auto& lowest = logList.front();
            const auto& last = logList.back();
            if (lowest[1] == last[1]) {  // a log lying down: on its two long sides
                const int facings[2] = {lowest[0] != last[0] ? 0 : 1, lowest[0] != last[0] ? 2 : 3};  // north/south, or east/west
                for (const auto& l : logList) {
                    for (const int dir : facings) {
                        if (!(r.nextFloat() <= 0.25f)) continue;
                        const int x = l[0] + kHorizontal[dir][0], z = l[2] + kHorizontal[dir][1];
                        if (fits(x, l[1], z) && !besideShelf(x, l[1], z) && !besideShelf(l[0], l[1], l[2])) put(x, l[1], z, dir);
                    }
                }
            } else {  // standing: on two neighbouring sides, 1 to 4 above the foot, at most one per log
                const int a0 = r.nextInt(4);
                const int facings[2] = {a0, (a0 + 1) & 3};
                for (const auto& l : logList) {
                    const int up = l[1] - lowest[1];
                    if (up < 1 || up > 4) continue;
                    for (const int dir : facings) {
                        if (!(r.nextFloat() <= 0.25f)) continue;
                        const int x = l[0] + kHorizontal[dir][0], z = l[2] + kHorizontal[dir][1];
                        if (fits(x, l[1], z) && !isShelf(x, l[1] - 1, z)) {
                            put(x, l[1], z, dir);
                            break;
                        }
                    }
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::AttachedToLeaves) {  // mangrove propagules under the leaves, kept apart
            std::vector<std::array<int, 3>> shuffled = leafList;
            for (std::size_t i = shuffled.size(); i > 1; --i) std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(r.nextInt(static_cast<int>(i)))]);
            std::set<std::array<int, 3>> excluded;
            for (const auto& l : shuffled) {
                const auto& dir = d.directions[static_cast<std::size_t>(r.nextInt(static_cast<int>(d.directions.size())))];
                const std::array<int, 3> q{l[0] + dir[0], l[1] + dir[1], l[2] + dir[2]};
                if (excluded.count(q) || r.nextFloat() >= d.probability) continue;
                bool empty = true;
                for (int i = 1; i <= d.requiredEmpty && empty; ++i) empty = registry->isAir(region.get(l[0] + dir[0] * i, l[1] + dir[1] * i, l[2] + dir[2] * i));
                if (!empty) continue;
                for (int dx = -d.exclusionXZ; dx <= d.exclusionXZ; ++dx) {
                    for (int dy = -d.exclusionY; dy <= d.exclusionY; ++dy) {
                        for (int dz = -d.exclusionXZ; dz <= d.exclusionXZ; ++dz) excluded.insert({q[0] + dx, q[1] + dy, q[2] + dz});
                    }
                }
                if (const Block b = stateFrom(d.provider, r, region, q[0], q[1], q[2]); b != kNoBlock) region.set(q[0], q[1], q[2], b);
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::CreakingHeart) {  // one log walled in by logs on all six sides becomes the heart
            if (logList.empty() || r.nextFloat() >= d.probability) continue;
            std::vector<std::array<int, 3>> shuffled = logList;
            for (std::size_t i = shuffled.size(); i > 1; --i) std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(r.nextInt(static_cast<int>(i)))]);
            static constexpr int kSix[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
            for (const auto& l : shuffled) {
                bool enclosed = true;
                for (const auto& n : kSix) enclosed = enclosed && in(logs, region.get(l[0] + n[0], l[1] + n[1], l[2] + n[2]));
                if (enclosed) {
                    region.set(l[0], l[1], l[2], creakingHeart);
                    break;
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::PaleMoss) {  // a moss patch at the foot, and moss hanging from logs and leaves
            std::vector<std::array<int, 3>> shuffled = logList;
            for (std::size_t i = shuffled.size(); i > 1; --i) std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(r.nextInt(static_cast<int>(i)))]);
            if (shuffled.empty()) continue;
            std::array<int, 3> foot = shuffled.front();
            for (const auto& l : shuffled) {
                if (l[1] < foot[1]) foot = l;
            }
            if (r.nextFloat() < d.groundChance && d.patch != nullptr) {
                static const std::function<worldgen::BiomeId(int, int, int)> kNoBiome = [](int, int, int) { return worldgen::BiomeId{}; };
                patch.first = region.writes().size();
                (void)run(*d.patch, 0, foot[0], foot[1] + 1, foot[2], region, r, 0, kNoBiome);
                patch.second = region.writes().size();
            }
            const auto hang = [&](int x, int y, int z) {
                while (registry->isAir(region.get(x, y - 1, z)) && r.nextFloat() >= 0.5f) region.set(x, y--, z, paleMossMiddle);
                region.set(x, y, z, paleMossTip);
            };
            for (int pass = 0; pass < 2; ++pass) {
                const float chance = pass == 0 ? d.trunkChance : d.probability;
                for (const auto& l : pass == 0 ? logList : leafList) {
                    if (r.nextFloat() < chance && registry->isAir(region.get(l[0], l[1] - 1, l[2]))) hang(l[0], l[1] - 1, l[2]);
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::AttachedToLogs) {
            std::vector<std::array<int, 3>> shuffled = logList;
            for (std::size_t i = shuffled.size(); i > 1; --i) std::swap(shuffled[i - 1], shuffled[static_cast<std::size_t>(r.nextInt(static_cast<int>(i)))]);
            for (const auto& l : shuffled) {
                const auto& dir = d.directions[static_cast<std::size_t>(r.nextInt(static_cast<int>(d.directions.size())))];
                const int x = l[0] + dir[0], y = l[1] + dir[1], z = l[2] + dir[2];
                if (r.nextFloat() <= d.probability && registry->isAir(region.get(x, y, z))) {
                    if (const Block s = stateFrom(d.provider, r, region, x, y, z); s != kNoBlock) region.set(x, y, z, s);
                }
            }
            continue;
        }
        if (d.kind == TreeConfig::Decorator::Kind::PlaceOnGround) {
            if (logList.empty()) continue;
            const int minY = logList.front()[1];
            int minX = logList.front()[0], maxX = minX, minZ = logList.front()[2], maxZ = minZ;
            for (const auto& l : logList) {
                if (l[1] != minY) continue;
                minX = std::min(minX, l[0]);
                maxX = std::max(maxX, l[0]);
                minZ = std::min(minZ, l[2]);
                maxZ = std::max(maxZ, l[2]);
            }
            for (int i = 0; i < d.tries; ++i) {
                const int x = r.nextIntBetweenInclusive(minX - d.radius, maxX + d.radius);
                const int y = r.nextIntBetweenInclusive(minY - d.height, minY + d.height);
                const int z = r.nextIntBetweenInclusive(minZ - d.radius, maxZ + d.radius);
                const Block above = region.get(x, y + 1, z);
                if (!registry->isAir(above) && static_cast<int>(blockOf(above)) != vine) continue;
                if (!registry->state(region.get(x, y, z)).has(kStateOpaqueCube)) continue;
                if (height(region, Heightmap::MotionBlockingNoLeaves, x, z) > y + 1) continue;
                if (const Block s = stateFrom(d.provider, r, region, x, y + 1, z); s != kNoBlock) region.set(x, y + 1, z, s);
            }
        } else if (d.kind == TreeConfig::Decorator::Kind::Beehive) {
            if (logList.empty()) continue;
            if (r.nextFloat() >= d.probability) continue;
            const int hiveY = !leafList.empty() ? std::max(leafList.front()[1] - 1, logList.front()[1] + 1)
                                                : std::min(logList.front()[1] + 1 + r.nextInt(3), logList.back()[1]);
            std::vector<std::array<int, 3>> spots;
            for (const auto& l : logList) {
                if (l[1] != hiveY) continue;
                spots.push_back({l[0] + 1, l[1], l[2]});  // east
                spots.push_back({l[0], l[1], l[2] + 1});  // south
                spots.push_back({l[0] - 1, l[1], l[2]});  // west
            }
            if (spots.empty()) continue;
            for (std::size_t i = spots.size(); i > 1; --i) std::swap(spots[i - 1], spots[static_cast<std::size_t>(r.nextInt(static_cast<int>(i)))]);  // Util.shuffle
            for (const auto& s : spots) {
                if (registry->isAir(region.get(s[0], s[1], s[2])) && registry->isAir(region.get(s[0], s[1], s[2] + 1))) {
                    region.set(s[0], s[1], s[2], beeNest);
                    const int bees = 2 + r.nextInt(2);  // (the bees' draws: how many, and each one's time in the hive)
                    for (int b = 0; b < bees; ++b) (void)r.nextInt(599);
                    break;
                }
            }
        }
        // (other decorators: not done yet; the tree stands without them)
    }
    return patch;
}

// MangroveRootPlacer: the column from the origin up to the trunk must be free; then from below the trunk and from each side of
// it, roots that wander down and outwards (all worked out first, and the tree fails if one runs too long); then placed, mud
// turned to muddy roots, and moss carpet on some of them.
bool FeatureSet::Impl::placeMangroveRoots(const TreeConfig& t, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz, int trunkY) const {
    const auto canRoot = [&](int x, int y, int z) { return validTreePos(region, x, y, z) || in(t.rootsGrowThrough, region.get(x, y, z)); };
    for (int y = oy; y < trunkY; ++y) {
        if (!canRoot(ox, y, oz)) return false;
    }
    std::vector<std::array<int, 3>> roots{{ox, trunkY - 1, oz}}, side;
    std::function<bool(int, int, int, int, int)> simulate = [&](int x, int y, int z, int dir, int layer) {
        if (layer == t.maxRootLength || static_cast<int>(side.size()) > t.maxRootLength) return false;
        const int width = std::abs(x - ox) + std::abs(y - trunkY) + std::abs(z - oz);
        const int nx = x + kHorizontal[dir][0], nz = z + kHorizontal[dir][1];
        std::vector<std::array<int, 3>> next;
        if (width > t.maxRootWidth - 3 && width <= t.maxRootWidth) {
            next.push_back({x, y - 1, z});
            if (r.nextFloat() < t.rootSkew) next.push_back({nx, y - 1, nz});
        } else if (width > t.maxRootWidth || r.nextFloat() < t.rootSkew) {
            next.push_back({x, y - 1, z});
        } else if (r.nextBoolean()) {
            next.push_back({nx, y, nz});
        } else {
            next.push_back({x, y - 1, z});
        }
        for (const auto& q : next) {
            if (!canRoot(q[0], q[1], q[2])) continue;
            side.push_back(q);
            if (!simulate(q[0], q[1], q[2], dir, layer + 1)) return false;
        }
        return true;
    };
    for (int dir = 0; dir < 4; ++dir) {  // each side's roots (the length limit counts one side's), then the root beside the trunk
        const int sx = ox + kHorizontal[dir][0], sz = oz + kHorizontal[dir][1];
        side.clear();
        if (!simulate(sx, trunkY, sz, dir, 0)) return false;
        roots.insert(roots.end(), side.begin(), side.end());
        roots.push_back({sx, trunkY, sz});
    }
    const auto waterlog = [&](Block s, int x, int y, int z) {
        if (registry->get(s, "waterlogged").empty()) return s;
        return registry->with(s, "waterlogged", water(region.get(x, y, z)) ? "true" : "false");
    };
    for (const auto& q : roots) {
        const int x = q[0], y = q[1], z = q[2];
        if (in(t.muddyIn, region.get(x, y, z))) {
            region.set(x, y, z, waterlog(stateFrom(t.muddyProvider, r, region, x, y, z), x, y, z));
            continue;
        }
        if (!canRoot(x, y, z)) continue;
        region.set(x, y, z, waterlog(stateFrom(t.rootProvider, r, region, x, y, z), x, y, z));
        if (t.hasAboveRoot && r.nextFloat() < t.aboveRootChance && registry->isAir(region.get(x, y + 1, z))) {
            region.set(x, y + 1, z, waterlog(stateFrom(t.aboveRootProvider, r, region, x, y + 1, z), x, y + 1, z));
        }
    }
    return true;
}

// FallenTreeFeature: a stump, then a log lying 2 or 3 blocks away in a random direction, where it fits on the ground.
bool FeatureSet::Impl::placeFallenTree(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    const TreeConfig& t = *f.tree;
    region.set(ox, oy, oz, stateFrom(t.trunk, r, region, ox, oy, oz));
    decorate(t.decorators, 0, static_cast<std::size_t>(f.stumpDecorators), {{ox, oy, oz}}, {}, region, r);
    static constexpr int kDirs[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};  // north, east, south, west
    const int dir = r.nextInt(4);
    const int length = t.radius.sample(r) - 2;
    const int away = 2 + r.nextInt(2);
    int x = ox + kDirs[dir][0] * away, y = oy + 1, z = oz + kDirs[dir][1] * away;
    const auto overGround = [&](int px, int py, int pz) { return sturdy(region.get(px, py - 1, pz), 1); };
    for (int i = 0; i < 6; ++i) {
        if (validTreePos(region, x, y, z) && overGround(x, y, z)) break;
        --y;
    }
    int gap = 0;
    for (int i = 0; i < length; ++i) {
        const int px = x + kDirs[dir][0] * i, pz = z + kDirs[dir][1] * i;
        if (!validTreePos(region, px, y, pz)) return true;
        if (!overGround(px, y, pz)) {
            if (++gap > 2) return true;
        } else {
            gap = 0;
        }
    }
    std::vector<std::array<int, 3>> logOrder;
    const char* axis = kDirs[dir][0] != 0 ? "x" : "z";
    for (int i = 0; i < length; ++i) {
        const int px = x + kDirs[dir][0] * i, pz = z + kDirs[dir][1] * i;
        region.set(px, y, pz, registry->with(stateFrom(t.trunk, r, region, px, y, pz), "axis", axis));
        logOrder.push_back({px, y, pz});
    }
    logOrder = javaSetOrder(logOrder);
    std::stable_sort(logOrder.begin(), logOrder.end(), [](const auto& a, const auto& b) { return a[1] < b[1]; });
    decorate(t.decorators, static_cast<std::size_t>(f.stumpDecorators), t.decorators.size(), logOrder, {}, region, r);
    return true;
}

// OreFeature.place / doPlace.
// MossyCarpetBlock.placeAt: a pale moss carpet with an arm up every wall beside it, and on half of those a second one above.
void FeatureSet::Impl::placeMossyCarpet(DecorationRegion& region, int x, int y, int z) const {
    static constexpr const char* kSides[4] = {"north", "east", "south", "west"};  // (Direction.Plane.HORIZONTAL)
    const auto isCarpet = [&](Block b) { return static_cast<int>(blockOf(b)) == mossyCarpet; };
    const auto has = [&](Block b, int d) { return registry->get(b, kSides[d]) != "none"; };
    const auto isBase = [&](Block b) { return registry->get(b, "bottom") == "true"; };
    const BlockSupport::Reader read = [&region](int rx, int ry, int rz) { return region.get(rx, ry, rz); };
    const auto shaped = [&](Block s, int cy) { return support->mossyCarpetArms(s, x, cy, z, read, true); };
    const Block plain = registry->defaultState(mossyCarpet);
    region.set(x, y, z, shaped(plain, y));
    const Block above = region.get(x, y + 1, z);
    if (isCarpet(above) ? isBase(above) : !registry->isAir(above) && !registry->state(above).has(kStateReplaceable)) return;
    Block top = shaped(registry->with(plain, "bottom", "false"), y + 1);
    bool any = false;
    for (int d = 0; d < 4; ++d) {
        if (!has(top, d)) continue;
        if (region.regionRandom().nextBoolean()) any = true;
        else top = registry->with(top, kSides[d], "none");
    }
    if (!any || top == above) return;
    region.set(x, y + 1, z, top);
    region.set(x, y, z, shaped(plain, y));
}

bool FeatureSet::Impl::placeOre(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    constexpr float kPiF = 3.14159265358979323846f;
    const float angle = r.nextFloat() * kPiF;
    const float halfLength = static_cast<float>(f.size) / 8.0f;
    const int halfWidth = static_cast<int>(std::ceil(((static_cast<float>(f.size) / 16.0f) * 2.0f + 1.0f) / 2.0f));
    const double xa = ox + std::sin(static_cast<double>(angle)) * static_cast<double>(halfLength);
    const double xb = ox - std::sin(static_cast<double>(angle)) * static_cast<double>(halfLength);
    const double za = oz + std::cos(static_cast<double>(angle)) * static_cast<double>(halfLength);
    const double zb = oz - std::cos(static_cast<double>(angle)) * static_cast<double>(halfLength);
    const int ya0 = oy + r.nextInt(3) - 2;
    const int yb0 = oy + r.nextInt(3) - 2;
    const double ya = ya0, yb = yb0;
    const int ceilHalf = static_cast<int>(std::ceil(halfLength));
    const int x0 = ox - ceilHalf - halfWidth, y0 = oy - 2 - halfWidth, z0 = oz - ceilHalf - halfWidth;
    const int width = 2 * (ceilHalf + halfWidth), height = 2 * (2 + halfWidth);
    bool any = false;
    for (int x = x0; x < x0 + width && !any; ++x) {
        for (int z = z0; z < z0 + width; ++z) {
            if (y0 <= region.storedHeight(Heightmap::OceanFloorWG, x, z)) {
                any = true;
                break;
            }
        }
    }
    if (!any) return false;

    const int size = f.size;
    std::vector<double> ds(static_cast<std::size_t>(size) * 4);
    for (int k = 0; k < size; ++k) {
        const float t = static_cast<float>(k) / static_cast<float>(size);
        const double scale = r.nextDouble() * static_cast<double>(size) / 16.0;
        const double radius = (static_cast<double>(mthSin(static_cast<double>(kPiF * t)) + 1.0f) * scale + 1.0) / 2.0;
        ds[static_cast<std::size_t>(k) * 4] = xa + static_cast<double>(t) * (xb - xa);
        ds[static_cast<std::size_t>(k) * 4 + 1] = ya + static_cast<double>(t) * (yb - ya);
        ds[static_cast<std::size_t>(k) * 4 + 2] = za + static_cast<double>(t) * (zb - za);
        ds[static_cast<std::size_t>(k) * 4 + 3] = radius;
    }
    double largest = 0.0;
    for (int k = 0; k < size; ++k) largest = std::max(largest, ds[static_cast<std::size_t>(k) * 4 + 3]);
    // A blob inside another one is left out; two blobs are as far apart as the steps between them.
    const double stepLength = std::sqrt((xb - xa) * (xb - xa) + (yb - ya) * (yb - ya) + (zb - za) * (zb - za)) / static_cast<double>(size);
    for (int k = 0; k < size - 1; ++k) {
        const double radius = ds[static_cast<std::size_t>(k) * 4 + 3];
        if (radius <= 0.0) continue;
        for (int l = k + 1; l < size; ++l) {
            double& other = ds[static_cast<std::size_t>(l) * 4 + 3];
            if (other <= 0.0) continue;
            const double apart = static_cast<double>(l - k) * stepLength;
            const double dr = radius - other;
            if (dr * dr > apart * apart) {
                if (dr > 0.0) {
                    other = -1.0;
                } else {
                    ds[static_cast<std::size_t>(k) * 4 + 3] = -1.0;
                    break;
                }
            }
            if (apart > largest) break;
        }
    }
    // Each column of the box, the lowest and the highest block any blob reaches in it (26.4: everything between the two is the vein).
    const auto cells = static_cast<std::size_t>(width) * static_cast<std::size_t>(width);
    std::vector<int> low(cells, std::numeric_limits<int>::max()), high(cells, std::numeric_limits<int>::min());
    for (int k = 0; k < size; ++k) {
        const double radius = ds[static_cast<std::size_t>(k) * 4 + 3];
        if (radius < 0.0) continue;
        const double cx = ds[static_cast<std::size_t>(k) * 4], cy = ds[static_cast<std::size_t>(k) * 4 + 1], cz = ds[static_cast<std::size_t>(k) * 4 + 2];
        const auto floorOf = [](double v) { return static_cast<int>(std::floor(v)); };
        const int minX = std::max(floorOf(cx - radius), x0), minZ = std::max(floorOf(cz - radius), z0);
        const int maxX = std::max(std::min(floorOf(cx + radius), x0 + width - 1), minX), maxZ = std::max(std::min(floorOf(cz + radius), z0 + width - 1), minZ);
        for (int x = minX; x <= maxX; ++x) {
            const double ex = static_cast<double>(x) + 0.5 - cx;
            const double leftX = radius * radius - ex * ex;
            if (leftX <= 0.0) continue;
            for (int z = minZ; z <= maxZ; ++z) {
                const double ez = static_cast<double>(z) + 0.5 - cz;
                const double left = leftX - ez * ez;
                if (left <= 0.0) continue;
                const double half = std::sqrt(left);
                const int from = std::max(floorOf(cy - 0.5 - half) + 1, kMinY);
                const int to = std::min(static_cast<int>(std::ceil(cy - 0.5 + half)) - 1, kMaxY - 1);
                if (from > to) continue;
                const std::size_t at = static_cast<std::size_t>(x - x0) * static_cast<std::size_t>(width) + static_cast<std::size_t>(z - z0);
                low[at] = std::min(low[at], from);
                high[at] = std::max(high[at], to);
            }
        }
    }
    const auto airBeside = [&](int x, int y, int z) {
        static constexpr int kSteps[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        for (const auto& s : kSteps) {
            if (registry->isAir(region.get(x + s[0], y + s[1], z + s[2]))) return true;
        }
        return false;
    };
    bool placedAny = false;
    for (std::size_t at = 0; at < cells; ++at) {
        const int x = x0 + static_cast<int>(at) / width, z = z0 + static_cast<int>(at) % width;
        for (int y = low[at]; y <= high[at]; ++y) {
            if (!region.inside(x, y, z)) continue;  // (ensureCanWrite)
            const Block state = region.get(x, y, z);
            for (const Feature::Target& target : f.targets) {
                if (!test(target.rule, state, y, r)) continue;
                // AbstractOreFeature.checkAirExposure: skip the air check by chance, else not beside air. (The first target that fits is the only one tried.)
                bool skipAirCheck = true;
                if (f.discardOnAir > 0.0f) skipAirCheck = f.discardOnAir >= 1.0f ? false : r.nextFloat() >= f.discardOnAir;
                if (!skipAirCheck && airBeside(x, y, z)) break;
                region.set(x, y, z, target.state);
                placedAny = true;
                break;
            }
        }
    }
    return placedAny;
}


#include "features_nether_end.inc"

// The phase 4 features (docs/decoration-pipeline.md).
bool FeatureSet::Impl::placeMore(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z,
                                 const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const {
    const auto isBlock = [this](Block b, int block) { return static_cast<int>(blockOf(b)) == block; };
    switch (f.type) {
        case Feature::Type::Spring: {  // SpringFeature
            if (!in(f.replaceableSet, region.get(x, y + 1, z))) return false;
            if (f.requiresBelow && !in(f.replaceableSet, region.get(x, y - 1, z))) return false;
            const Block here = region.get(x, y, z);
            if (!registry->isAir(here) && !in(f.replaceableSet, here)) return false;
            int rocks = 0, holes = 0;
            for (const int d : {4, 5, 2, 3, 0}) {
                const Block b = region.get(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]);
                rocks += in(f.replaceableSet, b) ? 1 : 0;
                holes += registry->isAir(b) ? 1 : 0;
            }
            if (rocks != f.rocks || holes != f.holes) return false;
            region.set(x, y, z, f.state);
            return true;
        }
        case Feature::Type::FreezeTopLayer: {  // SnowAndFreezeFeature: ice on still water, snow on the ground, where it is cold enough
            const worldgen::BiomeTemperatureNoise& noise = worldgen::BiomeTemperatureNoise::instance();
            const auto cold = [&](worldgen::BiomeId b, int px, int py, int pz) {  // !Biome.warmEnoughToRain
                const worldgen::BiomeInfo& info = biomes->info(b);
                const float base = info.temperatureModifier == worldgen::TemperatureModifier::Frozen ? noise.frozen(px, pz, info.temperature) : info.temperature;
                return noise.lapse(base, px, py, pz, 63) < 0.15f;
            };
            for (int dx = 0; dx < 16; ++dx) {
                for (int dz = 0; dz < 16; ++dz) {
                    const int px = x + dx, pz = z + dz;
                    const int top = height(region, Heightmap::MotionBlocking, px, pz);
                    const worldgen::BiomeId biome = biomeAt(px, top, pz);
                    const int below = top - 1;
                    // (block light is 0 while a world is made)
                    if (below >= kMinY && below < kMaxY && cold(biome, px, below, pz)) {
                        const Block b = region.get(px, below, pz);
                        if (isBlock(b, waterBlock) && registry->get(b, "level") == "0") region.set(px, below, pz, ice);
                    }
                    if (top >= kMinY && top < kMaxY && cold(biome, px, top, pz)) {
                        const Block b = region.get(px, top, pz);
                        const Block ground = region.get(px, below, pz);
                        bool survives = false;  // SnowLayerBlock.canSurvive
                        if (in(snowCannot, ground)) survives = false;
                        else if (in(snowOverride, ground)) survives = true;
                        else survives = fullFace(ground, 1) || (isBlock(ground, snowLayerBlock) && registry->get(ground, "layers") == "8");
                        if ((registry->isAir(b) || isBlock(b, snowLayerBlock)) && survives) {
                            region.set(px, top, pz, snowLayer);
                            const Block g = region.get(px, below, pz);
                            if (!registry->get(g, "snowy").empty()) region.set(px, below, pz, registry->with(g, "snowy", "true"));
                        }
                    }
                }
            }
            return true;
        }
        case Feature::Type::BlueIce: {  // BlueIceFeature
            if (y > 63 - 1) return false;
            if (!isBlock(region.get(x, y, z), waterBlock) && !isBlock(region.get(x, y - 1, z), waterBlock)) return false;
            bool nearby = false;
            for (int d = 1; d < 6 && !nearby; ++d) nearby = isBlock(region.get(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]), packedIceBlock);
            if (!nearby) return false;
            region.set(x, y, z, blueIce);
            for (int i = 0; i < 200; ++i) {
                const int dyA = r.nextInt(5);
                const int dy = dyA - r.nextInt(6);
                int radius = 3;
                if (dy < 2) radius += dy / 2;
                if (radius < 1) continue;
                const int dxA = r.nextInt(radius);
                const int dx = dxA - r.nextInt(radius);
                const int dzA = r.nextInt(radius);
                const int dz = dzA - r.nextInt(radius);
                const int px = x + dx, py = y + dy, pz = z + dz;
                const Block b = region.get(px, py, pz);
                if (!registry->isAir(b) && !isBlock(b, waterBlock) && !isBlock(b, packedIceBlock) && !isBlock(b, iceBlock)) continue;
                for (const auto& d : kDirs) {
                    if (isBlock(region.get(px + d[0], py + d[1], pz + d[2]), blueIceBlock)) {
                        region.set(px, py, pz, blueIce);
                        break;
                    }
                }
            }
            return true;
        }
        case Feature::Type::BlockBlob: {  // BlockBlobFeature: three overlapping balls, each a step down the slope
            for (; y > kMinY + 3; --y) {
                if (test(f.predicate, region, x, y - 1, z)) break;
            }
            if (y <= kMinY + 3) return false;
            for (int i = 0; i < 3; ++i) {
                const int rx = r.nextInt(2);
                const int ry = r.nextInt(2);
                const int rz = r.nextInt(2);
                const float radius = static_cast<float>(rx + ry + rz) * 0.333f + 0.5f;
                for (int pz = z - rz; pz <= z + rz; ++pz) {  // (BlockPos.betweenClosed: x fastest, then y)
                    for (int py = y - ry; py <= y + ry; ++py) {
                        for (int px = x - rx; px <= x + rx; ++px) {
                            const double dx = px - x, dy = py - y, dz = pz - z;
                            if (dx * dx + dy * dy + dz * dz <= static_cast<double>(radius * radius)) region.set(px, py, pz, f.state);
                        }
                    }
                }
                x += -1 + r.nextInt(2);
                y -= r.nextInt(2);
                z += -1 + r.nextInt(2);
            }
            return true;
        }
        case Feature::Type::Vines: {  // VinesFeature: a vine on the first face (up, north, south, west, east) it can hang from
            if (!registry->isAir(region.get(x, y, z))) return false;
            static const char* const kFaces[6] = {"down", "up", "north", "south", "west", "east"};
            for (int d = 1; d < 6; ++d) {
                if (fullFace(region.get(x + kDirs[d][0], y + kDirs[d][1], z + kDirs[d][2]), d ^ 1)) {
                    region.set(x, y, z, registry->with(vineDefault, kFaces[d], "true"));
                    return true;
                }
            }
            return false;
        }
        case Feature::Type::UnderwaterMagma: {  // UnderwaterMagmaFeature: magma in the floor under water
            if (!isBlock(region.get(x, y, z), waterBlock)) return false;
            int floorY = y;
            for (int distance = 1; distance < f.searchRange && isBlock(region.get(x, floorY, z), waterBlock); ++distance) --floorY;
            if (isBlock(region.get(x, floorY, z), waterBlock)) return false;
            bool any = false;
            for (int pz = z - f.radius; pz <= z + f.radius; ++pz) {
                for (int py = floorY - f.radius; py <= floorY + f.radius; ++py) {
                    for (int px = x - f.radius; px <= x + f.radius; ++px) {
                        if (!(r.nextFloat() < f.probability)) continue;
                        const Block b = region.get(px, py, pz);
                        if (isBlock(b, waterBlock) || registry->isAir(b) || !fullFace(region.get(px, py - 1, pz), 1)) continue;
                        bool closed = true;
                        for (const int d : {2, 5, 3, 4}) closed = closed && fullFace(region.get(px + kDirs[d][0], py, pz + kDirs[d][2]), d ^ 1);
                        if (!closed) continue;
                        region.set(px, py, pz, magma);
                        any = true;
                    }
                }
            }
            return any;
        }
        case Feature::Type::Spike: {  // SpikeFeature (ice spikes)
            while (registry->isAir(region.get(x, y, z)) && y > kMinY + 2) --y;
            if (!test(f.predicate, region, x, y, z)) return false;
            y += r.nextInt(4);
            const int tall = r.nextInt(4) + 7;
            const int base = tall / 4 + r.nextInt(2);
            if (base > 1 && r.nextInt(60) == 0) y += 10 + r.nextInt(30);
            const auto part = [&](int px, int py, int pz) {
                if (registry->isAir(region.get(px, py, pz)) || test(f.predicate2, region, px, py, pz)) region.set(px, py, pz, f.state);
            };
            for (int layer = 0; layer < tall; ++layer) {
                const float radius = (1.0f - static_cast<float>(layer) / static_cast<float>(tall)) * static_cast<float>(base);
                const int ceil = static_cast<int>(std::ceil(radius));
                for (int dx = -ceil; dx <= ceil; ++dx) {
                    const float fx = static_cast<float>(std::abs(dx)) - 0.25f;
                    for (int dz = -ceil; dz <= ceil; ++dz) {
                        const float fz = static_cast<float>(std::abs(dz)) - 0.25f;
                        if ((dx != 0 || dz != 0) && fx * fx + fz * fz > radius * radius) continue;
                        if ((dx == -ceil || dx == ceil || dz == -ceil || dz == ceil) && r.nextFloat() > 0.75f) continue;
                        part(x + dx, y + layer, z + dz);
                        if (layer != 0 && ceil > 1) part(x + dx, y - layer, z + dz);
                    }
                }
            }
            const int roots = std::clamp(base - 1, 0, 1);
            for (int dx = -roots; dx <= roots; ++dx) {
                for (int dz = -roots; dz <= roots; ++dz) {
                    int py = y - 1, left = 50;
                    if (std::abs(dx) == 1 && std::abs(dz) == 1) left = r.nextInt(5);
                    while (py > 50) {
                        const Block b = region.get(x + dx, py, z + dz);
                        if (!registry->isAir(b) && !test(f.predicate2, region, x + dx, py, z + dz) && b != f.state) break;
                        region.set(x + dx, py, z + dz, f.state);
                        --py;
                        if (--left <= 0) {
                            py -= r.nextInt(5) + 1;
                            left = r.nextInt(5);
                        }
                    }
                }
            }
            return true;
        }
        case Feature::Type::Lake: {  // LakeFeature: a few ellipsoids in a 16 x 8 x 16 box, fluid below the middle, air above, a barrier round it
            if (y <= kMinY + 4) return false;
            x -= 8;
            y -= 4;
            z -= 8;
            std::array<std::uint8_t, 256> grid{};  // [x * 16 + z], bit y
            const int spots = r.nextInt(4) + 4;
            for (int i = 0; i < spots; ++i) {
                const double xr = r.nextDouble() * 6.0 + 3.0;
                const double yr = r.nextDouble() * 4.0 + 2.0;
                const double zr = r.nextDouble() * 6.0 + 3.0;
                const double xp = r.nextDouble() * (16.0 - xr - 2.0) + 1.0 + xr / 2.0;
                const double yp = r.nextDouble() * (8.0 - yr - 4.0) + 2.0 + yr / 2.0;
                const double zp = r.nextDouble() * (16.0 - zr - 2.0) + 1.0 + zr / 2.0;
                for (int xx = 1; xx < 15; ++xx) {
                    for (int zz = 1; zz < 15; ++zz) {
                        for (int yy = 1; yy < 7; ++yy) {
                            const double dx = (xx - xp) / (xr / 2.0), dy = (yy - yp) / (yr / 2.0), dz = (zz - zp) / (zr / 2.0);
                            if (dx * dx + dy * dy + dz * dz < 1.0) grid[static_cast<std::size_t>(xx * 16 + zz)] |= static_cast<std::uint8_t>(1u << yy);
                        }
                    }
                }
            }
            std::array<std::uint8_t, 256> edge{};  // not in the lake, beside a cell that is
            for (int i = 0; i < 256; ++i) {
                const int xx = i / 16, zz = i % 16;
                const std::uint8_t c = grid[static_cast<std::size_t>(i)];
                unsigned near = static_cast<std::uint8_t>(c << 1) | static_cast<unsigned>(c >> 1);
                if (xx < 15) near |= grid[static_cast<std::size_t>(i + 16)];
                if (xx > 0) near |= grid[static_cast<std::size_t>(i - 16)];
                if (zz < 15) near |= grid[static_cast<std::size_t>(i + 1)];
                if (zz > 0) near |= grid[static_cast<std::size_t>(i - 1)];
                edge[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(~c & near);
            }
            const Block fluid = stateFrom(f.providers[0], r, region, x, y, z);
            for (int xx = 0; xx < 16; ++xx) {
                for (int zz = 0; zz < 16; ++zz) {
                    for (int yy = 0; yy < 8; ++yy) {
                        if (((edge[static_cast<std::size_t>(xx * 16 + zz)] >> yy) & 1) == 0) continue;
                        const Block b = region.get(x + xx, y + yy, z + zz);
                        if (yy >= 4 && registry->state(b).has(kStateLiquid)) return false;
                        if (yy < 4 && !isSolid(b) && b != fluid) return false;
                        if (!test(f.predicate, region, x + xx, y + yy, z + zz)) return false;
                    }
                }
            }
            for (int xx = 0; xx < 16; ++xx) {
                for (int zz = 0; zz < 16; ++zz) {
                    for (int yy = 0; yy < 8; ++yy) {
                        if (((grid[static_cast<std::size_t>(xx * 16 + zz)] >> yy) & 1) == 0) continue;
                        if (test(f.predicate2, region, x + xx, y + yy, z + zz)) region.set(x + xx, y + yy, z + zz, yy >= 4 ? caveAir : fluid);
                    }
                }
            }
            const Block barrier = stateFrom(f.providers[1], r, region, x, y, z);
            if (!registry->isAir(barrier)) {
                for (int xx = 0; xx < 16; ++xx) {
                    for (int zz = 0; zz < 16; ++zz) {
                        for (int yy = 0; yy < 8; ++yy) {
                            if (((edge[static_cast<std::size_t>(xx * 16 + zz)] >> yy) & 1) == 0) continue;
                            if (yy >= 4 && r.nextInt(2) == 0) continue;
                            if (isSolid(region.get(x + xx, y + yy, z + zz)) && test(f.predicate3, region, x + xx, y + yy, z + zz)) region.set(x + xx, y + yy, z + zz, barrier);
                        }
                    }
                }
            }
            // ponytail: a water lake's ice on top is left out; the data's only water lake is in the sulfur caves, too warm to freeze.
            return true;
        }
        case Feature::Type::MonsterRoom: {  // MonsterRoomFeature (dungeons)
            const auto safeSet = [&](int px, int py, int pz, Block s) {
                if (!in(featuresCannotReplace, region.get(px, py, pz))) region.set(px, py, pz, s);
            };
            const int xr = r.nextInt(2) + 2;
            const int zr = r.nextInt(2) + 2;
            const int minX = -xr - 1, maxX = xr + 1, minZ = -zr - 1, maxZ = zr + 1;
            int holes = 0;
            for (int dx = minX; dx <= maxX; ++dx) {
                for (int dy = -1; dy <= 4; ++dy) {
                    for (int dz = minZ; dz <= maxZ; ++dz) {
                        const int px = x + dx, py = y + dy, pz = z + dz;
                        if ((dy == -1 || dy == 4) && !isSolid(region.get(px, py, pz))) return false;
                        if ((dx == minX || dx == maxX || dz == minZ || dz == maxZ) && dy == 0 && registry->isAir(region.get(px, py, pz)) &&
                            registry->isAir(region.get(px, py + 1, pz))) {
                            ++holes;
                        }
                    }
                }
            }
            if (holes < 1 || holes > 5) return false;
            for (int dx = minX; dx <= maxX; ++dx) {
                for (int dy = 3; dy >= -1; --dy) {
                    for (int dz = minZ; dz <= maxZ; ++dz) {
                        const int px = x + dx, py = y + dy, pz = z + dz;
                        const Block wall = region.get(px, py, pz);
                        if (dx == minX || dy == -1 || dz == minZ || dx == maxX || dz == maxZ) {
                            if (py >= kMinY && !isSolid(region.get(px, py - 1, pz))) {
                                region.set(px, py, pz, caveAir);
                            } else if (isSolid(wall) && !isBlock(wall, chestBlock)) {
                                Block s = cobblestone;
                                if (dy == -1 && r.nextInt(4) != 0) s = mossyCobblestone;
                                safeSet(px, py, pz, s);
                            }
                        } else if (!isBlock(wall, chestBlock) && !isBlock(wall, spawnerBlock)) {
                            safeSet(px, py, pz, caveAir);
                        }
                    }
                }
            }
            static const char* const kFacing[4] = {"north", "east", "south", "west"};
            for (int chestNo = 0; chestNo < 2; ++chestNo) {
                for (int attempt = 0; attempt < 3; ++attempt) {
                    const int cx = x + r.nextInt(xr * 2 + 1) - xr;
                    const int cz = z + r.nextInt(zr * 2 + 1) - zr;
                    if (!registry->isAir(region.get(cx, y, cz))) continue;
                    int walls = 0;
                    for (const auto& h : kHorizontal) walls += isSolid(region.get(cx + h[0], y, cz + h[1])) ? 1 : 0;
                    if (walls != 1) continue;
                    // StructurePiece.reorient: face away from the one solid neighbour, else turn from north past solid ones.
                    const auto solidRender = [&](int d) { return registry->state(region.get(cx + kHorizontal[d][0], y, cz + kHorizontal[d][1])).has(kStateOpaqueCube); };
                    int facing = -1, solidSide = -1;
                    bool chestBeside = false;
                    for (int d = 0; d < 4; ++d) {
                        const Block b = region.get(cx + kHorizontal[d][0], y, cz + kHorizontal[d][1]);
                        if (isBlock(b, chestBlock)) {
                            chestBeside = true;
                            break;
                        }
                        if (solidRender(d)) {
                            if (solidSide >= 0) {
                                solidSide = -1;
                                break;
                            }
                            solidSide = d;
                        }
                    }
                    if (chestBeside) facing = 0;
                    else if (solidSide >= 0) facing = (solidSide + 2) % 4;
                    else {
                        facing = 0;
                        if (solidRender(facing)) facing = (facing + 2) % 4;
                        if (solidRender(facing)) facing = (facing + 1) % 4;
                        if (solidRender(facing)) facing = (facing + 2) % 4;
                    }
                    safeSet(cx, y, cz, registry->with(chest, "facing", kFacing[facing]));
                    (void)r.nextLong();  // (RandomizableContainer.setBlockEntityLootTable: the loot seed)
                    region.addLoot(cx, y, cz, "chests/simple_dungeon");
                    break;
                }
            }
            if (trace) std::printf("[room] %d,%d,%d\n", x, y, z);
            safeSet(x, y, z, spawner);
            if (isBlock(region.get(x, y, z), spawnerBlock)) {  // (the spawner's mob: MonsterRoomFeature.MOBS)
                static constexpr const char* kMobs[4] = {"skeleton", "zombie", "zombie", "spider"};
                region.addLoot(x, y, z, std::string("spawner:") + kMobs[r.nextInt(4)]);
            }
            return true;
        }
        case Feature::Type::Iceberg: return placeIceberg(f, region, r, x, z);
        default: return false;
    }
}

// IcebergFeature. Draws sit in separate statements: Java takes `a + nextInt() - nextInt()` left to right, C++ may not.
bool FeatureSet::Impl::placeIceberg(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int ox, int oz) const {
    constexpr int oy = 63;  // (the sea level)
    const auto same = [this](Block a, Block b) { return blockOf(a) == blockOf(b); };
    const auto icebergState = [&](Block s) { return static_cast<int>(blockOf(s)) == packedIceBlock || same(s, snowBlock) || same(s, blueIce); };
    const auto pow2 = [](int v) { return static_cast<double>(v) * static_cast<double>(v); };
    const auto ceilF = [](float v) { return static_cast<int>(std::ceil(static_cast<double>(v))); };
    const auto signedEllipse = [](int xo, int zo, int cx, int cz, int a, int c, double angle) {
        const double dx = xo - cx, dz = zo - cz;
        const double u = (dx * std::cos(angle) - dz * std::sin(angle)) / a, w = (dx * std::sin(angle) + dz * std::cos(angle)) / c;
        return u * u + w * w - 1.0;
    };
    const auto radiusRound = [&](int y, int height, int width) {
        const float k = 3.5f - r.nextFloat();
        float scale = (1.0f - static_cast<float>(pow2(y)) / (static_cast<float>(height) * k)) * static_cast<float>(width);
        if (height > 15 + r.nextInt(5)) {
            const int temp = y < 3 + r.nextInt(6) ? y / 2 : y;
            scale = (1.0f - static_cast<float>(temp) / (static_cast<float>(height) * k * 0.4f)) * static_cast<float>(width);
        }
        return ceilF(scale / 2.0f);
    };
    const auto radiusSteep = [&](int y, int height, int width) {
        const float k = 1.0f + r.nextFloat() / 2.0f;
        return ceilF((1.0f - static_cast<float>(y) / (static_cast<float>(height) * k)) * static_cast<float>(width) / 2.0f);
    };

    const bool snowOnTop = r.nextDouble() > 0.7;
    const double angle = r.nextDouble() * 2.0 * 3.141592653589793;
    const int ellipseA = 11 - r.nextInt(5);
    const int ellipseC = 3 + r.nextInt(3);
    const bool isEllipse = r.nextDouble() > 0.7;
    int over = isEllipse ? r.nextInt(6) + 6 : r.nextInt(15) + 3;
    if (!isEllipse && r.nextDouble() > 0.9) over += r.nextInt(19) + 7;
    const int under = std::min(over + r.nextInt(11), 18);
    const int widthA = r.nextInt(7);
    const int width = std::min(over + widthA - r.nextInt(5), 11);
    const int a = isEllipse ? ellipseA : 11;

    const auto generateBlock = [&](int height, int xo, int y, int zo, int radius, int ea, int ec) {
        double sd = 0.0;
        if (isEllipse) {
            int c = ec;
            if (y > 0 && height - y <= 3) c -= 4 - (height - y);
            sd = signedEllipse(xo, zo, 0, 0, ea, c, angle);
        } else {
            const float off = 10.0f * std::clamp(r.nextFloat(), 0.2f, 0.8f) / static_cast<float>(radius);
            sd = static_cast<double>(off) + pow2(xo) + pow2(zo) - pow2(radius);
        }
        if (!(sd < 0.0)) return;
        const int px = ox + xo, py = oy + y, pz = oz + zo;
        const double compare = isEllipse ? -0.5 : static_cast<double>(-6 - r.nextInt(3));
        if (sd > compare && r.nextDouble() > 0.9) return;
        const Block b = region.get(px, py, pz);
        if (!registry->isAir(b) && !same(b, snowBlock) && !same(b, ice) && !same(b, waterSource)) return;
        const bool randomness = !isEllipse || r.nextDouble() > 0.05;
        bool snow = snowOnTop && !same(b, waterSource);
        if (snow) snow = static_cast<double>(height - y) <= static_cast<double>(r.nextInt(std::max(1, height / (isEllipse ? 3 : 2)))) + height * 0.6;
        region.set(px, py, pz, snow && randomness ? snowBlock : f.state);
    };

    for (int xo = -a; xo < a; ++xo) {
        for (int zo = -a; zo < a; ++zo) {
            for (int y = 0; y < over; ++y) {
                const int radius = isEllipse ? ceilF((1.0f - static_cast<float>(pow2(y)) / (static_cast<float>(over) * 1.0f)) * static_cast<float>(width) / 2.0f)
                                             : radiusRound(y, over, width);
                if (isEllipse || xo < radius) generateBlock(over, xo, y, zo, radius, a, ellipseC);
            }
        }
    }
    // smooth
    const int sa = isEllipse ? ellipseA : width / 2;
    for (int sx = -sa; sx <= sa; ++sx) {
        for (int sz = -sa; sz <= sa; ++sz) {
            for (int y = 0; y <= over; ++y) {
                const int px = ox + sx, py = oy + y, pz = oz + sz;
                const Block b = region.get(px, py, pz);
                if (!icebergState(b) && !same(b, snowLayer)) continue;
                if (registry->isAir(region.get(px, py - 1, pz))) {
                    region.set(px, py, pz, air);
                    region.set(px, py + 1, pz, air);
                } else if (icebergState(b)) {
                    int open = 0;
                    for (const auto& h : {std::pair{-1, 0}, std::pair{1, 0}, std::pair{0, -1}, std::pair{0, 1}}) open += icebergState(region.get(px + h.first, py, pz + h.second)) ? 0 : 1;
                    if (open >= 3) region.set(px, py, pz, air);
                }
            }
        }
    }
    for (int xo = -a; xo < a; ++xo) {
        for (int zo = -a; zo < a; ++zo) {
            for (int y = -1; y > -under; --y) {
                const int newA = isEllipse ? ceilF(static_cast<float>(a) * (1.0f - static_cast<float>(pow2(y)) / (static_cast<float>(under) * 8.0f))) : a;
                const int radius = radiusSteep(-y, under, width);
                if (xo < radius) generateBlock(under, xo, y, zo, radius, newA, ellipseC);
            }
        }
    }
    const bool cutOut = isEllipse ? r.nextDouble() > 0.1 : r.nextDouble() > 0.7;
    if (cutOut) {
        const int signX = r.nextBoolean() ? -1 : 1;
        const int signZ = r.nextBoolean() ? -1 : 1;
        int xOff = r.nextInt(std::max(1, width / 2 - 2));
        if (r.nextBoolean()) xOff = width / 2 + 1 - r.nextInt(std::max(1, width - width / 2 - 1));
        int zOff = r.nextInt(std::max(1, width / 2 - 2));
        if (r.nextBoolean()) zOff = width / 2 + 1 - r.nextInt(std::max(1, width - width / 2 - 1));
        if (isEllipse) zOff = xOff = r.nextInt(std::max(1, ellipseA - 5));
        const int lx = signX * xOff, lz = signZ * zOff;
        const double cutAngle = isEllipse ? angle + 3.141592653589793 / 2.0 : r.nextDouble() * 2.0 * 3.141592653589793;
        const auto carve = [&](int radius, int y, bool underWater) {
            const int ca = radius + 1 + ellipseA / 3;
            const int cc = std::min(radius - 3, 3) + ellipseC / 2 - 1;
            for (int xo = -ca; xo < ca; ++xo) {
                for (int zo = -ca; zo < ca; ++zo) {
                    if (!(signedEllipse(xo, zo, lx, lz, ca, cc, cutAngle) < 0.0)) continue;
                    const int px = ox + xo, py = oy + y, pz = oz + zo;
                    const Block b = region.get(px, py, pz);
                    if (!icebergState(b) && !same(b, snowBlock)) continue;
                    if (underWater) {
                        region.set(px, py, pz, waterSource);
                    } else {
                        region.set(px, py, pz, air);
                        if (same(region.get(px, py + 1, pz), snowLayer)) region.set(px, py + 1, pz, air);
                    }
                }
            }
        };
        for (int y = 0; y < over - 3; ++y) carve(radiusRound(y, over, width), y, false);
        for (int y = -1; y > -over + r.nextInt(5); --y) carve(radiusSteep(-y, over, width), y, true);
    }
    return true;
}

// MultifaceGrowthFeature (glow lichen, sculk veins) with MultifaceSpreader's spreading on placement.
bool FeatureSet::Impl::placeMultiface(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const {
    static const char* const kFaceNames[6] = {"down", "up", "north", "south", "west", "east"};
    const int self = static_cast<int>(blockOf(f.state));
    const auto isSelf = [&](Block b) { return static_cast<int>(blockOf(b)) == self; };
    const auto airOrWater = [&](Block b) { return registry->isAir(b) || static_cast<int>(blockOf(b)) == waterBlock; };
    const auto hasFace = [&](Block b, int d) { return registry->get(b, kFaceNames[d]) == "true"; };
    const auto shuffle = [&r](std::vector<int>& v) {  // (Util.shuffle)
        for (int i = static_cast<int>(v.size()); i > 1; --i) std::swap(v[static_cast<std::size_t>(i - 1)], v[static_cast<std::size_t>(r.nextInt(i))]);
    };
    const auto step = [](std::array<int, 3> p, int d) { return std::array<int, 3>{p[0] + kDirs[d][0], p[1] + kDirs[d][1], p[2] + kDirs[d][2]}; };
    const auto at = [&](const std::array<int, 3>& p) { return region.get(p[0], p[1], p[2]); };
    // MultifaceBlock.isValidStateForPlacement / getStateForPlacement: kNoBlock when it cannot grow that face there.
    const auto stateFor = [&](Block old, const std::array<int, 3>& p, int d) {
        if (isSelf(old) && hasFace(old, d)) return kNoBlock;
        if (!fullFace(at(step(p, d)), d ^ 1)) return kNoBlock;  // (canAttachTo: the neighbour's face toward this block)
        Block s = f.state;
        if (isSelf(old)) s = old;
        else if (isWaterSource(old)) s = registry->with(f.state, "waterlogged", "true");
        return registry->with(s, kFaceNames[d], "true");
    };
    const auto defaultReplaceable = [&](Block b) { return registry->isAir(b) || isSelf(b) || (static_cast<int>(blockOf(b)) == waterBlock && isWaterSource(b)); };
    const auto canSpreadInto = [&](const std::array<int, 3>& source, const std::array<int, 3>& target, int face) {
        const Block existing = at(target);
        bool replaceable = false;
        if (f.sculk) {  // (SculkVeinBlock's spreader)
            const int against = static_cast<int>(blockOf(at(step(target, face))));
            if (against == sculkBlock || against == sculkCatalystBlock || against == movingPistonBlock) return false;
            bool blocked = false;
            if (std::abs(source[0] - target[0]) + std::abs(source[1] - target[1]) + std::abs(source[2] - target[2]) == 2) {
                blocked = fullFace(at(step(source, face ^ 1)), face);
            }
            const StateInfo& info = registry->state(existing);
            const bool fluid = water(existing) || lava(existing);
            if (blocked || (fluid && !isWaterSource(existing)) || in(fire, existing)) return false;
            replaceable = info.has(kStateReplaceable) || defaultReplaceable(existing);
        } else {
            replaceable = defaultReplaceable(existing);
        }
        return replaceable && stateFor(existing, target, face) != kNoBlock;
    };
    // spreadFromFaceTowardDirection: the same block's other face, the next block's same face, or round the corner.
    const auto spread = [&](Block s, const std::array<int, 3>& p, int from, int toward) {
        if (from / 2 == toward / 2) return false;
        if (!(f.sculk && !isSelf(s)) && !(hasFace(s, from) && !hasFace(s, toward))) return false;
        const std::array<std::pair<std::array<int, 3>, int>, 3> kinds = {
            std::pair{p, toward}, std::pair{step(p, toward), from}, std::pair{step(step(p, toward), from), toward ^ 1}};
        for (const auto& [target, face] : kinds) {
            if (!canSpreadInto(p, target, face)) continue;
            const Block next = stateFor(at(target), target, face);
            if (next == kNoBlock) return false;
            region.set(target[0], target[1], target[2], next);
            return true;
        }
        return false;
    };
    const auto placeGrowth = [&](const std::array<int, 3>& p, Block old, const std::vector<int>& dirs) {
        for (const int d : dirs) {
            if (!in(f.replaceableSet, at(step(p, d)))) continue;
            const Block s = stateFor(old, p, d);
            if (s == kNoBlock) return false;
            region.set(p[0], p[1], p[2], s);
            if (r.nextFloat() < f.probability) {
                std::vector<int> all = {0, 1, 2, 3, 4, 5};
                shuffle(all);
                for (const int toward : all) {
                    if (spread(s, p, d, toward)) break;
                }
            }
            return true;
        }
        return false;
    };

    const std::array<int, 3> origin{x, y, z};
    if (!airOrWater(at(origin))) return false;
    std::vector<int> dirs = f.directions;
    shuffle(dirs);
    if (placeGrowth(origin, at(origin), dirs)) return true;
    for (const int search : dirs) {
        std::vector<int> placement;
        for (const int d : f.directions) {
            if (d != (search ^ 1)) placement.push_back(d);
        }
        shuffle(placement);
        const std::array<int, 3> p = step(origin, search);  // (the game's search loop keeps landing on the first neighbour)
        for (int i = 0; i < f.searchRange; ++i) {
            const Block b = at(p);
            if (!airOrWater(b) && !isSelf(b)) break;
            if (placeGrowth(p, b, placement)) return true;
        }
    }
    return false;
}

// GeodeFeature: shells round a few points, with the world seed's own noise on their edges.
bool FeatureSet::Impl::placeGeode(const GeodeConfig& g, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    const auto safeSet = [&](int px, int py, int pz, Block s) {
        if (!in(g.cannotReplace, region.get(px, py, pz))) region.set(px, py, pz, s);
    };
    const int numPoints = g.distributionPoints.sample(r);
    worldgen::LegacyRandomSource noiseRandom(region.worldSeed());
    // (NormalNoise.create(random, -4, 1.0): positional octaves from a legacy random, scaled the old way)
    worldgen::NoiseParameters params;
    params.baseOctave = -4;
    params.normalize = worldgen::NoiseNormalize::Legacy;
    const worldgen::NormalNoise noise = worldgen::NormalNoise::create(noiseRandom, params);
    const double crackAdjust = static_cast<double>(numPoints) / static_cast<double>(g.outerWallMax);
    const double innerAir = 1.0 / std::sqrt(g.layers[0]);
    const double innermost = 1.0 / std::sqrt(g.layers[1] + crackAdjust);
    const double innerCrust = 1.0 / std::sqrt(g.layers[2] + crackAdjust);
    const double outerCrust = 1.0 / std::sqrt(g.layers[3] + crackAdjust);
    const double crackSize = 1.0 / std::sqrt(g.baseCrackSize + r.nextDouble() / 2.0 + (numPoints > 3 ? crackAdjust : 0.0));
    const bool crack = static_cast<double>(r.nextFloat()) < g.crackChance;
    int invalid = 0;
    std::vector<std::pair<std::array<int, 3>, int>> points;
    for (int i = 0; i < numPoints; ++i) {
        const int px = g.outerWallDistance.sample(r);
        const int py = g.outerWallDistance.sample(r);
        const int pz = g.outerWallDistance.sample(r);
        const Block b = region.get(ox + px, oy + py, oz + pz);
        if ((registry->isAir(b) || in(g.invalid, b)) && ++invalid > g.invalidThreshold) return false;
        points.push_back({{ox + px, oy + py, oz + pz}, g.pointOffset.sample(r)});
    }
    std::vector<std::array<int, 3>> crackPoints;
    if (crack) {
        const int index = r.nextInt(4);
        const int o = numPoints * 2 + 1;
        const int cx = index == 0 || index == 2 ? o : 0, cz = index == 1 || index == 2 ? o : 0;
        for (const int cy : {7, 5, 1}) crackPoints.push_back({ox + cx, oy + cy, oz + cz});
    }
    const auto distSqr = [](int ax, int ay, int az, const std::array<int, 3>& b) {
        const double dx = ax - b[0], dy = ay - b[1], dz = az - b[2];
        return dx * dx + dy * dy + dz * dz;
    };
    std::vector<std::array<int, 3>> potential;
    // Most of the box is outside whatever the noise says: a block that far from every point (or whose sum the noise's furthest cannot lift to the
    // crust) is passed over without a noise sample, which was most of a geode's time. The rest is worked out as before.
    const double furthest = static_cast<double>(noise.bound()) * std::fabs(g.noiseMultiplier) * static_cast<double>(numPoints) + 1e-6;
    const double needed = outerCrust - furthest;
    const double reach = needed > 0.0 ? static_cast<double>(numPoints) / needed : 1e6;
    const double reachSqr = reach * reach;
    for (int pz = oz + g.minGenOffset; pz <= oz + g.maxGenOffset; ++pz) {  // (BlockPos.betweenClosed: x fastest, then y)
        for (int py = oy + g.minGenOffset; py <= oy + g.maxGenOffset; ++py) {
            for (int px = ox + g.minGenOffset; px <= ox + g.maxGenOffset; ++px) {
                double nearest = 1e18;
                for (const auto& [point, offset] : points) nearest = std::min(nearest, distSqr(px, py, pz, point));
                if (nearest > reachSqr) continue;
                double without = 0.0;
                for (const auto& [point, offset] : points) without += 1.0 / std::sqrt(distSqr(px, py, pz, point) + offset);
                if (without < needed) continue;
                const double noiseOffset = static_cast<double>(noise.get(px, py, pz)) * g.noiseMultiplier;
                double shell = 0.0;
                for (const auto& [point, offset] : points) shell += 1.0 / std::sqrt(distSqr(px, py, pz, point) + offset) + noiseOffset;
                if (shell < outerCrust) continue;
                if (shell >= innerAir) {
                    safeSet(px, py, pz, stateFrom(g.filling, r, region, px, py, pz));
                    continue;
                }
                double crackSum = 0.0;
                for (const auto& point : crackPoints) crackSum += 1.0 / std::sqrt(distSqr(px, py, pz, point) + g.crackPointOffset) + noiseOffset;
                if (crack && crackSum >= crackSize) {
                    safeSet(px, py, pz, air);
                } else if (shell >= innermost) {
                    const bool alternate = static_cast<double>(r.nextFloat()) < g.alternateChance;
                    safeSet(px, py, pz, stateFrom(alternate ? g.alternateInner : g.inner, r, region, px, py, pz));
                    if ((!g.requireAlternate || alternate) && static_cast<double>(r.nextFloat()) < g.potentialChance) potential.push_back({px, py, pz});
                } else if (shell >= innerCrust) {
                    safeSet(px, py, pz, stateFrom(g.middle, r, region, px, py, pz));
                } else {
                    safeSet(px, py, pz, stateFrom(g.outer, r, region, px, py, pz));
                }
            }
        }
    }
    static const char* const kFaceNames[6] = {"down", "up", "north", "south", "west", "east"};
    for (const auto& c : potential) {
        Block s = g.innerPlacements[static_cast<std::size_t>(r.nextInt(static_cast<int>(g.innerPlacements.size())))];
        for (int d = 0; d < 6; ++d) {
            for (const BlockProperty& prop : registry->type(s).properties) {
                if (prop.name == "facing" && prop.values.size() == 6) s = registry->with(s, "facing", kFaceNames[d]);
            }
            const int tx = c[0] + kDirs[d][0], ty = c[1] + kDirs[d][1], tz = c[2] + kDirs[d][2];
            const Block existing = region.get(tx, ty, tz);
            const bool source = isWaterSource(existing) || (lava(existing) && registry->state(existing).fluidLevel == 0);
            if (!registry->get(s, "waterlogged").empty()) s = registry->with(s, "waterlogged", source ? "true" : "false");
            if (registry->isAir(existing) || (static_cast<int>(blockOf(existing)) == waterBlock && registry->state(existing).fluidLevel == 0)) {  // (canClusterGrowAtState)
                safeSet(tx, ty, tz, s);
                break;
            }
        }
    }
    return true;
}

namespace {
// Column.scan in one direction from an empty (air or water) block: up to range - 1 steps through empty blocks, then the
// y reached if `edge` holds for the block there.
template <class Empty, class Edge>
std::optional<int> scanColumn(const DecorationRegion& region, int x, int y, int z, int range, int step, const Empty& empty, const Edge& edge) {
    for (int j = 1; j < range && empty(region.get(x, y, z)); ++j) y += step;
    return edge(region.get(x, y, z)) ? std::optional<int>(y) : std::nullopt;
}
float clampedLerpF(float delta, float start, float end) { return delta < 0.0f ? start : delta > 1.0f ? end : start + delta * (end - start); }
double clampedLerpD(double delta, double start, double end) { return delta < 0.0 ? start : delta > 1.0 ? end : start + delta * (end - start); }
}  // namespace

// SpeleothemUtils.growSpeleothem: one of `height` blocks, if what it hangs from or stands on can carry it.
void FeatureSet::Impl::growSpeleothem(const DripstoneConfig& c, DecorationRegion& region, int x, int y, int z, bool up, int height, bool merged) const {
    const int step = up ? 1 : -1;
    if (!speleothemBase(c, region.get(x, y - step, z))) return;
    std::vector<const char*> sequence;
    if (height >= 3) {
        sequence.push_back("base");
        for (int i = 0; i < height - 3; ++i) sequence.push_back("middle");
    }
    if (height >= 2) sequence.push_back("frustum");
    if (height >= 1) sequence.push_back(merged ? "tip_merge" : "tip");
    for (const char* thickness : sequence) {
        Block s = registry->with(registry->with(c.pointed, "vertical_direction", up ? "up" : "down"), "thickness", thickness);
        s = registry->with(s, "waterlogged", water(region.get(x, y, z)) ? "true" : "false");
        if (c.attached && thickness == sequence.front()) s = registry->with(s, "attached", "true");
        region.set(x, y, z, s);
        y += step;
    }
}

// SpeleothemFeature (pointed dripstone, sulfur spikes): one on the ceiling or the floor, with a patch of its own block round where it is attached.
bool FeatureSet::Impl::placeSpeleothem(const DripstoneConfig& c, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z) const {
    const bool above = speleothemBase(c, region.get(x, y + 1, z)), below = speleothemBase(c, region.get(x, y - 1, z));
    if (!above && !below) return false;
    const bool up = above && below ? !r.nextBoolean() : below;
    const int step = up ? 1 : -1;
    const auto patch = [&](const std::array<int, 3>& p) {
        if (in(c.replaceable, region.get(p[0], p[1], p[2]))) region.set(p[0], p[1], p[2], c.base);
    };
    const auto beside = [&](const std::array<int, 3>& p) {
        const int* d = kDirs[r.nextInt(6)];
        return std::array<int, 3>{p[0] + d[0], p[1] + d[1], p[2] + d[2]};
    };
    patch({x, y - step, z});
    for (const auto& h : kHorizontal) {
        if (r.nextFloat() > c.spreadChance) continue;
        const std::array<int, 3> one{x + h[0], y - step, z + h[1]};
        patch(one);
        if (r.nextFloat() > c.spread2Chance) continue;
        const std::array<int, 3> two = beside(one);
        patch(two);
        if (r.nextFloat() > c.spread3Chance) continue;
        patch(beside(two));
    }
    const Block next = region.get(x, y + step, z);
    const bool tall = r.nextFloat() < c.tallerChance && (registry->isAir(next) || static_cast<int>(blockOf(next)) == waterBlock);
    growSpeleothem(c, region, x, y, z, up, tall ? 2 : 1, false);
    return true;
}

// CoralTreeFeature and CoralClawFeature: `grow` puts one coral block (and what grows on it) at a position, if there is water for it.
template <class Grow>
bool FeatureSet::Impl::placeCoral(bool claw, WorldgenRandom& r, int x, int y, int z, const Grow& grow) const {
    const auto shuffle = [&](auto& list) {
        for (std::size_t i = list.size(); i > 1; --i) std::swap(list[i - 1], list[static_cast<std::size_t>(r.nextInt(static_cast<int>(i)))]);
    };
    if (!claw) {
        const int trunk = r.nextInt(3) + 1;
        for (int i = 0; i < trunk; ++i, ++y) {
            if (!grow(x, y, z)) return true;
        }
        const int branches = r.nextInt(3) + 2;
        std::array<int, 4> dirs{0, 1, 2, 3};
        shuffle(dirs);
        for (int b = 0; b < branches; ++b) {
            const int* d = kHorizontal[dirs[static_cast<std::size_t>(b)]];
            int bx = x + d[0], by = y, bz = z + d[1];
            const int length = r.nextInt(5) + 2;
            for (int i = 0, straight = 0; i < length && grow(bx, by, bz); ++i) {
                ++straight;
                ++by;
                if (i == 0 || (straight >= 2 && r.nextFloat() < 0.25f)) {
                    bx += d[0];
                    bz += d[1];
                    straight = 0;
                }
            }
        }
        return true;
    }
    if (!grow(x, y, z)) return false;
    const int front = r.nextInt(4);
    const int count = r.nextInt(2) + 2;
    std::array<int, 3> arms{front, (front + 1) & 3, (front + 3) & 3};
    shuffle(arms);
    for (int a = 0; a < count; ++a) {
        const int* d = kHorizontal[arms[static_cast<std::size_t>(a)]];
        const int first = r.nextInt(2) + 1;
        int ax = x + d[0], ay = y, az = z + d[1], length = 0;
        bool rising = false;
        if (arms[static_cast<std::size_t>(a)] == front) {
            length = r.nextInt(3) + 2;
        } else {
            ++ay;
            rising = r.nextInt(2) == 1;
            length = r.nextInt(3) + 3;
        }
        const int sx = rising ? 0 : d[0], sy = rising ? 1 : 0, sz = rising ? 0 : d[1];
        for (int i = 0; i < first && grow(ax, ay, az); ++i) {
            ax += sx;
            ay += sy;
            az += sz;
        }
        ax -= sx;
        ay += 1 - sy;
        az -= sz;
        for (int i = 0; i < length; ++i) {
            ax += kHorizontal[front][0];
            az += kHorizontal[front][1];
            if (!grow(ax, ay, az)) break;
            if (r.nextFloat() < 0.25f) ++ay;
        }
    }
    return true;
}

// CrevasseFeature: a crack in a cave's floor, two arms that wind away from the middle and narrow, with water at the bottom and a thin
// cover over the top. Its sides are made whole where the cave would break into them.
bool FeatureSet::Impl::placeCrevasse(const CrevasseConfig& c, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    struct Shaft {
        int top = 0, depth = 0;
        Block was = Block::Air;  // the floor's block there, which closes the sides
        [[nodiscard]] int bottom() const { return top - depth; }
    };
    std::map<std::pair<int, int>, Shaft> shafts;  // by x, z: carved in that order
    const int carveDepth = c.carveDepth.sample(r);
    if (oy <= kMinY + carveDepth) return false;
    const float heading = r.nextFloat() * 6.2831855f;
    const int fillDepth = c.fillDepth.sample(r);
    // the nearest floor below (x, y + range / 2, z): a block that can be carved, under air
    const auto findFloor = [&](int x, int y, int z, int range) -> std::optional<int> {
        int at = y + range / 2;
        const int lowest = std::max(kMinY, at - range);
        bool airAbove = registry->isAir(region.get(x, at + 1, z));
        for (; at >= lowest; --at) {
            if (airAbove && test(c.carvable, region, x, at, z)) return at;
            airAbove = registry->isAir(region.get(x, at, z));
        }
        return std::nullopt;
    };
    const int length = c.maxLength / 2;
    for (int arm = 0; arm < 2; ++arm) {
        float angle = heading + static_cast<float>(arm) * 3.1415927f, bend = 0.0f;
        double px = ox, pz = oz;
        int y = oy;
        for (int i = 0; i < length; ++i) {
            px += std::cos(static_cast<double>(angle));
            pz += std::sin(static_cast<double>(angle));
            const float gaussian = static_cast<float>(r.nextGaussian());
            const float strength = r.nextFloat();
            bend = bend * 0.5f + gaussian * strength * c.twistiness;
            angle += bend * c.turnFactor;
            const int mx = static_cast<int>(std::floor(px)), mz = static_cast<int>(std::floor(pz));
            const std::optional<int> middle = findFloor(mx, y, mz, c.cursorSearch);
            if (!middle) continue;
            const float taper = 1.0f - static_cast<float>(i) / static_cast<float>(length) * c.tapering;
            const float radius = std::max(static_cast<float>(c.maxWidth) * 0.5f * taper, 0.5f);
            const int depth = std::max(static_cast<int>(static_cast<float>(carveDepth) * taper), 1);
            const int reach = static_cast<int>(std::ceil(radius));
            for (int x = mx - reach; x <= mx + reach; ++x) {
                for (int z = mz - reach; z <= mz + reach; ++z) {
                    if (static_cast<float>((x - mx) * (x - mx) + (z - mz) * (z - mz)) > radius * radius || shafts.count({x, z}) != 0) continue;
                    const std::optional<int> top = findFloor(x, *middle, z, c.columnSearch);
                    if (!top) continue;
                    int blocks = 1;
                    while (blocks < depth && test(c.carvable, region, x, *top - blocks, z)) ++blocks;
                    shafts[{x, z}] = {*top, blocks - 1, region.get(x, *top, z)};
                }
            }
            y = *middle;
        }
    }
    // Only what hangs together with the middle stays, without the places where the floor steps by more than a block.
    const auto shaftAt = [&](int x, int z) -> const Shaft* {
        const auto it = shafts.find({x, z});
        return it == shafts.end() ? nullptr : &it->second;
    };
    const auto steep = [&](int x, int z) {
        for (const auto& h : kHorizontal) {
            const Shaft* beside = shaftAt(x + h[0], z + h[1]);
            if (beside != nullptr && std::abs(beside->top - shaftAt(x, z)->top) > 1) return true;
        }
        return false;
    };
    std::map<std::pair<int, int>, Shaft> kept;
    std::vector<std::pair<int, int>> open;
    const auto reachTo = [&](int x, int z) {
        const Shaft* s = shaftAt(x, z);
        if (s == nullptr || kept.count({x, z}) != 0 || steep(x, z)) return;
        kept[{x, z}] = *s;
        open.emplace_back(x, z);
    };
    reachTo(ox, oz);
    while (!open.empty()) {
        const auto [x, z] = open.back();
        open.pop_back();
        for (const auto& h : kHorizontal) reachTo(x + h[0], z + h[1]);
    }
    shafts.swap(kept);
    if (shafts.empty() || static_cast<int>(shafts.size()) < c.minFootprint) return false;

    int fillLevel = oy - fillDepth;
    for (const auto& [at, s] : shafts) fillLevel = std::min(fillLevel, s.top - 1);
    for (const auto& [at, s] : shafts) {
        const auto [x, z] = at;
        const auto close = [&](int bx, int by, int bz, Block with) {
            if (!test(c.barrier, region, bx, by, bz) && blockOf(region.get(bx, by, bz)) != blockOf(with)) region.set(bx, by, bz, s.was);
        };
        bool carved = false;
        for (int y = s.top; y >= s.bottom(); --y) {
            const Block fill = stateFrom(c.fill, r, region, x, y, z);
            const bool filled = fill != kNoBlock && y <= fillLevel;
            if (!filled) {  // (an empty part never opens onto a liquid)
                bool wet = false;
                for (const auto& h : kHorizontal) {
                    const Block b = region.get(x + h[0], y, z + h[1]);
                    wet = wet || water(b) || static_cast<int>(blockOf(b)) == lavaBlock;
                }
                if (wet) break;
            }
            const Block with = filled ? fill : Block::Air;
            for (const auto& h : kHorizontal) {
                const Shaft* beside = shaftAt(x + h[0], z + h[1]);
                if (beside == nullptr || y < beside->bottom() || y > beside->top) close(x + h[0], y, z + h[1], with);
            }
            region.set(x, y, z, with);
            if (filled && y == s.bottom()) close(x, y - 1, z, with);
            carved = true;
        }
        if (!carved) continue;
        const Block cover = stateFrom(c.surface, r, region, x, s.top, z);
        if (cover != kNoBlock) region.set(x, s.top, z, cover);
    }
    return true;
}

// SpeleothemClusterFeature (dripstone clusters): stalactites and stalagmites over a patch of a cave, some with a pool.
bool FeatureSet::Impl::placeSpeleothemCluster(const DripstoneConfig& c, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    const auto emptyOrWater = [&](Block b) { return registry->isAir(b) || static_cast<int>(blockOf(b)) == waterBlock; };
    const auto room = [&](Block b) { return c.inWater ? emptyOrWater(b) : registry->isAir(b); };
    const auto isLava = [&](Block b) { return static_cast<int>(blockOf(b)) == lavaBlock; };
    if (!emptyOrWater(region.get(ox, oy, oz))) return false;
    const int clusterHeight = c.height.sample(r);
    const float wetness = c.wetness.sample(r);
    const float density = c.density.sample(r);
    const int xRadius = c.radius.sample(r);
    const int zRadius = c.radius.sample(r);
    const auto speleothemHeight = [&](int dx, int dz, int maxHeight) {
        if (r.nextFloat() > density) return 0;
        const int distance = std::abs(dx) + std::abs(dz);
        const float mean = static_cast<float>(clampedLerpD(static_cast<double>(distance) / static_cast<double>(c.maxDistanceFromCenter), maxHeight / 2.0, 0.0));
        const float v = mean + static_cast<float>(r.nextGaussian()) * static_cast<float>(c.heightDeviation);
        return static_cast<int>(v < 0.0f ? 0.0f : std::min(v, static_cast<float>(maxHeight)));
    };
    const auto replaceWithBase = [&](int x, int y, int z, int count, int step) {
        for (int i = 0; i < count && in(c.replaceable, region.get(x, y, z)); ++i, y += step) region.set(x, y, z, c.base);
    };
    const auto grow = [&](int x, int y, int z, bool up, int height, bool merged) { growSpeleothem(c, region, x, y, z, up, height, merged); };
    const auto adjacentOk = [&](int x, int y, int z) {
        const Block b = region.get(x, y, z);
        return in(baseStoneOverworld, b) || water(b);
    };
    for (int dx = -xRadius; dx <= xRadius; ++dx) {
        for (int dz = -zRadius; dz <= zRadius; ++dz) {
            const int distance = std::min(xRadius - std::abs(dx), zRadius - std::abs(dz));
            const double chance = static_cast<double>(clampedLerpF(static_cast<float>(distance) / static_cast<float>(c.maxDistanceFromEdge), c.chanceAtMaxDistance, 1.0f));
            const int x = ox + dx, z = oz + dz;
            if (!room(region.get(x, oy, z))) continue;
            const auto notEmpty = [&](Block b) { return !emptyOrWater(b); };
            std::optional<int> ceiling = scanColumn(region, x, oy, z, c.searchRange, 1, room, notEmpty);
            std::optional<int> floor = scanColumn(region, x, oy, z, c.searchRange, -1, room, notEmpty);
            // On one side only, a piece is no longer than the space; on both, the two are fitted together below.
            const int maxHeight = !(c.onFloor && c.onCeiling) && ceiling && floor ? std::min(clusterHeight, *ceiling - *floor - 1) : clusterHeight;
            if (!c.onCeiling) ceiling.reset();
            if (!c.onFloor) floor.reset();
            if (!ceiling && !floor) continue;
            const bool wantPool = r.nextFloat() < wetness;
            if (floor && wantPool) {  // (canPlacePool)
                const int fy = *floor;
                const Block b = region.get(x, fy, z);
                bool can = !(static_cast<int>(blockOf(b)) == waterBlock || blockOf(b) == blockOf(c.base) || blockOf(b) == blockOf(c.pointed)) && !water(region.get(x, fy + 1, z));
                for (const auto& h : kHorizontal) can = can && adjacentOk(x + h[0], fy, z + h[1]);
                if (can && adjacentOk(x, fy - 1, z)) {
                    region.set(x, fy, z, waterSource);
                    floor = fy - 1;
                }
            }
            const bool wantStalactite = r.nextDouble() < chance;
            int stalactite = 0;
            if (ceiling && wantStalactite && !isLava(region.get(x, *ceiling, z))) {
                replaceWithBase(x, *ceiling, z, c.layerThickness.sample(r), 1);
                stalactite = speleothemHeight(dx, dz, floor ? std::min(maxHeight, *ceiling - *floor) : maxHeight);
            }
            const bool wantStalagmite = r.nextDouble() < chance;
            int stalagmite = 0;
            if (floor && wantStalagmite && !isLava(region.get(x, *floor, z))) {
                replaceWithBase(x, *floor, z, c.layerThickness.sample(r), -1);
                if (ceiling) {
                    const int roll = r.nextInt(c.maxHeightDiff * 2 + 1);
                    stalagmite = std::max(0, stalactite + roll - c.maxHeightDiff);
                } else {
                    stalagmite = speleothemHeight(dx, dz, maxHeight);
                }
            }
            int actualStalactite = stalactite, actualStalagmite = stalagmite;
            if (ceiling && floor && *ceiling - stalactite <= *floor + stalagmite) {
                const int lowestBottom = std::max(*ceiling - stalactite, *floor + 1);
                const int highestTop = std::min(*floor + stalagmite, *ceiling - 1);
                const int bottom = r.nextInt(highestTop + 1 - lowestBottom + 1) + lowestBottom;
                actualStalactite = *ceiling - bottom;
                actualStalagmite = bottom - 1 - *floor;
            }
            const auto free = [&](int y, int step, int height) {
                int n = 0;
                while (n < height && room(region.get(x, y + n * step, z))) ++n;
                return n;
            };
            if (ceiling) actualStalactite = free(*ceiling - 1, -1, actualStalactite);
            if (floor) actualStalagmite = free(*floor + 1, 1, actualStalagmite);
            const bool mergeRoll = r.nextBoolean();
            const bool merge = mergeRoll && actualStalactite > 0 && actualStalagmite > 0 && ceiling && floor &&
                               actualStalactite + actualStalagmite == *ceiling - *floor - 1;
            if (ceiling) grow(x, *ceiling - 1, z, false, actualStalactite, merge);
            if (floor) grow(x, *floor + 1, z, true, actualStalagmite, merge);
        }
    }
    return true;
}

// LargeSpeleothemFeature: a stalactite and a stalagmite of dripstone blocks (or packed ice), leaning with the "wind".
bool FeatureSet::Impl::placeLargeSpeleothem(const DripstoneConfig& c, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    const auto emptyOrWater = [&](Block b) { return registry->isAir(b) || static_cast<int>(blockOf(b)) == waterBlock; };
    const auto isLava = [&](Block b) { return static_cast<int>(blockOf(b)) == lavaBlock; };
    const auto emptyWaterOrLava = [&](Block b) { return emptyOrWater(b) || isLava(b); };
    const auto edge = [&](Block b) { return blockOf(b) == blockOf(c.base) || in(c.replaceable, b) || isLava(b); };
    if (!emptyOrWater(region.get(ox, oy, oz))) return false;
    const std::optional<int> ceiling = scanColumn(region, ox, oy, oz, c.searchRange, 1, emptyOrWater, edge);
    const std::optional<int> floor = scanColumn(region, ox, oy, oz, c.searchRange, -1, emptyOrWater, edge);
    if (!ceiling || !floor) return false;
    const int caveHeight = *ceiling - *floor - 1;
    if (caveHeight < 4) return false;
    const int byHeight = static_cast<int>(static_cast<float>(caveHeight) * c.maxRadiusRatio);
    const auto [minR, maxR] = boundsOf(c.columnRadius);
    const int maxRadius = byHeight < minR ? minR : std::min(byHeight, maxR);
    const int radius = r.nextInt(maxRadius - minR + 1) + minR;
    struct Drip {
        int x, y, z;
        bool up;
        int radius;
        double bluntness, scale;
    };
    Drip top{ox, *ceiling - 1, oz, false, radius, 0, 0};
    top.bluntness = c.stalactiteBluntness.sample(r);
    top.scale = c.heightScale.sample(r);
    Drip bottom{ox, *floor + 1, oz, true, radius, 0, 0};
    bottom.bluntness = c.stalagmiteBluntness.sample(r);
    bottom.scale = c.heightScale.sample(r);
    const auto heightAt = [](const Drip& d, float at) {  // DripstoneUtils.getDripstoneHeight
        const double distance = std::max(static_cast<double>(at), d.bluntness);
        const double q = distance / d.radius * 0.384;
        const double part = 0.75 * std::pow(q, 1.3333333333333333) - std::pow(q, 0.6666666666666666) - 0.3333333333333333 * std::log(q);
        return static_cast<int>(std::max(d.scale * part, 0.0) / 0.384 * d.radius);
    };
    const auto suitable = [&](const Drip& d) { return d.radius >= c.minRadiusForWind && d.bluntness >= static_cast<double>(c.minBluntnessForWind); };
    bool windy = false;
    double windX = 0, windZ = 0;
    int maxOffset = 0;
    if (suitable(top) && suitable(bottom)) {
        const float speed = c.windSpeed.sample(r);
        const float direction = r.nextFloat() * 3.14159265358979323846f;
        windy = true;
        windX = static_cast<double>(mthCos(static_cast<double>(direction)) * speed);
        windZ = static_cast<double>(mthSin(static_cast<double>(direction)) * speed);
        maxOffset = 16 - radius;
    }
    const auto windOffset = [&](int x, int y, int z) {
        if (!windy) return std::array<int, 3>{x, y, z};
        const double dy = oy - y;
        const auto clampOff = [&](double v) { return std::clamp(static_cast<int>(std::floor(v)), -maxOffset, maxOffset); };
        return std::array<int, 3>{x + clampOff(windX * dy), y, z + clampOff(windZ * dy)};
    };
    const auto circleEmbedded = [&](const std::array<int, 3>& p, int rad) {
        if (emptyWaterOrLava(region.get(p[0], p[1], p[2]))) return false;
        const float increment = 6.0f / static_cast<float>(rad);
        for (float angle = 0.0f; angle < static_cast<float>(3.141592653589793 * 2.0); angle += increment) {
            const int dx = static_cast<int>(mthCos(static_cast<double>(angle)) * static_cast<float>(rad));
            const int dz = static_cast<int>(mthSin(static_cast<double>(angle)) * static_cast<float>(rad));
            if (emptyWaterOrLava(region.get(p[0] + dx, p[1], p[2] + dz))) return false;
        }
        return true;
    };
    const auto moveBack = [&](Drip& d) {
        while (d.radius > 1) {
            int y = d.y;
            const int tries = std::min(10, heightAt(d, 0.0f));
            for (int i = 0; i < tries; ++i) {
                if (isLava(region.get(d.x, y, d.z))) return false;
                if (circleEmbedded(windOffset(d.x, y, d.z), d.radius)) {
                    d.y = y;
                    return true;
                }
                y += d.up ? -1 : 1;
            }
            d.radius /= 2;
        }
        return false;
    };
    const auto placeBlocks = [&](const Drip& d) {
        for (int dx = -d.radius; dx <= d.radius; ++dx) {
            for (int dz = -d.radius; dz <= d.radius; ++dz) {
                const float current = std::sqrt(static_cast<float>(dx * dx + dz * dz));
                if (current > static_cast<float>(d.radius)) continue;
                int h = heightAt(d, current);
                if (h <= 0) continue;
                if (static_cast<double>(r.nextFloat()) < 0.2) {
                    const float factor = r.nextFloat() * (1.0f - 0.8f) + 0.8f;
                    h = static_cast<int>(static_cast<float>(h) * factor);
                }
                int y = d.y;
                bool outOfStone = false;
                const int maxY = d.up ? height(region, Heightmap::WorldSurfaceWG, d.x + dx, d.z + dz) : std::numeric_limits<int>::max();
                for (int i = 0; i < h && y < maxY; ++i) {
                    const auto p = windOffset(d.x + dx, y, d.z + dz);
                    const Block b = region.get(p[0], p[1], p[2]);
                    if (emptyWaterOrLava(b)) {
                        outOfStone = true;
                        region.set(p[0], p[1], p[2], c.base);
                    } else if (outOfStone && in(baseStoneOverworld, b)) {
                        break;
                    }
                    y += d.up ? 1 : -1;
                }
            }
        }
    };
    const bool placeTop = moveBack(top);
    const bool placeBottom = moveBack(bottom);
    if (placeTop) placeBlocks(top);
    if (placeBottom) placeBlocks(bottom);
    return true;
}

// SculkPatchFeature: SculkSpreader's world generation spreader, its charge cursors run from the origin.
bool FeatureSet::Impl::placeSculkPatch(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int ox, int oy, int oz) const {
    constexpr std::size_t kMaxCursors = 32;
    using Pos = std::array<int, 3>;
    struct Region {
        const Impl& impl;
        DecorationRegion& region;
        Block get(int x, int y, int z) const { return region.get(x, y, z); }
        void set(int x, int y, int z, Block b) { region.set(x, y, z, b); }
        bool fullFace(Block b, int d) const { return impl.fullFace(b, d); }
        bool replaceable(Block b) const { return impl.in(impl.sculkReplaceable, b); }
        bool spreadsInto(Block b) const { return impl.in(impl.sculkReplaceableWorldGen, b); }
        bool inhibits(Block b) const { return impl.in(impl.sculkInhibitors, b); }
        bool fire(Block b) const { return impl.in(impl.fire, b); }
        void spread(const Pos&) {}
    } world{*this, region};
    SculkRules rules{50, 1, 5, 10, true, sculkBlock, sculkVeinBlock, sculkCatalystBlock, movingPistonBlock, waterBlock, sculk, sculkVein, sculkSensor, sculkShrieker, waterSource};
    rules.veins = &sculkVeins;
    const Pos origin{ox, oy, oz};
    const auto at = [&](const Pos& p) { return region.get(p[0], p[1], p[2]); };
    const auto step = [](Pos p, int d) { return Pos{p[0] + kDirs[d][0], p[1] + kDirs[d][1], p[2] + kDirs[d][2]}; };
    using Cursor = SculkCursor;

    {  // canSpreadFrom
        const Block start = at(origin);
        if (const int block = static_cast<int>(blockOf(start)); block != sculkBlock && block != sculkVeinBlock) {
            if (!registry->isAir(start) && !(block == waterBlock && registry->state(start).fluidLevel == 0)) return false;
            bool beside = false;
            for (int d = 0; d < 6 && !beside; ++d) beside = faceFull[stateId(at(step(origin, d)))] == 0x3F;
            if (!beside) return false;
        }
    }
    std::vector<Cursor> cursors;
    for (int round = 0; round < f.spreadRounds + f.growthRounds; ++round) {
        for (int i = 0; i < f.chargeCount; ++i) {
            for (int charge = f.amountPerCharge; charge > 0;) {
                const int current = std::min(charge, 1000);
                if (cursors.size() < kMaxCursors) {
                    Cursor c;
                    c.pos = origin;
                    c.charge = current;
                    cursors.push_back(c);
                }
                charge -= current;
            }
        }
        const bool spreadVeins = round < f.spreadRounds;
        for (int a = 0; a < f.spreadAttempts; ++a) {
            std::vector<Cursor> kept;
            for (Cursor& c : cursors) {
                const int distance = std::max({std::abs(c.pos[0] - origin[0]), std::abs(c.pos[1] - origin[1]), std::abs(c.pos[2] - origin[2])});
                if (distance > 1024) continue;
                updateSculkCursor(c, world, r, *registry, rules, origin, spreadVeins);
                if (c.charge > 0) kept.push_back(std::move(c));
            }
            cursors = std::move(kept);
        }
        cursors.clear();
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Reading the data

namespace {

class Loader {
public:
    Loader(FeatureSet::Impl& impl, const std::filesystem::path& worldgenDir, const BlockRegistry& registry, const BlockTags& tags)
        : impl_(impl), dir_(worldgenDir), registry_(registry), tags_(tags) {}

    const std::vector<bool>* tagSet(std::string tag) {
        if (!tag.empty() && tag[0] == '#') tag.erase(0, 1);
        tag = stripNs(tag);
        auto [it, added] = tagSets_.try_emplace(tag, nullptr);
        if (added) {
            std::vector<bool> set(registry_.blocks().size(), false);
            for (std::size_t i = 0; i < set.size(); ++i) set[i] = tags_.contains(tag, i);
            impl_.sets.push_back(std::move(set));
            it->second = &impl_.sets.back();
        }
        return it->second;
    }
    // A holder set of blocks: "ns:block", "#ns:tag", or a list of blocks.
    const std::vector<bool>* blockSet(const JsonValue* v, bool& ok) {
        if (v != nullptr && v->isString() && !v->text.empty() && v->text[0] == '#') return tagSet(v->text);
        std::vector<bool> set(registry_.blocks().size(), false);
        const auto add = [&](const std::string& name) {
            if (const auto i = registry_.findBlock(stripNs(name))) set[static_cast<std::size_t>(*i)] = true;
            else ok = false;
        };
        if (v != nullptr && v->isString()) add(v->text);
        else if (v != nullptr && v->isArray()) {
            for (const JsonValue& e : v->items) add(e.text);
        } else {
            ok = false;
        }
        // (a pack's features name the same few blocks over and over: Terralith's 1,700 lists were 275 KB)
        const std::vector<bool>*& kept = blockSets_[std::hash<std::vector<bool>>{}(set)];
        if (kept != nullptr && *kept == set) return kept;
        impl_.sets.push_back(std::move(set));
        return kept = &impl_.sets.back();
    }

    Block state(const JsonValue* v, bool& ok) const {
        std::string text;
        if (v != nullptr && v->isString()) {
            text = v->text;
        } else if (v != nullptr && v->isObject()) {
            const JsonValue* id = v->find("id");
            if (id == nullptr) id = v->find("Name");
            const JsonValue* props = v->find("properties");
            if (props == nullptr) props = v->find("Properties");
            if (id != nullptr) text = id->text;
            if (props != nullptr && props->isObject() && !props->members.empty()) {
                text += "[";
                for (std::size_t i = 0; i < props->members.size(); ++i) text += (i ? "," : "") + props->members[i].first + "=" + props->members[i].second.text;
                text += "]";
            }
        }
        const auto b = registry_.parse(text);
        if (!b) ok = false;
        return b.value_or(Block::Air);
    }

    Predicate predicate(const JsonValue* v) {
        Predicate p;
        if (v == nullptr) {
            p.ok = false;
            return p;
        }
        const std::string t = typeOf(v);
        p.offset = offsetOf(v->find("offset"));
        if (t == "true" || t == "unobstructed") {  // (unobstructed: of entities, and a chunk being made holds none)
            p.kind = Predicate::Kind::True;
        } else if (t == "matching_blocks") {
            p.kind = Predicate::Kind::Blocks;
            p.blocks = blockSet(v->find("blocks"), p.ok);
        } else if (t == "matching_block_tag") {
            p.kind = Predicate::Kind::Blocks;
            p.blocks = tagSet(v->find("tag") ? v->find("tag")->text : std::string());
        } else if (t == "matching_fluids") {
            p.kind = Predicate::Kind::Fluids;
            const JsonValue* f = v->find("fluids");
            const auto add = [&](const std::string& name) {
                const std::string n = stripNs(!name.empty() && name[0] == '#' ? name.substr(1) : name);  // (the tags hold the same two fluids)
                if (n == "water" || n == "flowing_water") p.water = true;
                else if (n == "lava" || n == "flowing_lava") p.lava = true;
                else if (n == "empty") p.dry = true;
            };
            if (f != nullptr && f->isString()) add(f->text);
            else if (f != nullptr && f->isArray()) {
                for (const JsonValue& e : f->items) add(e.text);
            }
            if (const JsonValue* wanted = v->find("state")) {  // (a StatePropertiesPredicate; "source" is the only property the data asks for)
                const JsonValue* source = wanted->find("source");
                p.sourceOnly = source != nullptr && source->text == "true";
                p.ok = p.sourceOnly && wanted->members.size() == 1;
            }
        } else if (t == "below_heightmap") {
            p.kind = Predicate::Kind::BelowHeightmap;
            p.ok = v->find("heightmap") != nullptr && heightmapOf(v->find("heightmap")->text, p.heightmap);
        } else if (t == "solid") {
            p.kind = Predicate::Kind::Solid;
        } else if (t == "replaceable") {
            p.kind = Predicate::Kind::Replaceable;
        } else if (t == "would_survive") {
            p.kind = Predicate::Kind::WouldSurvive;
            p.state = state(v->find("state"), p.ok);
        } else if (t == "inside_world_bounds") {
            p.kind = Predicate::Kind::InsideWorld;
        } else if (t == "has_sturdy_face") {
            p.kind = Predicate::Kind::SturdyFace;
            static const std::array<std::string, 6> kNames = {"down", "up", "north", "south", "west", "east"};
            const JsonValue* d = v->find("direction");
            const auto at = std::find(kNames.begin(), kNames.end(), d != nullptr ? d->text : std::string());
            p.ok = at != kNames.end();
            if (p.ok) p.face = static_cast<int>(at - kNames.begin());
        } else if (t == "any_of" || t == "all_of") {
            p.kind = t == "any_of" ? Predicate::Kind::AnyOf : Predicate::Kind::AllOf;
            if (const JsonValue* list = v->find("predicates"); list && list->isArray()) {
                for (const JsonValue& c : list->items) {
                    p.children.push_back(predicate(&c));
                    p.ok = p.ok && p.children.back().ok;
                }
            }
        } else if (t == "not") {
            p.kind = Predicate::Kind::Not;
            p.children.push_back(predicate(v->find("predicate")));
            p.ok = p.children[0].ok;
        } else if (t == "height_range") {
            p.kind = Predicate::Kind::Height;
            const Anchor lo = anchor(v->find("min_inclusive")), hi = anchor(v->find("max_inclusive"));
            p.volume.edit().min[0] = lo.y;
            p.volume.edit().max[0] = hi.y;
            p.ok = lo.ok && hi.ok;
        } else if (t == "volume_match") {
            p.kind = Predicate::Kind::Volume;
            p.volume.edit().min = offsetOf(v->find("min"));
            p.volume.edit().max = offsetOf(v->find("max"));
            p.children.push_back(predicate(v->find("match")));
            p.ok = p.children[0].ok;
        } else {
            p.ok = false;
        }
        return p;
    }

    Rule rule(const JsonValue* v) {
        Rule rule;
        const JsonValue* typeValue = v ? v->find("predicate_type") : nullptr;
        if (typeValue == nullptr) {
            rule.ok = false;
            return rule;
        }
        const std::string type = stripNs(typeValue->text);
        if (type == "always_true") {
            rule.kind = Rule::Kind::True;
        } else if (type == "tag_match") {
            rule.kind = Rule::Kind::Blocks;
            rule.blocks = tagSet(v->find("tag") ? v->find("tag")->text : std::string());
        } else if (type == "block_match" || type == "random_block_match") {
            rule.kind = type == "block_match" ? Rule::Kind::Blocks : Rule::Kind::RandomBlocks;
            rule.blocks = blockSet(v->find("block"), rule.ok);
            rule.probability = floatOf(v->find("probability"), 1.0f);
        } else if (type == "blockstate_match" || type == "random_blockstate_match") {
            rule.kind = type == "blockstate_match" ? Rule::Kind::State : Rule::Kind::RandomState;
            rule.state = state(v->find("block_state"), rule.ok);
            rule.probability = floatOf(v->find("probability"), 1.0f);
        } else if (type == "any_of" || type == "all_of") {
            rule.kind = type == "any_of" ? Rule::Kind::AnyOf : Rule::Kind::AllOf;
            if (const JsonValue* rules = v->find("rules"); rules && rules->isArray()) {
                for (const JsonValue& sub : rules->items) {
                    rule.rules.push_back(this->rule(&sub));
                    rule.ok = rule.ok && rule.rules.back().ok;
                }
            }
        } else if (type == "not") {
            rule.kind = Rule::Kind::Not;
            rule.rules.push_back(this->rule(v->find("rule")));
            rule.ok = rule.rules.back().ok;
        } else if (type == "height_match") {
            rule.kind = Rule::Kind::Height;
            rule.minY = intOf(v->find("min_inclusive"));
            rule.maxY = intOf(v->find("max_inclusive"));
        } else {
            rule.ok = false;
        }
        return rule;
    }

    Provider provider(const JsonValue* v) {
        Provider p;
        const std::string t = typeOf(v);
        if (v == nullptr) {
            p.ok = false;
        } else if (v->isString() && datapacks::exists(datapacks::in(dir_ / "block_state_provider", stripNs(v->text)))) {  // a named provider (a pack's too)
            JsonValue named;
            std::string err;
            if (!worldgen::parseJsonFile(datapacks::in(dir_ / "block_state_provider", stripNs(v->text)), named, err)) {
                p.ok = false;
                return p;
            }
            return provider(&named);
        } else if (t.empty() || t == "simple" || t == "simple_state_provider") {  // a plain state (or the older names' simple provider)
            p.state = state(t.empty() ? v : v->find("state"), p.ok);
        } else if (t == "weighted") {
            p.kind = Provider::Kind::Weighted;
            if (const JsonValue* entries = v->find("entries"); entries && entries->isArray()) {
                for (const JsonValue& e : entries->items) {
                    p.children.push_back(provider(e.find("data")));
                    p.more.edit().weights.push_back(intOf(e.find("weight"), 1));
                    p.more.edit().totalWeight += p.more.edit().weights.back();
                    p.ok = p.ok && p.children.back().ok;
                }
            }
            p.ok = p.ok && p.more.edit().totalWeight > 0;
        } else if (t == "randomized_int") {
            p.kind = Provider::Kind::RandomizedInt;
            p.children.push_back(provider(v->find("source")));
            p.more.edit().property = v->find("property") ? v->find("property")->text : std::string();
            p.more.edit().values = intProvider(v->find("values"));
            p.ok = p.children[0].ok && p.more.edit().values.ok;
        } else if (t == "copy_properties") {
            p.kind = Provider::Kind::CopyProperties;
            p.children.push_back(provider(v->find("source")));
            p.ok = p.children[0].ok;
        } else if (t == "rotated") {
            p.kind = Provider::Kind::Rotated;
            p.children.push_back(provider(v->find("state")));
            if (const JsonValue* d = v->find("direction")) p.more.edit().property = d->text;
            p.ok = p.children[0].ok;
        } else if (t == "random_block") {
            p.kind = Provider::Kind::RandomBlock;
            const JsonValue* blocks = v->find("blocks");
            if (blocks != nullptr && blocks->isString() && !blocks->text.empty() && blocks->text[0] == '#') {
                for (const std::size_t b : tags_.inOrder(blocks->text)) p.more.edit().states.push_back(registry_.defaultState(static_cast<int>(b)));
            } else if (blocks != nullptr && blocks->isArray()) {  // (an empty list: no block, Terralith's "passthrough")
                for (const JsonValue& e : blocks->items) p.more.edit().states.push_back(state(&e, p.ok));
            } else {
                p.more.edit().states.push_back(state(blocks, p.ok));
            }
        } else if (t == "noise" || t == "noise_threshold" || t == "dual_noise") {
            p.kind = t == "noise" ? Provider::Kind::Noise : t == "noise_threshold" ? Provider::Kind::NoiseThreshold : Provider::Kind::DualNoise;
            const std::int64_t seed = static_cast<std::int64_t>(doubleOf(v->find("seed")));  // (small seeds only; the game's are)
            const auto makeNoise = [&](const JsonValue* params) -> std::shared_ptr<const worldgen::NormalNoise> {
                worldgen::NoiseParameters np;
                std::string err;
                if (params == nullptr || !worldgen::parseNoiseParameters(*params, np, err)) return nullptr;
                worldgen::LegacyRandomSource random(seed);
                return std::make_shared<worldgen::NormalNoise>(worldgen::NormalNoise::create(random, np));
            };
            const auto list = [&](const char* key, std::vector<Block>& out) {
                if (const JsonValue* a = v->find(key); a && a->isArray()) {
                    for (const JsonValue& e : a->items) out.push_back(state(&e, p.ok));
                }
                if (out.empty()) p.ok = false;
            };
            p.more.edit().noise = makeNoise(v->find("noise"));
            p.more.edit().scale = floatOf(v->find("scale"), 1.0f);
            if (p.kind == Provider::Kind::NoiseThreshold) {
                p.more.edit().threshold = floatOf(v->find("threshold"));
                p.more.edit().highChance = floatOf(v->find("high_chance"));
                p.state = state(v->find("default_state"), p.ok);
                list("low_states", p.more.edit().low);
                list("high_states", p.more.edit().high);
            } else {
                list("states", p.more.edit().states);
            }
            if (p.kind == Provider::Kind::DualNoise) {
                p.more.edit().slow = makeNoise(v->find("slow_noise"));
                p.more.edit().slowScale = floatOf(v->find("slow_scale"), 1.0f);
                const JsonValue* variety = v->find("variety");
                if (variety != nullptr && variety->isArray() && variety->items.size() == 2) {
                    p.more.edit().varietyLo = intOf(&variety->items[0], 1);
                    p.more.edit().varietyHi = intOf(&variety->items[1], 1);
                } else if (variety != nullptr && variety->isNumber()) {
                    p.more.edit().varietyLo = p.more.edit().varietyHi = intOf(variety, 1);
                } else if (variety != nullptr) {
                    p.more.edit().varietyLo = intOf(variety->find("min_inclusive"), 1);
                    p.more.edit().varietyHi = intOf(variety->find("max_inclusive"), 1);
                }
                if (!p.more.edit().slow) p.ok = false;
            }
            if (!p.more.edit().noise) p.ok = false;
        } else if (t == "rule_based") {
            p.kind = Provider::Kind::RuleBased;
            if (const JsonValue* rules = v->find("rules"); rules && rules->isArray()) {
                for (const JsonValue& r : rules->items) {
                    p.more.edit().conditions.push_back(predicate(r.find("if_true")));
                    p.children.push_back(provider(r.find("then")));
                    p.ok = p.ok && p.more.edit().conditions.back().ok && p.children.back().ok;
                }
            }
            if (v->find("fallback") != nullptr) {
                p.children.push_back(provider(v->find("fallback")));
                p.ok = p.ok && p.children.back().ok;
            } else {
                p.hasFallback = false;
            }
        } else {
            p.ok = false;
        }
        return p;
    }

    // A placed feature by name (placed_feature/<name>.json; failing that, a configured feature with no modifiers), kept once.
    const Placed* placedByName(const std::string& rawName) {
        const std::string name = stripNs(rawName);
        if (const auto it = byName_.find(name); it != byName_.end()) return it->second;
        impl_.placed.emplace_back();
        Placed* p = &impl_.placed.back();
        byName_[name] = p;
        fill(*p, name);
        return p;
    }
    // A configured feature by name (feature/<name>.json), with no placement, for features the game names in code.
    const Placed* configuredOnly(const std::string& name) {
        impl_.placed.emplace_back();
        Placed* p = &impl_.placed.back();
        p->name = name;
        JsonValue root;
        std::string err;
        if (worldgen::parseJsonFile(datapacks::in(dir_ / "feature", name), root, err)) {
            p->feature = feature(root);
            p->runnable = true;
        } else {
            p->feature = std::make_shared<Feature>();
        }
        return p;
    }
    // A placed feature given inline ({"feature": ..., "placement": [...]}) or by name.
    const Placed* placedOf(const JsonValue* v) {
        if (v == nullptr) return nullptr;
        if (v->isString()) return placedByName(v->text);
        impl_.placed.emplace_back();
        Placed* p = &impl_.placed.back();
        p->name = "(inline)";
        if (v->find("placement") != nullptr || v->find("feature") != nullptr) readPlaced(*p, *v);
        else p->feature = feature(*v), p->runnable = true;  // (a configured feature on its own)
        return p;
    }

    void fill(Placed& p, const std::string& name) {
        p.name = name;
        JsonValue root;
        std::string err;
        if (worldgen::parseJsonFile(datapacks::in(dir_ / "placed_feature", name), root, err)) {
            readPlaced(p, root);
        } else if (worldgen::parseJsonFile(datapacks::in(dir_ / "feature", name), root, err)) {
            p.feature = feature(root);
            p.runnable = true;
        } else {
            p.feature = std::make_shared<Feature>();
        }
    }

    // What a feature names, read before the feature itself: feature() takes 18 KB of stack, and a data pack's features name each other deep
    // enough to overflow 1 MB (Terralith did). These two take little, so only one feature() is on the stack per inline nesting.
    void preloadFeature(const JsonValue& v, int depth) {
        if (depth > 64) return;
        for (const auto& [key, value] : v.members) {
            const bool names = key == "feature" || key == "feature_true" || key == "feature_false" || key == "default" || key == "vegetation_feature" ||
                               key == "features" || key == "data" || key == "cap_feature";
            const auto one = [&](const JsonValue& e) {
                if (e.isString()) {
                    if (names && datapacks::exists(datapacks::in(dir_ / "placed_feature", stripNs(e.text)))) (void)placedByName(e.text);
                } else if (e.isObject()) {
                    preloadFeature(e, depth + 1);
                }
            };
            if (value.isArray()) {
                for (const JsonValue& e : value.items) one(e);
            } else {
                one(value);
            }
        }
    }
    void preloadPlaced(const JsonValue& root) {
        const JsonValue* ref = root.find("feature");
        if (ref == nullptr) return;
        if (ref->isString()) (void)configured(stripNs(ref->text));
        else preloadFeature(*ref, 0);
    }

    void readPlaced(Placed& p, const JsonValue& root) {
        if (datapacks::active()) preloadPlaced(root);
        bool ok = true;
        if (const JsonValue* mods = root.find("placement"); mods && mods->isArray()) {
            for (const JsonValue& m : mods->items) {
                Modifier mod;
                ok = modifier(m, mod) && ok;
                p.modifiers.push_back(std::move(mod));
            }
            p.modifiers.shrink_to_fit();  // (~1 KB each, and there are 320 of these)
        }
        const JsonValue* ref = root.find("feature");
        if (ref != nullptr && ref->isString()) {
            const std::string fname = stripNs(ref->text);
            auto& f = features_[fname];
            if (!f) {
                JsonValue body;
                std::string err;
                f = worldgen::parseJsonFile(datapacks::in(dir_ / "feature", fname), body, err) ? feature(body) : std::make_shared<Feature>();
            }
            p.feature = f;
        } else if (ref != nullptr && ref->isObject()) {
            p.feature = feature(*ref);
        } else {
            p.feature = std::make_shared<Feature>();
        }
        p.runnable = ok;
    }

    bool modifier(const JsonValue& m, Modifier& mod) {
        const std::string type = typeOf(&m);
        if (type == "count") {
            mod.type = Modifier::Type::Count;
            mod.count = intProvider(m.find("count"));
            return mod.count.ok;
        }
        if (type == "rarity_filter") {
            mod.type = Modifier::Type::Rarity;
            mod.chance = std::max(1, intOf(m.find("chance"), 1));
            return true;
        }
        if (type == "in_square") {
            mod.type = Modifier::Type::InSquare;
            return true;
        }
        if (type == "height_range") {
            mod.type = Modifier::Type::HeightRange;
            mod.height = heightProvider(m.find("height"));
            return mod.height->ok;
        }
        if (type == "biome") {
            mod.type = Modifier::Type::Biome;
            return true;
        }
        if (type == "heightmap") {
            mod.type = Modifier::Type::HeightmapAt;
            return m.find("heightmap") && heightmapOf(m.find("heightmap")->text, mod.heightmap);
        }
        if (type == "offset") {
            mod.type = Modifier::Type::Offset;
            mod.count = intProvider(m.find("x"));
            mod.y = intProvider(m.find("y"));
            mod.z = intProvider(m.find("z"));
            return mod.count.ok && mod.y->ok && mod.z->ok;
        }
        if (type == "random_offset") {
            mod.type = Modifier::Type::RandomOffset;
            mod.count = intProvider(m.find("xz_spread"));
            mod.y = intProvider(m.find("y_spread"));
            return mod.count.ok && mod.y->ok;
        }
        if (type == "cuboid") {
            mod.type = Modifier::Type::Cuboid;
            mod.count = intProvider(m.find("xz_size"));
            mod.y = intProvider(m.find("y_size"));
            const auto flag = [&](const char* key) {
                const JsonValue* v = m.find(key);
                return v == nullptr || v->boolean ? 1 : 0;
            };
            mod.a = flag("include_edges");
            mod.b = flag("include_interior");
            return mod.count.ok && mod.y->ok;
        }
        if (type == "block_predicate_filter") {
            mod.type = Modifier::Type::Filter;
            mod.predicate = predicate(m.find("predicate"));
            return mod.predicate->ok;
        }
        if (type == "surface_water_depth_filter") {
            mod.type = Modifier::Type::SurfaceWaterDepth;
            mod.a = intOf(m.find("max_water_depth"));
            return true;
        }
        if (type == "surface_relative_threshold_filter") {
            mod.type = Modifier::Type::SurfaceRelative;
            mod.a = intOf(m.find("min_inclusive"), std::numeric_limits<int>::min());
            mod.b = intOf(m.find("max_inclusive"), std::numeric_limits<int>::max());
            return m.find("heightmap") && heightmapOf(m.find("heightmap")->text, mod.heightmap);
        }
        if (type == "environment_scan") {
            mod.type = Modifier::Type::EnvironmentScan;
            const std::string dir = m.find("direction_of_search") ? m.find("direction_of_search")->text : std::string();
            mod.a = dir == "up" ? 1 : -1;
            mod.b = intOf(m.find("max_steps"));
            mod.predicate = predicate(m.find("target_condition"));
            if (m.find("allowed_search_condition") != nullptr) mod.allowed = predicate(m.find("allowed_search_condition"));
            const std::optional<bool> target = atAir(mod.predicate), allowed = atAir(mod.allowed);
            mod.throughAir = target && !*target && allowed && *allowed;
            return (dir == "up" || dir == "down") && mod.predicate->ok && mod.allowed->ok;
        }
        if (type == "noise_threshold_count") {
            mod.type = Modifier::Type::NoiseThreshold;
            mod.noise.edit().level = doubleOf(m.find("noise_level"));
            mod.a = intOf(m.find("below_noise"));
            mod.b = intOf(m.find("above_noise"));
            return true;
        }
        if (type == "random_chance") {
            mod.type = Modifier::Type::RandomChance;
            mod.probability = floatOf(m.find("chance"), 1.0f);
            return true;
        }
        if (type == "randomly_selected") {
            mod.type = Modifier::Type::RandomlySelected;
            bool ok = true;
            if (const JsonValue* list = m.find("placements"); list && list->isArray()) {
                for (const JsonValue& e : list->items) {
                    Modifier option;
                    ok = modifier(e, option) && ok;
                    mod.options.edit().push_back(std::move(option));
                }
            }
            return ok && !mod.options->empty();
        }
        if (type == "count_on_every_layer") {
            mod.type = Modifier::Type::CountOnEveryLayer;
            mod.count = intProvider(m.find("count"));
            return mod.count.ok;
        }
        if (type == "fixed_placement") {
            mod.type = Modifier::Type::Fixed;
            if (const JsonValue* list = m.find("positions"); list && list->isArray()) {
                for (const JsonValue& e : list->items) {
                    if (e.isArray() && e.items.size() == 3) mod.positions.edit().push_back({intOf(&e.items[0]), intOf(&e.items[1]), intOf(&e.items[2])});
                }
            }
            return true;
        }
        if (type == "noise_based_count") {
            mod.type = Modifier::Type::NoiseBased;
            mod.a = intOf(m.find("noise_to_count_ratio"));
            mod.noise.edit().factor = doubleOf(m.find("noise_factor"), 1.0);
            mod.noise.edit().offset = doubleOf(m.find("noise_offset"));
            return true;
        }
        return false;  // (not done yet)
    }

    TreeConfig::Decorator decorator(const JsonValue& d) {
        TreeConfig::Decorator dec;
        const std::string dt = typeOf(&d);
        if (dt == "place_on_ground") {
            dec.kind = TreeConfig::Decorator::Kind::PlaceOnGround;
            dec.tries = intOf(d.find("tries"), 128);
            dec.radius = intOf(d.find("radius"), 2);
            dec.height = intOf(d.find("height"), 1);
            dec.provider = provider(d.find("block_state_provider"));
            if (!dec.provider.ok) dec.kind = TreeConfig::Decorator::Kind::Unsupported;
        } else if (dt == "beehive") {
            dec.kind = TreeConfig::Decorator::Kind::Beehive;
            dec.probability = floatOf(d.find("probability"));
        } else if (dt == "trunk_vine") {
            dec.kind = TreeConfig::Decorator::Kind::TrunkVine;
        } else if (dt == "leave_vine" || dt == "cocoa" || dt == "shelf_mushroom") {
            dec.kind = dt == "leave_vine" ? TreeConfig::Decorator::Kind::LeaveVine : dt == "cocoa" ? TreeConfig::Decorator::Kind::Cocoa : TreeConfig::Decorator::Kind::ShelfMushroom;
            dec.probability = floatOf(d.find("probability"));
        } else if (dt == "attached_to_leaves") {
            dec.probability = floatOf(d.find("probability"));
            dec.exclusionXZ = intOf(d.find("exclusion_radius_xz"));
            dec.exclusionY = intOf(d.find("exclusion_radius_y"));
            dec.requiredEmpty = intOf(d.find("required_empty_blocks"));
            dec.provider = provider(d.find("block_provider"));
            if (const JsonValue* dirs = d.find("directions"); dirs && dirs->isArray()) {
                for (const JsonValue& e : dirs->items) {
                    const std::string n = stripNs(e.text);
                    if (n == "up") dec.directions.push_back({0, 1, 0});
                    else if (n == "down") dec.directions.push_back({0, -1, 0});
                    else if (n == "north") dec.directions.push_back({0, 0, -1});
                    else if (n == "south") dec.directions.push_back({0, 0, 1});
                    else if (n == "west") dec.directions.push_back({-1, 0, 0});
                    else if (n == "east") dec.directions.push_back({1, 0, 0});
                }
            }
            if (dec.provider.ok && !dec.directions.empty()) dec.kind = TreeConfig::Decorator::Kind::AttachedToLeaves;
        } else if (dt == "creaking_heart") {
            dec.probability = floatOf(d.find("probability"));
            dec.kind = TreeConfig::Decorator::Kind::CreakingHeart;
        } else if (dt == "pale_moss") {
            dec.probability = floatOf(d.find("leaves_probability"));
            dec.trunkChance = floatOf(d.find("trunk_probability"));
            dec.groundChance = floatOf(d.find("ground_probability"));
            dec.patch = configuredOnly("pale_moss_patch");  // (the game's VegetationFeatures.PALE_MOSS_PATCH)
            dec.kind = TreeConfig::Decorator::Kind::PaleMoss;
        } else if (dt == "alter_ground") {
            dec.provider = provider(d.find("provider"));
            if (dec.provider.ok) dec.kind = TreeConfig::Decorator::Kind::AlterGround;
        } else if (dt == "attached_to_logs") {
            dec.kind = TreeConfig::Decorator::Kind::AttachedToLogs;
            dec.probability = floatOf(d.find("probability"));
            dec.provider = provider(d.find("block_provider"));
            if (const JsonValue* dirs = d.find("directions"); dirs && dirs->isArray()) {
                for (const JsonValue& e : dirs->items) {
                    const std::string n = stripNs(e.text);
                    if (n == "up") dec.directions.push_back({0, 1, 0});
                    else if (n == "down") dec.directions.push_back({0, -1, 0});
                    else if (n == "north") dec.directions.push_back({0, 0, -1});
                    else if (n == "south") dec.directions.push_back({0, 0, 1});
                    else if (n == "west") dec.directions.push_back({-1, 0, 0});
                    else if (n == "east") dec.directions.push_back({1, 0, 0});
                }
            }
            if (!dec.provider.ok || dec.directions.empty()) dec.kind = TreeConfig::Decorator::Kind::Unsupported;
        }
        return dec;
    }

    std::shared_ptr<const Feature> feature(const JsonValue& v) {
        auto f = std::make_shared<Feature>();
        f->typeName = typeOf(&v);
        const std::string& t = f->typeName;
        bool ok = true;
        if (t == "no_op") {
            f->type = Feature::Type::NoOp;
        } else if (t == "ore") {
            f->size = intOf(v.find("size"));
            f->discardOnAir = floatOf(v.find("discard_chance_on_air_exposure"));
            if (const JsonValue* targets = v.find("targets"); targets && targets->isArray()) {
                for (const JsonValue& tv : targets->items) {
                    Feature::Target target{rule(tv.find("target")), state(tv.find("state"), ok)};
                    ok = ok && target.rule.ok;
                    f->targets.push_back(std::move(target));
                }
            }
            if (ok && f->size > 0) f->type = Feature::Type::Ore;
        } else if (t == "replace_single_block") {
            if (const JsonValue* targets = v.find("targets"); targets && targets->isArray()) {
                for (const JsonValue& tv : targets->items) {
                    f->targets.push_back({rule(tv.find("target")), state(tv.find("state"), ok)});
                    ok = ok && f->targets.back().rule.ok;
                }
            }
            if (ok) f->type = Feature::Type::ReplaceSingleBlock;
        } else if (t == "fill_layer") {
            f->size = intOf(v.find("height"));
            f->state = state(v.find("state"), ok);
            if (ok) f->type = Feature::Type::FillLayer;
        } else if (t == "void_start_platform") {
            f->state = registry_.parse("minecraft:stone").value_or(Block::Air);
            f->type = Feature::Type::VoidStartPlatform;
        } else if (t == "simple_block") {
            f->providers.push_back(provider(v.find("to_place")));
            if (f->providers[0].ok) f->type = Feature::Type::SimpleBlock;
        } else if (t == "block_column") {
            if (const JsonValue* layers = v.find("layers"); layers && layers->isArray()) {
                for (const JsonValue& l : layers->items) {
                    f->heights.push_back(intProvider(l.find("height")));
                    f->providers.push_back(provider(l.find("provider")));
                    ok = ok && f->heights.back().ok && f->providers.back().ok;
                }
            }
            const std::string dir = v.find("direction") ? v.find("direction")->text : std::string("up");
            f->direction = dir == "down" ? -1 : 1;
            f->predicate = predicate(v.find("allowed_placement"));
            f->prioritizeTip = v.find("prioritize_tip") != nullptr && v.find("prioritize_tip")->boolean;
            if (ok && f->predicate->ok && (dir == "up" || dir == "down")) f->type = Feature::Type::BlockColumn;
        } else if (t == "disk") {
            f->providers.push_back(provider(v.find("state_provider")));
            f->predicate = predicate(v.find("target"));
            f->heights.push_back(intProvider(v.find("radius")));
            f->halfHeight = intOf(v.find("half_height"));
            if (f->providers[0].ok && f->predicate->ok && f->heights[0].ok) f->type = Feature::Type::Disk;
        } else if (t == "random_selector") {
            if (const JsonValue* list = v.find("features"); list && list->isArray()) {
                for (const JsonValue& e : list->items) {
                    f->choices.push_back(placedOf(e.find("feature")));
                    f->chances.push_back(floatOf(e.find("chance")));
                    ok = ok && f->choices.back() != nullptr;
                }
            }
            f->fallback = placedOf(v.find("default"));
            if (ok) f->type = Feature::Type::RandomSelector;
        } else if (t == "simple_random_selector") {
            if (const JsonValue* list = v.find("features"); list && list->isArray()) {
                for (const JsonValue& e : list->items) f->choices.push_back(placedOf(&e));
            } else {
                f->choices.push_back(placedOf(v.find("features")));
            }
            if (!f->choices.empty() && f->choices[0] != nullptr) f->type = Feature::Type::SimpleRandomSelector;
        } else if (t == "random_boolean_selector") {
            f->choices.push_back(placedOf(v.find("feature_true")));
            f->choices.push_back(placedOf(v.find("feature_false")));
            if (f->choices[0] && f->choices[1]) f->type = Feature::Type::RandomBooleanSelector;
        } else if (t == "tree") {
            auto tree = std::make_shared<TreeConfig>();
            tree->trunk = provider(v.find("trunk_provider"));
            tree->foliage = provider(v.find("foliage_provider"));
            if (v.find("below_trunk_provider") != nullptr) {
                tree->below = provider(v.find("below_trunk_provider"));
                tree->hasBelow = tree->below.ok;
            }
            tree->ignoreVines = v.find("ignore_vines") != nullptr && v.find("ignore_vines")->boolean;
            if (const JsonValue* trunk = v.find("trunk_placer")) {
                const std::string tt = typeOf(trunk);
                tree->baseHeight = intOf(trunk->find("base_height"));
                tree->randA = intOf(trunk->find("height_rand_a"));
                tree->randB = intOf(trunk->find("height_rand_b"));
                if (tt == "straight_trunk_placer") tree->trunkType = TreeConfig::Trunk::Straight;
                else if (tt == "fancy_trunk_placer") tree->trunkType = TreeConfig::Trunk::Fancy;
                else if (tt == "dark_oak_trunk_placer") tree->trunkType = TreeConfig::Trunk::DarkOak;
                else if (tt == "giant_trunk_placer") tree->trunkType = TreeConfig::Trunk::Giant;
                else if (tt == "mega_jungle_trunk_placer") tree->trunkType = TreeConfig::Trunk::MegaJungle;
                else if (tt == "forking_trunk_placer") tree->trunkType = TreeConfig::Trunk::Forking;
                else if (tt == "bending_trunk_placer") {
                    tree->bendLength = intProvider(trunk->find("bend_length"));
                    tree->minHeightForLeaves = intOf(trunk->find("min_height_for_leaves"), 1);
                    if (tree->bendLength.ok) tree->trunkType = TreeConfig::Trunk::Bending;
                } else if (tt == "cherry_trunk_placer") {
                    tree->branchCount = intProvider(trunk->find("branch_count"));
                    tree->branchLength = intProvider(trunk->find("branch_horizontal_length"));
                    tree->branchEnd = intProvider(trunk->find("branch_end_offset_from_top"));
                    if (const JsonValue* start = trunk->find("branch_start_offset_from_top")) {
                        tree->branchStartMin = intOf(start->find("min_inclusive"));
                        tree->branchStartMax = intOf(start->find("max_inclusive"));
                    }
                    if (tree->branchCount.ok && tree->branchLength.ok && tree->branchEnd.ok) tree->trunkType = TreeConfig::Trunk::Cherry;
                } else if (tt == "upwards_branching_trunk_placer") {
                    tree->extraBranchSteps = intProvider(trunk->find("extra_branch_steps"));
                    tree->extraBranchLength = intProvider(trunk->find("extra_branch_length"));
                    tree->branchProbability = floatOf(trunk->find("place_branch_per_log_probability"));
                    bool growOk = true;
                    tree->growThrough = blockSet(trunk->find("can_grow_through"), growOk);
                    if (growOk && tree->extraBranchSteps.ok && tree->extraBranchLength.ok) tree->trunkType = TreeConfig::Trunk::UpwardsBranching;
                } else if (tt == "poplar_trunk_placer") {
                    tree->aboveBranches = intProvider(trunk->find("trunk_height_above_branches"));
                    tree->branchAmount = intProvider(trunk->find("branch_amount"));
                    if (tree->aboveBranches.ok && tree->branchAmount.ok) tree->trunkType = TreeConfig::Trunk::Poplar;
                }
            }
            if (const JsonValue* fol = v.find("foliage_placer")) {
                const std::string ft = typeOf(fol);
                tree->radius = intProvider(fol->find("radius"));
                tree->offset = intProvider(fol->find("offset"));
                tree->foliageHeight = intOf(fol->find("height"));
                const auto rolled = [&](const char* key) {
                    tree->heightRoll = intProvider(fol->find(key));
                    return tree->heightRoll.ok;
                };
                if (ft == "blob_foliage_placer") tree->foliageType = TreeConfig::Foliage::Blob;
                else if (ft == "fancy_foliage_placer") tree->foliageType = TreeConfig::Foliage::Fancy;
                else if (ft == "dark_oak_foliage_placer") tree->foliageType = TreeConfig::Foliage::DarkOak;
                else if (ft == "bush_foliage_placer") tree->foliageType = TreeConfig::Foliage::Bush;
                else if (ft == "acacia_foliage_placer") tree->foliageType = TreeConfig::Foliage::Acacia;
                else if (ft == "jungle_foliage_placer") tree->foliageType = TreeConfig::Foliage::Jungle;
                else if (ft == "spruce_foliage_placer" && rolled("trunk_height")) tree->foliageType = TreeConfig::Foliage::Spruce;
                else if (ft == "pine_foliage_placer" && rolled("height")) tree->foliageType = TreeConfig::Foliage::Pine;
                else if (ft == "mega_pine_foliage_placer" && rolled("crown_height")) tree->foliageType = TreeConfig::Foliage::MegaPine;
                else if (ft == "random_spread_foliage_placer" && rolled("foliage_height")) {
                    tree->attempts = intOf(fol->find("leaf_placement_attempts"));
                    tree->foliageType = TreeConfig::Foliage::RandomSpread;
                } else if (ft == "cherry_foliage_placer" && rolled("height")) {
                    tree->wideHole = floatOf(fol->find("wide_bottom_layer_hole_chance"));
                    tree->cornerHole = floatOf(fol->find("corner_hole_chance"));
                    tree->hanging = floatOf(fol->find("hanging_leaves_chance"));
                    tree->hangingExtension = floatOf(fol->find("hanging_leaves_extension_chance"));
                    tree->foliageType = TreeConfig::Foliage::Cherry;
                } else if (ft == "poplar_foliage_placer" && rolled("height")) {
                    tree->sideHole = floatOf(fol->find("side_hole_chance"));
                    tree->foliageType = TreeConfig::Foliage::Poplar;
                }
                if (!tree->radius.ok || !tree->offset.ok) tree->foliageType = TreeConfig::Foliage::Unsupported;
            }
            bool rootsOk = true;
            if (const JsonValue* roots = v.find("root_placer")) {
                rootsOk = typeOf(roots) == "mangrove_root_placer";
                tree->hasRoots = true;
                tree->trunkOffsetY = intProvider(roots->find("trunk_offset_y"));
                tree->rootProvider = provider(roots->find("root_provider"));
                rootsOk = rootsOk && tree->trunkOffsetY.ok && tree->rootProvider.ok;
                if (const JsonValue* above = roots->find("above_root_placement")) {
                    tree->aboveRootProvider = provider(above->find("above_root_provider"));
                    tree->aboveRootChance = floatOf(above->find("above_root_placement_chance"));
                    tree->hasAboveRoot = tree->aboveRootProvider.ok;
                }
                if (const JsonValue* m = roots->find("mangrove_root_placement")) {
                    tree->rootsGrowThrough = blockSet(m->find("can_grow_through"), rootsOk);
                    tree->muddyIn = blockSet(m->find("muddy_roots_in"), rootsOk);
                    tree->muddyProvider = provider(m->find("muddy_roots_provider"));
                    tree->maxRootWidth = intOf(m->find("max_root_width"), 8);
                    tree->maxRootLength = intOf(m->find("max_root_length"), 15);
                    tree->rootSkew = floatOf(m->find("random_skew_chance"));
                    rootsOk = rootsOk && tree->muddyProvider.ok;
                } else {
                    rootsOk = false;
                }
            }
            if (const JsonValue* size = v.find("minimum_size")) {
                tree->threeLayers = typeOf(size) == "three_layers_feature_size";
                tree->limit = intOf(size->find("limit"), 1);
                tree->upperLimit = intOf(size->find("upper_limit"), 1);
                tree->lowerSize = intOf(size->find("lower_size"), 0);
                tree->middleSize = intOf(size->find("middle_size"), 1);
                tree->upperSize = intOf(size->find("upper_size"), 1);
                tree->minClipped = intOf(size->find("min_clipped_height"), -1);
            }
            if (const JsonValue* decs = v.find("decorators"); decs && decs->isArray()) {
                for (const JsonValue& d : decs->items) tree->decorators.push_back(decorator(d));
            }
            if (rootsOk && tree->trunk.ok && tree->foliage.ok && tree->trunkType != TreeConfig::Trunk::Unsupported && tree->foliageType != TreeConfig::Foliage::Unsupported) {
                f->tree = tree;
                f->type = Feature::Type::Tree;
            }
        } else if (t == "vegetation_patch" || t == "waterlogged_vegetation_patch") {
            f->waterlogged = t == "waterlogged_vegetation_patch";
            bool setOk = true;
            f->replaceableSet = blockSet(v.find("replaceable"), setOk);
            f->providers.push_back(provider(v.find("ground_state")));
            f->heights.push_back(intProvider(v.find("xz_radius")));
            f->heights.push_back(intProvider(v.find("depth")));
            f->verticalRange = intOf(v.find("vertical_range"));
            f->vegetationChance = floatOf(v.find("vegetation_chance"));
            f->extraEdge = floatOf(v.find("extra_edge_column_chance"));
            f->extraBottom = floatOf(v.find("extra_bottom_block_chance"));
            const JsonValue* surface = v.find("surface");
            f->surface = surface != nullptr && surface->text == "ceiling" ? 1 : -1;
            if (const Placed* veg = placedOf(v.find("vegetation_feature"))) f->choices.push_back(veg);
            if (setOk && f->providers[0].ok && f->heights[0].ok && f->heights[1].ok && !f->choices.empty()) f->type = Feature::Type::VegetationPatch;
        } else if (t == "huge_red_mushroom" || t == "huge_brown_mushroom") {
            f->red = t == "huge_red_mushroom";
            f->providers.push_back(provider(v.find("cap_provider")));
            f->providers.push_back(provider(v.find("stem_provider")));
            f->predicate = predicate(v.find("can_place_on"));
            f->size = intOf(v.find("foliage_radius"), 2);
            if (f->providers[0].ok && f->providers[1].ok && f->predicate->ok) f->type = Feature::Type::HugeMushroom;
        } else if (t == "bamboo") {
            f->discardOnAir = floatOf(v.find("probability"));
            f->type = Feature::Type::Bamboo;
        } else if (t == "spring_feature") {
            // (a fluid state: its block's default state; a source is level 0 whether it is "falling" or not)
            const JsonValue* s = v.find("state");
            const JsonValue* id = s != nullptr ? s->find("id") : nullptr;
            if (id == nullptr && s != nullptr) id = s->find("Name");
            const auto fluid = id != nullptr ? registry_.parse(stripNs(id->text)) : std::nullopt;
            f->replaceableSet = blockSet(v.find("valid_blocks"), ok);
            f->requiresBelow = v.find("requires_block_below") == nullptr || v.find("requires_block_below")->boolean;
            f->rocks = intOf(v.find("rock_count"), 4);
            f->holes = intOf(v.find("hole_count"), 1);
            if (fluid && ok) {
                f->state = *fluid;
                f->type = Feature::Type::Spring;
            }
        } else if (t == "freeze_top_layer") {
            f->type = Feature::Type::FreezeTopLayer;
        } else if (t == "blue_ice") {
            f->type = Feature::Type::BlueIce;
        } else if (t == "vines") {
            f->type = Feature::Type::Vines;
        } else if (t == "block_blob" || t == "spike") {
            f->state = state(v.find("state"), ok);
            f->predicate = predicate(v.find("can_place_on"));
            if (t == "spike") f->predicate2 = predicate(v.find("can_replace"));
            if (ok && f->predicate->ok && f->predicate2->ok) f->type = t == "spike" ? Feature::Type::Spike : Feature::Type::BlockBlob;
        } else if (t == "underwater_magma") {
            f->searchRange = intOf(v.find("floor_search_range"));
            f->radius = intOf(v.find("placement_radius_around_floor"));
            f->probability = floatOf(v.find("placement_probability_per_valid_position"));
            f->type = Feature::Type::UnderwaterMagma;
        } else if (t == "lake") {
            f->providers.push_back(provider(v.find("fluid")));
            f->providers.push_back(provider(v.find("barrier")));
            f->predicate = predicate(v.find("can_place_feature"));
            f->predicate2 = predicate(v.find("can_replace_with_air_or_fluid"));
            f->predicate3 = predicate(v.find("can_replace_with_barrier"));
            if (f->providers[0].ok && f->providers[1].ok && f->predicate->ok && f->predicate2->ok && f->predicate3->ok) f->type = Feature::Type::Lake;
        } else if (t == "crevasse") {
            auto c = std::make_shared<CrevasseConfig>();
            c->maxWidth = intOf(v.find("max_width"));
            c->maxLength = intOf(v.find("max_length"));
            c->minFootprint = intOf(v.find("min_footprint"));
            c->cursorSearch = intOf(v.find("cursor_surface_search_range"));
            c->columnSearch = intOf(v.find("column_surface_search_range"));
            c->twistiness = floatOf(v.find("twistiness"));
            c->tapering = floatOf(v.find("tapering"));
            c->turnFactor = floatOf(v.find("turn_factor"));
            c->carveDepth = intProvider(v.find("carve_depth"));
            c->fillDepth = intProvider(v.find("fill_depth"));
            c->surface = provider(v.find("surface_block"));
            c->fill = provider(v.find("fill_block"));
            c->carvable = predicate(v.find("carvable_blocks"));
            c->barrier = predicate(v.find("acceptable_barrier"));
            if (c->carveDepth.ok && c->fillDepth.ok && c->surface.ok && c->fill.ok && c->carvable.ok && c->barrier.ok) {
                f->crevasse = c;
                f->type = Feature::Type::Crevasse;
            }
        } else if (t == "monster_room") {
            f->type = Feature::Type::MonsterRoom;
        } else if (t == "speleothem_cluster" || t == "large_speleothem") {
            auto c = std::make_shared<DripstoneConfig>();
            c->replaceable = blockSet(v.find("replaceable_blocks"), ok);
            if (t == "speleothem_cluster") {
                if (const auto* o = v.find("placement_options")) {  // (the Ice Caves' icicles)
                    const auto is = [&](const char* key, std::string_view value) { return o->find(key) != nullptr && o->find(key)->text == value; };
                    c->onFloor = !is("placement_mode", "ceiling_only");
                    c->onCeiling = !is("placement_mode", "floor_only");
                    c->attached = is("base_block_transformer", "set_attached");
                    const JsonValue* water = o->find("allow_water_placement");
                    c->inWater = water == nullptr || water->boolean;
                }
                c->base = state(v.find("base_block"), ok);
                c->pointed = state(v.find("pointed_block"), ok);
                c->searchRange = intOf(v.find("floor_to_ceiling_search_range"));
                c->height = intProvider(v.find("height"));
                c->radius = intProvider(v.find("radius"));
                c->layerThickness = intProvider(v.find("speleothem_block_layer_thickness"));
                c->maxHeightDiff = intOf(v.find("max_stalagmite_stalactite_height_diff"));
                c->heightDeviation = intOf(v.find("height_deviation"), 1);
                c->maxDistanceFromEdge = intOf(v.find("max_distance_from_edge_affecting_chance_of_speleothem"), 1);
                c->maxDistanceFromCenter = intOf(v.find("max_distance_from_center_affecting_height_bias"), 1);
                c->density = floatProvider(v.find("density"));
                c->wetness = floatProvider(v.find("wetness"));
                c->chanceAtMaxDistance = floatOf(v.find("chance_of_speleothem_at_max_distance_from_center"));
                ok = ok && c->height.ok && c->radius.ok && c->layerThickness.ok && c->density.ok && c->wetness.ok;
            } else {
                c->base = state(v.find("base_block"), ok);
                c->searchRange = intOf(v.find("floor_to_ceiling_search_range"), 30);
                c->columnRadius = intProvider(v.find("column_radius"));
                c->heightScale = floatProvider(v.find("height_scale"));
                c->maxRadiusRatio = floatOf(v.find("max_column_radius_to_cave_height_ratio"));
                c->stalactiteBluntness = floatProvider(v.find("stalactite_bluntness"));
                c->stalagmiteBluntness = floatProvider(v.find("stalagmite_bluntness"));
                c->windSpeed = floatProvider(v.find("wind_speed"));
                c->minRadiusForWind = intOf(v.find("min_radius_for_wind"));
                c->minBluntnessForWind = floatOf(v.find("min_bluntness_for_wind"));
                ok = ok && c->columnRadius.ok && c->heightScale.ok && c->stalactiteBluntness.ok && c->stalagmiteBluntness.ok && c->windSpeed.ok;
            }
            if (ok) {
                f->dripstone = c;
                f->type = t == "large_speleothem" ? Feature::Type::LargeSpeleothem : Feature::Type::SpeleothemCluster;
            }
        } else if (t == "speleothem") {
            auto c = std::make_shared<DripstoneConfig>();
            c->replaceable = blockSet(v.find("replaceable_blocks"), ok);
            c->base = state(v.find("base_block"), ok);
            c->pointed = state(v.find("pointed_block"), ok);
            c->tallerChance = floatOf(v.find("chance_of_taller_generation"), 0.2f);
            c->spreadChance = floatOf(v.find("chance_of_directional_spread"), 0.7f);
            c->spread2Chance = floatOf(v.find("chance_of_spread_radius2"), 0.5f);
            c->spread3Chance = floatOf(v.find("chance_of_spread_radius3"), 0.5f);
            if (ok) {
                f->dripstone = c;
                f->type = Feature::Type::Speleothem;
            }
        } else if (t == "coral_tree" || t == "coral_claw") {
            const Placed* one = placedOf(v.find("feature"));
            f->choices.push_back(one);
            if (one != nullptr && one->runnable && one->feature->type != Feature::Type::Unsupported) f->type = t == "coral_tree" ? Feature::Type::CoralTree : Feature::Type::CoralClaw;
        } else if (t == "geode") {
            auto g = std::make_shared<GeodeConfig>();
            const JsonValue* b = v.find("blocks");
            const JsonValue* crack = v.find("crack");
            const JsonValue* layers = v.find("layers");
            if (b != nullptr) {
                g->filling = provider(b->find("filling_provider"));
                g->inner = provider(b->find("inner_layer_provider"));
                g->alternateInner = provider(b->find("alternate_inner_layer_provider"));
                g->middle = provider(b->find("middle_layer_provider"));
                g->outer = provider(b->find("outer_layer_provider"));
                g->cannotReplace = blockSet(b->find("cannot_replace"), ok);
                g->invalid = blockSet(b->find("invalid_blocks"), ok);
                if (const JsonValue* list = b->find("inner_placements"); list && list->isArray()) {
                    for (const JsonValue& e : list->items) g->innerPlacements.push_back(state(&e, ok));
                }
            }
            const char* const kLayers[4] = {"filling", "inner_layer", "middle_layer", "outer_layer"};
            for (int i = 0; i < 4; ++i) g->layers[i] = doubleOf(layers ? layers->find(kLayers[i]) : nullptr, g->layers[i]);
            g->crackChance = doubleOf(crack ? crack->find("generate_crack_chance") : nullptr, 1.0);
            g->baseCrackSize = doubleOf(crack ? crack->find("base_crack_size") : nullptr, 2.0);
            g->crackPointOffset = intOf(crack ? crack->find("crack_point_offset") : nullptr, 2);
            g->potentialChance = doubleOf(v.find("use_potential_placements_chance"), 0.35);
            g->alternateChance = doubleOf(v.find("use_alternate_layer0_chance"), 0.0);
            g->requireAlternate = v.find("placements_require_layer0_alternate") == nullptr || v.find("placements_require_layer0_alternate")->boolean;
            const auto uniform = [&](const char* key, int lo, int hi) {
                if (v.find(key) != nullptr) return intProvider(v.find(key));
                IntProvider p;
                p.kind = IntProvider::Kind::Uniform;
                p.a = lo;
                p.b = hi;
                return p;
            };
            g->outerWallDistance = uniform("outer_wall_distance", 4, 5);
            g->distributionPoints = uniform("distribution_points", 3, 4);
            g->pointOffset = uniform("point_offset", 1, 2);
            g->outerWallMax = g->outerWallDistance.kind == IntProvider::Kind::Constant ? g->outerWallDistance.a : g->outerWallDistance.b;  // (getMaxValue)
            g->minGenOffset = intOf(v.find("min_gen_offset"), -16);
            g->maxGenOffset = intOf(v.find("max_gen_offset"), 16);
            g->noiseMultiplier = doubleOf(v.find("noise_multiplier"), 0.05);
            g->invalidThreshold = intOf(v.find("invalid_blocks_threshold"));
            if (ok && g->filling.ok && g->inner.ok && g->alternateInner.ok && g->middle.ok && g->outer.ok && !g->innerPlacements.empty() && g->outerWallDistance.ok &&
                g->distributionPoints.ok && g->pointOffset.ok) {
                f->geode = g;
                f->type = Feature::Type::Geode;
            }
        } else if (t == "multiface_growth") {
            const std::string block = v.find("block") ? stripNs(v.find("block")->text) : std::string();
            f->sculk = block == "sculk_vein";
            f->state = state(v.find("block"), ok);
            f->replaceableSet = blockSet(v.find("can_be_placed_on"), ok);
            f->searchRange = intOf(v.find("search_range"), 10);
            f->probability = floatOf(v.find("chance_of_spreading"), 0.5f);
            const auto flag = [&](const char* key) { return v.find(key) != nullptr && v.find(key)->boolean; };
            if (flag("can_place_on_ceiling")) f->directions.push_back(1);
            if (flag("can_place_on_floor")) f->directions.push_back(0);
            if (flag("can_place_on_wall")) f->directions.insert(f->directions.end(), {2, 5, 3, 4});  // (north, east, south, west)
            if (ok && (block == "glow_lichen" || block == "sculk_vein")) f->type = Feature::Type::MultifaceGrowth;
        } else if (t == "iceberg") {
            f->state = state(v.find("state"), ok);
            if (ok) f->type = Feature::Type::Iceberg;
        } else if (t == "fallen_tree") {
            auto tree = std::make_shared<TreeConfig>();
            tree->trunk = provider(v.find("trunk_provider"));
            tree->radius = intProvider(v.find("log_length"));
            if (const JsonValue* decs = v.find("stump_decorators"); decs && decs->isArray()) {
                for (const JsonValue& d : decs->items) tree->decorators.push_back(decorator(d));
            }
            f->stumpDecorators = static_cast<int>(tree->decorators.size());
            if (const JsonValue* decs = v.find("log_decorators"); decs && decs->isArray()) {
                for (const JsonValue& d : decs->items) tree->decorators.push_back(decorator(d));
            }
            if (tree->trunk.ok && tree->radius.ok) {
                f->tree = tree;
                f->type = Feature::Type::FallenTree;
            }
        } else if ((t == "fossil" || t == "template") && impl_.structures != nullptr) {
            f->prepared = impl_.structures->prepareFeature(v);
            if (f->prepared) f->type = Feature::Type::StructureTemplate;
        } else if (t == "block_pile") {
            f->providers.push_back(provider(v.find("state_provider")));
            if (f->providers[0].ok) f->type = Feature::Type::BlockPile;
        } else if (t == "sculk_patch") {
            f->chargeCount = intOf(v.find("charge_count"));
            f->amountPerCharge = intOf(v.find("amount_per_charge"));
            f->spreadAttempts = intOf(v.find("spread_attempts"));
            f->growthRounds = intOf(v.find("growth_rounds"));
            f->spreadRounds = intOf(v.find("spread_rounds"));
            f->type = Feature::Type::SculkPatch;
        } else if (t == "root_system") {
            auto c = std::make_shared<RootConfig>();
            c->tree = placedOf(v.find("feature"));
            c->allowedTreePosition = predicate(v.find("allowed_tree_position"));
            c->rootReplaceable = blockSet(v.find("root_replaceable"), ok);
            c->rootProvider = provider(v.find("root_state_provider"));
            c->hangingProvider = provider(v.find("hanging_root_state_provider"));
            c->requiredVerticalSpace = intOf(v.find("required_vertical_space_for_tree"));
            c->allowedWater = intOf(v.find("allowed_vertical_water_for_tree"));
            c->rootColumnMaxHeight = intOf(v.find("root_column_max_height"));
            c->rootRadius = intOf(v.find("root_radius"), 1);
            c->rootAttempts = intOf(v.find("root_placement_attempts"));
            c->hangingRadius = intOf(v.find("hanging_root_radius"), 1);
            c->hangingSpan = intOf(v.find("hanging_roots_vertical_span"), 1);
            c->hangingAttempts = intOf(v.find("hanging_root_placement_attempts"));
            c->levelTestDistance = intOf(v.find("level_test_distance"));
            c->maxLevelDeviation = intOf(v.find("max_level_deviation"));
            if (ok && c->tree != nullptr && c->tree->runnable && c->tree->feature->type != Feature::Type::Unsupported && c->allowedTreePosition.ok && c->rootProvider.ok &&
                c->hangingProvider.ok) {
                f->roots = c;
                f->type = Feature::Type::RootSystem;
            }
        } else if (t == "sequence" || t == "overlay") {
            const JsonValue* list = v.find("features");
            const auto add = [&](const JsonValue& e) {
                f->choices.push_back(placedOf(&e));
                ok = ok && f->choices.back() != nullptr && f->choices.back()->runnable && f->choices.back()->feature->type != Feature::Type::Unsupported;
            };
            if (list != nullptr && list->isArray()) {
                for (const JsonValue& e : list->items) add(e);
            } else if (list != nullptr) {
                add(*list);  // (one alone, not in a list)
            }
            if (ok && !f->choices.empty()) f->type = t == "sequence" ? Feature::Type::Sequence : Feature::Type::Overlay;
        } else if (t == "huge_fungus") {
            f->state = state(v.find("stem_state"), ok);
            f->state2 = state(v.find("hat_state"), ok);
            f->state3 = state(v.find("decor_state"), ok);
            f->baseBlock = static_cast<int>(registry_.state(state(v.find("valid_base_block"), ok)).block);
            f->predicate = predicate(v.find("replaceable_blocks"));
            if (ok && f->predicate->ok && !(v.find("planted") && v.find("planted")->boolean)) f->type = Feature::Type::HugeFungus;
        } else if (t == "delta_feature") {
            f->state = state(v.find("contents"), ok);
            f->state2 = state(v.find("rim"), ok);
            f->heights = {intProvider(v.find("size")), intProvider(v.find("rim_size"))};
            if (ok && f->heights[0].ok && f->heights[1].ok) f->type = Feature::Type::Delta;
        } else if (t == "netherrack_replace_blobs") {
            f->state = state(v.find("state"), ok);
            f->state2 = state(v.find("target"), ok);
            f->heights = {intProvider(v.find("radius"))};
            if (ok && f->heights[0].ok) f->type = Feature::Type::ReplaceBlobs;
        } else if (t == "scattered_ore") {
            f->size = intOf(v.find("size"));
            f->discardOnAir = floatOf(v.find("discard_chance_on_air_exposure"));
            if (const JsonValue* targets = v.find("targets"); targets && targets->isArray()) {
                for (const JsonValue& tv : targets->items) {
                    Feature::Target target{rule(tv.find("target")), state(tv.find("state"), ok)};
                    ok = ok && target.rule.ok;
                    f->targets.push_back(std::move(target));
                }
            }
            if (ok && f->size >= 0) f->type = Feature::Type::ScatteredOre;
        } else if (t == "random_neighbor_spread") {
            f->providers.push_back(provider(v.find("block")));
            f->replaceableSet = blockSet(v.find("accepted_neighbors"), ok);
            f->predicate = predicate(v.find("can_replace"));
            f->heights = {intProvider(v.find("attempts")), intProvider(v.find("xz_offset")), intProvider(v.find("y_offset"))};
            for (const IntProvider& h : f->heights) ok = ok && h.ok;
            if (ok && f->providers[0].ok && f->predicate->ok) f->type = Feature::Type::NeighborSpread;
        } else if (t == "single_block_pillar") {
            f->providers.push_back(provider(v.find("block")));
            if (v.find("can_replace") != nullptr) f->predicate = predicate(v.find("can_replace"));
            const std::string dir = v.find("direction") ? stripNs(v.find("direction")->text) : std::string();
            f->direction = dir == "down" ? -1 : 1;
            f->probability = v.find("chance_to_continue") ? floatOf(v.find("chance_to_continue"), 1.0f) : 1.0f;
            if (const JsonValue* cap = v.find("cap_feature")) {
                f->choices.push_back(placedOf(cap));
                ok = ok && f->choices.back() != nullptr && f->choices.back()->runnable && f->choices.back()->feature->type != Feature::Type::Unsupported;
            }
            if (ok && f->providers[0].ok && f->predicate->ok && (dir == "up" || dir == "down")) f->type = Feature::Type::Pillar;
        } else if (t == "projected_random_patchy_square") {
            f->providers.push_back(provider(v.find("block")));
            f->predicate = predicate(v.find("project_through"));
            f->heights = {intProvider(v.find("size"))};
            f->size = intOf(v.find("max_projection_height"));
            if (f->providers[0].ok && f->predicate->ok && f->heights[0].ok) f->type = Feature::Type::PatchySquare;
        } else if (t == "stepped_column_cluster") {
            f->providers.push_back(provider(v.find("block")));
            f->predicate = predicate(v.find("continue_through"));
            f->predicate2 = predicate(v.find("can_replace"));
            f->replaceableSet = blockSet(v.find("cannot_place_on"), ok);
            f->heights = {intProvider(v.find("cluster_reach")), intProvider(v.find("column_count")), intProvider(v.find("column_reach")),
                          intProvider(v.find("height"))};
            for (const IntProvider& h : f->heights) ok = ok && h.ok;
            if (ok && f->providers[0].ok && f->predicate->ok && f->predicate2->ok) f->type = Feature::Type::SteppedColumns;
        } else if (t == "end_spike") {
            // (the data's spikes list is empty: they come from the world seed; a custom list is not read)
            const JsonValue* spikes = v.find("spikes");
            if (spikes == nullptr || (spikes->isArray() && spikes->items.empty())) f->type = Feature::Type::EndSpike;
        } else if (t == "end_platform") {
            f->type = Feature::Type::EndPlatform;
        } else if (t == "end_gateway") {
            f->type = Feature::Type::EndGateway;
            if (const JsonValue* exit = v.find("exit"); exit != nullptr && exit->isArray() && exit->items.size() >= 3) {
                f->gatewayExit = offsetOf(exit);
                f->gatewayExitValid = true;
            }
            if (const JsonValue* exact = v.find("exact"); exact != nullptr && exact->kind == JsonValue::Kind::Bool) f->gatewayExact = exact->boolean;
        } else if (t == "chorus_plant") {
            f->type = Feature::Type::ChorusPlant;
        } else if (t == "end_island") {
            f->type = Feature::Type::EndIsland;
        } else if (t == "weighted_random_selector") {
            if (const JsonValue* list = v.find("features"); list && list->isArray()) {
                for (const JsonValue& e : list->items) {
                    f->choices.push_back(placedOf(e.find("data")));
                    f->weights.push_back(intOf(e.find("weight"), 1));
                    f->totalWeight += f->weights.back();
                    ok = ok && f->choices.back() != nullptr;
                }
            }
            if (ok) f->type = Feature::Type::WeightedSelector;
        }
        return f;
    }

    std::unordered_map<std::string, const Placed*> byName_;

    // A configured feature by name (data/minecraft/worldgen/feature/<name>.json), read once.
    std::shared_ptr<const Feature> configured(const std::string& name) {
        auto& f = features_[name];
        if (!f) {
            JsonValue body;
            std::string err;
            const bool read = worldgen::parseJsonFile(datapacks::in(dir_ / "feature", name), body, err);
            if (read && datapacks::active()) preloadFeature(body, 0);
            f = read ? feature(body) : std::make_shared<Feature>();  // (a reference into an unordered_map outlives its growth)
        }
        return f;
    }

private:
    FeatureSet::Impl& impl_;
    std::filesystem::path dir_;
    const BlockRegistry& registry_;
    const BlockTags& tags_;
    std::map<std::string, const std::vector<bool>*> tagSets_;
    std::unordered_map<std::size_t, const std::vector<bool>*> blockSets_;  // by hash (two lists of one hash: the later is not looked for)
    std::unordered_map<std::string, std::shared_ptr<const Feature>> features_;
};

}  // namespace

FeatureSet::~FeatureSet() = default;

std::vector<std::uint8_t> buildFaceFullTable(const BlockRegistry& registry, const CollisionShapes& shapes) {
    std::vector<std::uint8_t> table(registry.stateCount(), 0);
    for (std::size_t id = 0; id < registry.stateCount(); ++id) {
        // A face is full when the boxes touching it cover an 8 x 8 grid of points on it.
        const std::vector<Aabb> boxes = shapes.boxes(static_cast<Block>(id));
        if (boxes.empty()) continue;
        for (int d = 0; d < 6; ++d) {
            const int axis = d < 2 ? 1 : d < 4 ? 2 : 0;
            const bool positive = (d & 1) != 0;
            const int u = axis == 0 ? 1 : 0, w = axis == 2 ? 1 : 2;
            bool full = true;
            for (int i = 0; i < 8 && full; ++i) {
                for (int j = 0; j < 8 && full; ++j) {
                    const double pu = (i + 0.5) / 8.0, pw = (j + 0.5) / 8.0;
                    bool covered = false;
                    for (const Aabb& b : boxes) {
                        const bool touches = positive ? b.max(axis) >= 1.0 - 1e-7 : b.min(axis) <= 1e-7;
                        if (touches && b.min(u) <= pu && pu <= b.max(u) && b.min(w) <= pw && pw <= b.max(w)) {
                            covered = true;
                            break;
                        }
                    }
                    full = covered;
                }
            }
            if (full) table[id] |= static_cast<std::uint8_t>(1u << d);
        }
    }
    return table;
}

std::unique_ptr<FeatureSet> FeatureSet::load(const std::filesystem::path& dataDir, const worldgen::BiomeRegistry& biomes, const std::vector<worldgen::BiomeId>& possibleBiomes,
                                             const BlockRegistry& registry, const BlockTags& tags, const CollisionShapes& shapes, const BlockSupport& support,
                                             std::string& error, const StructureSystem* structures, const FeatureDimension& dimension) {
    auto set = std::unique_ptr<FeatureSet>(new FeatureSet());
    set->impl_ = std::make_unique<Impl>();
    Impl& impl = *set->impl_;
    impl.dim = dimension;
    tLoadDimension() = dimension;  // (the height anchors read while loading resolve against it)
    impl.registry = &registry;
    impl.support = &support;
    impl.structures = structures;

    Loader loader(impl, dataDir / "data" / "minecraft" / "worldgen", registry, tags);
    impl.leaves = loader.tagSet("leaves");
    // What the heightmaps stop at, and what is solid (BlockStateBase.isSolid: the same blocks, a cobweb and a bamboo shoot).
    const std::vector<bool>* const motion = loader.tagSet("blocks_motion_in_heightmap");
    const std::optional<int> cobweb = registry.findBlock("cobweb"), bambooSapling = registry.findBlock("bamboo_sapling");
    impl.solid.assign(registry.stateCount(), 0);
    impl.motion.assign(registry.stateCount(), 0);
    for (std::size_t id = 0; id < registry.stateCount(); ++id) {
        const Block b = static_cast<Block>(id);
        const int block = static_cast<int>(registry.state(b).block);
        impl.motion[id] = impl.in(motion, b);
        impl.solid[id] = impl.motion[id] || block == cobweb.value_or(-1) || block == bambooSapling.value_or(-1);
    }
    impl.dirt = loader.tagSet("dirt");
    impl.sand = loader.tagSet("sand");
    impl.bambooGround = loader.tagSet("supports_bamboo");
    impl.bambooPodzolReplaceable = loader.tagSet("beneath_bamboo_podzol_replaceable");
    impl.bambooTrunk = registry.parse("bamboo[age=1,leaves=none,stage=0]").value_or(Block::Air);
    impl.bambooTopSmall = registry.with(impl.bambooTrunk, "leaves", "small");
    impl.bambooTopLarge = registry.with(impl.bambooTrunk, "leaves", "large");
    impl.bambooFinal = registry.with(impl.bambooTopLarge, "stage", "1");
    impl.podzol = registry.parse("podzol").value_or(Block::Air);
    impl.brownMushroom = registry.findBlock("brown_mushroom").value_or(-1);
    impl.mossyCarpet = registry.findBlock("pale_moss_carpet").value_or(-1);
    impl.redMushroom = registry.findBlock("red_mushroom").value_or(-1);
    impl.sugarCane = registry.findBlock("sugar_cane").value_or(-1);
    impl.cactus = registry.findBlock("cactus").value_or(-1);
    impl.frostedIce = registry.findBlock("frosted_ice").value_or(-1);
    impl.leafLitter = registry.findBlock("leaf_litter").value_or(-1);
    impl.lilyPad = registry.findBlock("lily_pad").value_or(-1);
    impl.vine = registry.findBlock("vine").value_or(-1);
    impl.logs = loader.tagSet("logs");
    impl.replaceableByTrees = loader.tagSet("replaceable_by_trees");
    impl.beeNest = registry.parse("bee_nest[facing=south]").value_or(Block::Air);
    impl.vineDefault = registry.parse("vine").value_or(Block::Air);
    impl.cocoa = registry.parse("cocoa").value_or(Block::Air);
    impl.shelfMushroom = registry.parse("shelf_mushroom").value_or(Block::Air);
    impl.shelfMushroomBlock = registry.findBlock("shelf_mushroom").value_or(-1);
    impl.replaceable = loader.tagSet("replaceable");
    impl.mushroomReplaceable = loader.tagSet("replaceable_by_mushrooms");
    impl.creakingHeart = registry.parse("creaking_heart[creaking_heart_state=dormant,natural=true]").value_or(Block::Air);
    impl.paleMossTip = registry.parse("pale_hanging_moss[tip=true]").value_or(Block::Air);
    impl.paleMossMiddle = registry.parse("pale_hanging_moss[tip=false]").value_or(Block::Air);

    // phase 4
    impl.biomes = &biomes;
    impl.faceFull = buildFaceFullTable(registry, shapes);
    impl.waterBlock = registry.findBlock("water").value_or(-1);
    impl.packedIceBlock = registry.findBlock("packed_ice").value_or(-1);
    impl.iceBlock = registry.findBlock("ice").value_or(-1);
    impl.blueIceBlock = registry.findBlock("blue_ice").value_or(-1);
    impl.snowLayerBlock = registry.findBlock("snow").value_or(-1);
    impl.ice = registry.parse("ice").value_or(Block::Air);
    impl.blueIce = registry.parse("blue_ice").value_or(Block::Air);
    impl.snowLayer = registry.parse("snow").value_or(Block::Air);
    impl.magma = registry.parse("magma_block").value_or(Block::Air);
    impl.snowCannot = loader.tagSet("cannot_support_snow_layer");
    impl.snowOverride = loader.tagSet("support_override_snow_layer");
    impl.featuresCannotReplace = loader.tagSet("features_cannot_replace");
    impl.chestBlock = registry.findBlock("chest").value_or(-1);
    impl.spawnerBlock = registry.findBlock("spawner").value_or(-1);
    impl.caveAir = registry.parse("cave_air").value_or(Block::Air);
    impl.cobblestone = registry.parse("cobblestone").value_or(Block::Air);
    impl.mossyCobblestone = registry.parse("mossy_cobblestone").value_or(Block::Air);
    impl.chest = registry.parse("chest").value_or(Block::Air);
    impl.spawner = registry.parse("spawner").value_or(Block::Air);
    impl.air = registry.parse("air").value_or(Block::Air);
    impl.waterSource = registry.parse("water").value_or(Block::Air);
    impl.snowBlock = registry.parse("snow_block").value_or(Block::Air);
    impl.fire = loader.tagSet("fire");
    impl.baseStoneOverworld = loader.tagSet("base_stone_overworld");
    impl.sculkReplaceable = loader.tagSet("sculk_replaceable");
    impl.sculkReplaceableWorldGen = loader.tagSet("sculk_replaceable_world_gen");
    impl.sculkInhibitors = loader.tagSet("sculk_growth_inhibitors");
    impl.sculkVeinBlock = registry.findBlock("sculk_vein").value_or(-1);
    impl.sculk = registry.parse("sculk").value_or(Block::Air);
    impl.sculkVein = registry.parse("sculk_vein").value_or(Block::Air);
    if (impl.sculkVeinBlock >= 0) impl.sculkVeins = SculkVeins(registry, impl.sculkVeinBlock);
    impl.sculkSensor = registry.parse("sculk_sensor").value_or(Block::Air);
    impl.sculkShrieker = registry.with(registry.parse("sculk_shrieker").value_or(Block::Air), "can_summon", "true");
    impl.lavaBlock = registry.findBlock("lava").value_or(-1);
    impl.sculkBlock = registry.findBlock("sculk").value_or(-1);
    impl.sculkCatalystBlock = registry.findBlock("sculk_catalyst").value_or(-1);
    impl.movingPistonBlock = registry.findBlock("moving_piston").value_or(-1);

    // the Nether and the End
    impl.bedrockBlock = registry.findBlock("bedrock").value_or(-1);
    impl.netherWartBlock = registry.findBlock("nether_wart_block").value_or(-1);
    impl.chorusPlantBlock = registry.findBlock("chorus_plant").value_or(-1);
    impl.chorusFlowerBlock = registry.findBlock("chorus_flower").value_or(-1);
    impl.weepingVines = registry.parse("weeping_vines").value_or(Block::Air);
    impl.weepingVinesPlant = registry.parse("weeping_vines_plant").value_or(Block::Air);
    impl.obsidian = registry.parse("obsidian").value_or(Block::Air);
    impl.ironBars = registry.parse("iron_bars").value_or(Block::Air);
    impl.bedrock = registry.parse("bedrock").value_or(Block::Air);
    impl.fireState = registry.parse("fire").value_or(Block::Air);
    impl.endGateway = registry.parse("end_gateway").value_or(Block::Air);
    impl.endStone = registry.parse("end_stone").value_or(Block::Air);
    impl.chorusFlower = registry.parse("chorus_flower[age=5]").value_or(Block::Air);
    {
        const Block plant = registry.parse("chorus_plant").value_or(Block::Air);
        static const char* const kSides[6] = {"down", "up", "north", "east", "south", "west"};
        for (int mask = 0; mask < 64; ++mask) {
            Block s = plant;
            for (int i = 0; i < 6; ++i) s = registry.with(s, kSides[i], (mask >> i) & 1 ? "true" : "false");
            impl.chorusPlant[static_cast<std::size_t>(mask)] = s;
        }
    }
    impl.chorusSupport = loader.tagSet("supports_chorus_plant");
    impl.deltaBlocked.assign(registry.blocks().size(), false);
    for (const char* n : {"bedrock", "nether_bricks", "nether_brick_fence", "nether_brick_stairs", "nether_wart", "chest", "spawner"}) {
        if (const auto i = registry.findBlock(n)) impl.deltaBlocked[static_cast<std::size_t>(*i)] = true;
    }

    // FeatureSorter.buildFeaturesPerStep: nodes (step, index of first appearance), an edge from each feature of a biome's list to the
    // next one, a depth-first search over the nodes in order, the finishing order reversed.
    std::unordered_map<std::string, int> indexOf;
    std::vector<std::string> names;
    using Node = std::pair<int, int>;  // step, index
    std::map<Node, std::set<Node>> edges;
    std::size_t stepCount = 0;
    for (const worldgen::BiomeId biome : possibleBiomes) {
        const worldgen::BiomeInfo& info = biomes.info(biome);
        stepCount = std::max(stepCount, info.featureSteps.size());
        std::vector<Node> list;
        for (std::size_t step = 0; step < info.featureSteps.size(); ++step) {
            for (const std::string& name : info.featureSteps[step]) {
                const auto [it, added] = indexOf.try_emplace(name, static_cast<int>(names.size()));
                if (added) names.push_back(name);
                list.emplace_back(static_cast<int>(step), it->second);
            }
        }
        for (std::size_t i = 0; i < list.size(); ++i) {
            std::set<Node>& out = edges[list[i]];
            if (i + 1 < list.size()) out.insert(list[i + 1]);
        }
    }
    std::set<Node> visited, onStack;
    std::vector<Node> sorted;
    // Depth first without recursion: with a data pack's biomes the chain is over a thousand features long, too deep for the stack.
    using Out = std::set<Node>;
    static const Out kNone;
    const auto outOf = [&](const Node& n) -> const Out& {
        const auto it = edges.find(n);
        return it != edges.end() ? it->second : kNone;
    };
    const auto dfs = [&](const Node& start) {  // true: a cycle
        std::vector<std::pair<Node, Out::const_iterator>> stack;
        onStack.insert(start);
        stack.emplace_back(start, outOf(start).begin());
        while (!stack.empty()) {
            auto& [n, next] = stack.back();
            if (next == outOf(n).end()) {
                onStack.erase(n);
                visited.insert(n);
                sorted.push_back(n);
                stack.pop_back();
                continue;
            }
            const Node nx = *next++;
            if (visited.count(nx)) continue;
            if (!onStack.insert(nx).second) return true;
            stack.emplace_back(nx, outOf(nx).begin());
        }
        return false;
    };
    for (const auto& [node, out] : edges) {
        if (!visited.count(node) && dfs(node)) {
            error = "the biomes' feature lists have a cycle (the game would try to fix it; Firecrest does not)";
            return nullptr;
        }
    }
    std::reverse(sorted.begin(), sorted.end());

    // The top-level placed features first (their index is their index of first appearance), then whatever they refer to.
    impl.topCount = names.size();
    for (const std::string& name : names) {
        impl.placed.emplace_back();
        loader.byName_[name] = &impl.placed.back();
    }
    for (std::size_t i = 0; i < names.size(); ++i) loader.fill(impl.placed[i], names[i]);
    std::map<Node, int> positionInStep;  // (a feature may be in one step for one biome and in another for the next: it has a place in each)
    impl.steps.assign(stepCount, {});
    for (const Node& n : sorted) {
        auto& step = impl.steps[static_cast<std::size_t>(n.first)];
        positionInStep[n] = static_cast<int>(step.size());
        step.push_back(n.second);
    }
    {  // every other placed feature too, for the structures' feature pieces
        std::error_code ec;
        // (their names as the files elsewhere give them: without "minecraft:")
        const auto names = [&](const char* kind) {
            const std::filesystem::path dir = dataDir / "data" / "minecraft" / "worldgen" / kind;
            std::vector<std::string> out;
            for (const std::filesystem::path& file : datapacks::list(dir)) out.push_back(stripNs(datapacks::idOf(dir, file)));
            return out;
        };
        for (const std::string& name : names("placed_feature")) (void)loader.placedByName(name);
        impl.byName = loader.byName_;
        for (const std::string& name : names("feature")) impl.configuredByName[name] = loader.configured(name);
    }
    impl.biomeSteps.assign(biomes.size(), {});
    impl.biomeHas.assign(biomes.size(), std::vector<bool>(names.size(), false));
    for (std::size_t b = 0; b < biomes.size(); ++b) {
        const worldgen::BiomeInfo& info = biomes.info(static_cast<worldgen::BiomeId>(b));
        impl.biomeSteps[b].resize(info.featureSteps.size());
        for (std::size_t step = 0; step < info.featureSteps.size(); ++step) {
            for (const std::string& name : info.featureSteps[step]) {
                const auto it = indexOf.find(name);
                if (it == indexOf.end()) continue;  // (a biome the biome source never gives)
                if (const auto at = positionInStep.find({static_cast<int>(step), it->second}); at != positionInStep.end()) impl.biomeSteps[b][step].push_back(at->second);
                impl.biomeHas[b][static_cast<std::size_t>(it->second)] = true;
            }
        }
    }
    return set;
}

namespace {
// FALCON_PROFILE_WORLDGEN=1: the features that take the decoration's time, every 50 chunks (stderr), slowest first.
struct FeatureProfile {
    std::mutex mutex;
    std::unordered_map<std::string, double> millis;
    long chunks = 0;
    void add(const std::string& name, double ms) {
        std::lock_guard<std::mutex> lock(mutex);
        millis[name] += ms;
    }
    void chunkDone() {
        std::lock_guard<std::mutex> lock(mutex);
        if (++chunks % 50 != 0) return;
        std::vector<std::pair<double, std::string>> sorted;
        double total = 0.0;
        for (const auto& [name, ms] : millis) sorted.emplace_back(ms, name), total += ms;
        std::sort(sorted.rbegin(), sorted.rend());
        std::fprintf(stderr, "[feature profile] %ld chunks, %.1f ms each:", chunks, total / static_cast<double>(chunks));
        for (std::size_t i = 0; i < sorted.size() && i < 14; ++i) std::fprintf(stderr, " %s %.1f", sorted[i].second.c_str(), sorted[i].first / static_cast<double>(chunks));
        std::fprintf(stderr, "\n");
    }
};
FeatureProfile* featureProfile() {
    static FeatureProfile* p = std::getenv("FALCON_PROFILE_WORLDGEN") != nullptr ? new FeatureProfile : nullptr;
    return p;
}
}  // namespace

void FeatureSet::decorate(DecorationRegion& region, std::int64_t worldSeed, const std::vector<worldgen::BiomeId>& biomesNearby,
                          const std::function<worldgen::BiomeId(int, int, int)>& biomeAt,
                          const std::function<void(int, WorldgenRandom&, std::int64_t)>& beforeStep) const {
    const Impl& impl = *impl_;
    WorldgenRandom random;
    const int originX = region.chunkX() * 16, originZ = region.chunkZ() * 16;
    region.setWorldSeed(worldSeed);
    const std::int64_t decorationSeed = random.setDecorationSeed(worldSeed, originX, originZ);
    for (std::size_t step = 0; step < impl.steps.size(); ++step) {
        if (beforeStep) beforeStep(static_cast<int>(step), random, decorationSeed);
        std::vector<int> ids;  // positions in the step's list
        for (const worldgen::BiomeId b : biomesNearby) {
            if (b >= impl.biomeSteps.size() || step >= impl.biomeSteps[b].size()) continue;
            ids.insert(ids.end(), impl.biomeSteps[b][step].begin(), impl.biomeSteps[b][step].end());
        }
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        for (const int id : ids) {
            const int placed = impl.steps[step][static_cast<std::size_t>(id)];
            const Placed& p = impl.placed[static_cast<std::size_t>(placed)];
            if (!p.runnable) continue;
            random.setFeatureSeed(decorationSeed, id, static_cast<int>(step));
            const auto started = std::chrono::steady_clock::now();
            impl.run(p, 0, originX, impl.dim.levelMinY, originZ, region, random, static_cast<std::size_t>(placed), biomeAt);
            if (FeatureProfile* profile = featureProfile())
                profile->add(p.name, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
        }
    }
    if (FeatureProfile* profile = featureProfile()) profile->chunkDone();
}

bool FeatureSet::placeConfigured(const std::string& name, DecorationRegion& region, WorldgenRandom& random, int x, int y, int z,
                                 const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const {
    const auto it = impl_->configuredByName.find(name.rfind("minecraft:", 0) == 0 ? name.substr(10) : name);
    if (it == impl_->configuredByName.end() || it->second->type == Feature::Type::Unsupported) return false;
    Placed p;
    p.name = name;
    p.feature = it->second;
    p.runnable = true;
    return impl_->run(p, 0, x, y, z, region, random, 0, biomeAt);
}

bool FeatureSet::placeNamed(const std::string& name, DecorationRegion& region, WorldgenRandom& random, int x, int y, int z,
                            const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const {
    const auto it = impl_->byName.find(name.rfind("minecraft:", 0) == 0 ? name.substr(10) : name);
    if (it == impl_->byName.end() || !it->second->runnable) return false;
    return impl_->run(*it->second, 0, x, y, z, region, random, static_cast<std::size_t>(-1), biomeAt);
}

std::size_t FeatureSet::stepCount() const { return impl_->steps.size(); }
std::size_t FeatureSet::featureCount() const { return impl_->topCount; }
std::vector<std::string> FeatureSet::notRunnable() const {
    std::vector<std::string> out;
    for (const Placed& p : impl_->placed) {  // (the ones a selector picks from too)
        if (p.runnable && p.feature->type != Feature::Type::Unsupported) continue;
        out.push_back(p.name + " (" + (p.runnable ? p.feature->typeName : std::string("placement")) + ")");
    }
    return out;
}

std::size_t FeatureSet::runnableCount() const {
    std::size_t n = 0;
    for (std::size_t i = 0; i < impl_->topCount; ++i) n += impl_->placed[i].runnable && impl_->placed[i].feature->type != Feature::Type::Unsupported ? 1 : 0;
    return n;
}

}  // namespace falcon
