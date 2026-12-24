#include "falcon/worldgen/lod_surface.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <array>
#include <cmath>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon::worldgen {

namespace {

struct Rgb {
    float r, g, b;
};

Rgb fromHex(std::uint32_t rgb) {
    return {static_cast<float>((rgb >> 16) & 255u), static_cast<float>((rgb >> 8) & 255u), static_cast<float>(rgb & 255u)};
}

std::uint8_t byteOf(float v) { return static_cast<std::uint8_t>(std::clamp(v + 0.5f, 0.0f, 255.0f)); }

bool has(std::string_view name, std::string_view part) { return name.find(part) != std::string_view::npos; }

// The game's grass colour map is a triangle over temperature and rainfall (rainfall counted only as far as it is warm); these are its three corners.
Rgb grassOf(float temperature, float downfall) {
    const float t = std::clamp(temperature, 0.0f, 1.0f);
    const float d = std::clamp(downfall, 0.0f, 1.0f) * t;
    const Rgb cold = fromHex(0x80B497), dry = fromHex(0xBFB755), wet = fromHex(0x59C93C);
    const float wCold = 1.0f - t, wDry = t - d, wWet = d;
    return {cold.r * wCold + dry.r * wDry + wet.r * wWet, cold.g * wCold + dry.g * wDry + wet.g * wWet, cold.b * wCold + dry.b * wDry + wet.b * wWet};
}

// The same for the foliage colour map (the leaves of oak, acacia, jungle and dark oak): its corners are the cold, the hot and dry, and the hot and wet.
Rgb foliageOf(float temperature, float downfall) {
    const float t = std::clamp(temperature, 0.0f, 1.0f);
    const float d = std::clamp(downfall, 0.0f, 1.0f) * t;
    const Rgb cold = fromHex(0x60A17B), dry = fromHex(0xAEA42A), wet = fromHex(0x48B518);
    const float wCold = 1.0f - t, wDry = t - d, wWet = d;
    return {cold.r * wCold + dry.r * wDry + wet.r * wWet, cold.g * wCold + dry.g * wDry + wet.g * wWet, cold.b * wCold + dry.b * wDry + wet.b * wWet};
}

}  // namespace

LodSurface::LodSurface(std::shared_ptr<const OverworldGenerator> generator, std::vector<LodTrees> trees, LodColourMaps maps, LodTreeBlocks realTrees, LodPlantBlocks realPlants,
                       LodStructures structures)
    : generator_(std::move(generator)), trees_(std::move(trees)), realTrees_(std::move(realTrees)), realPlants_(std::move(realPlants)), structures_(std::move(structures)) {
    const BiomeRegistry& registry = generator_->biomes();
    looks_.resize(registry.size());
    for (std::size_t i = 0; i < registry.size(); ++i) {
        const BiomeInfo& info = registry.info(static_cast<BiomeId>(i));
        std::string_view name = info.name;
        if (name.rfind("minecraft:", 0) == 0) name.remove_prefix(10);
        Look& look = looks_[i];
        look.temperature = info.temperature;
        // What the top of the ground is made of, from the biome's name (the surface rules choose it by the same families of biome).
        // Only grass is tinted (by the biome); the other tops are drawn with their texture as it is.
        Rgb ground{255.0f, 255.0f, 255.0f};
        if (has(name, "ocean") || has(name, "river")) {
            look.kind = Kind::Water;
        } else if (has(name, "desert") || has(name, "beach")) {
            look.kind = Kind::Sand;
        } else if (has(name, "badlands")) {
            look.kind = Kind::Terracotta;
        } else if (has(name, "mushroom")) {
            look.kind = Kind::Mycelium;
        } else if (has(name, "ice_spikes") || has(name, "snowy") || has(name, "frozen") || has(name, "grove") || has(name, "jagged_peaks")) {
            look.kind = Kind::Snow;
        } else if (has(name, "stony") || has(name, "windswept_gravelly")) {
            look.kind = Kind::Stone;
        } else {
            look.kind = Kind::Grass;
            ground = info.grassColor ? fromHex(*info.grassColor) : maps.grass ? fromHex(maps.grass(info.temperature, info.downfall)) : grassOf(info.temperature, info.downfall);
            if (info.grassColorModifier == GrassColorModifier::Swamp) ground = fromHex(0x6A7039);
            if (info.grassColorModifier == GrassColorModifier::DarkForest) ground = {ground.r * 0.5f + 0x28 * 0.5f, ground.g * 0.5f + 0x34 * 0.5f, ground.b * 0.5f + 0x0A * 0.5f};
        }
        look.r = byteOf(ground.r);
        look.g = byteOf(ground.g);
        look.b = byteOf(ground.b);
        const Rgb water = fromHex(info.waterColor.value_or(0x3F76E4u));
        // Leaves: the foliage tint of the biome (a swamp has its own), which is not its grass tint.
        const Rgb foliage = info.foliageColor ? fromHex(*info.foliageColor) : maps.foliage ? fromHex(maps.foliage(info.temperature, info.downfall)) : foliageOf(info.temperature, info.downfall);
        look.leafR = byteOf(foliage.r);
        look.leafG = byteOf(foliage.g);
        look.leafB = byteOf(foliage.b);
        look.waterR = byteOf(water.r);
        look.waterG = byteOf(water.g);
        look.waterB = byteOf(water.b);
        look.frozen = has(name, "frozen");
    }
}

LodColumn LodSurface::column(int x, int z, LodPredictor how) const {
    return paint(x, z, how == LodPredictor::Density ? generator_->surfaceHeightQuickAt(x, z) : generator_->preliminarySurfaceAt(x, z), false);
}

namespace {

// A cheap hash of a place (the same everywhere, so a tile made twice is the same): what decides whether a column has a tree and how its colour varies.
std::uint32_t hashPlace(int x, int z) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 0x9E3779B1u ^ static_cast<std::uint32_t>(z) * 0x85EBCA6Bu;
    h ^= h >> 15;
    h *= 0x2C1B3C6Du;
    h ^= h >> 12;
    h *= 0x297A2D39u;
    h ^= h >> 15;
    return h;
}

}  // namespace

std::array<std::uint8_t, 3> LodSurface::leafTint(const Look& look, int kind) {
    // The leaf texture is multiplied by the foliage tint of the biome (oak, acacia, jungle, dark oak); birch and spruce leaves have a colour of their own, cherry leaves none.
    switch (kind) {
        case 2: return {0x80, 0xA7, 0x55};
        case 3: return {0x61, 0x99, 0x61};
        case 6: return {255, 255, 255};
        default: return {look.leafR, look.leafG, look.leafB};
    }
}

LodColumn LodSurface::paint(int x, int z, int floor, bool varied) const {
    LodColumn out;
    out.floor = static_cast<std::int16_t>(floor);
    out.ground = LodGround::Water;
    const BiomeId biome = generator_->biomeAt(x, floor, z);
    const Look& look = looks_[biome < looks_.size() ? biome : 0];

    if (floor < kSeaLevel) {  // under the sea: the top is the water, with a subtle depth gradient
        out.water = true;
        out.height = kSeaLevel;
        if (look.frozen) {  // an ice sheet on the sea
            out.ice = true;
            out.r = out.g = out.b = 255;
            return out;
        }
        // (Measured against the real sea in the same view, the opaque colour was about a quarter too bright: the real water lets the dark sea floor show through it. x 0.78.)
        const float deep = 0.78f * (1.0f - 0.15f * std::clamp(static_cast<float>(kSeaLevel - floor) / 32.0f, 0.0f, 1.0f));
        out.r = byteOf(look.waterR * deep);
        out.g = byteOf(look.waterG * deep);
        out.b = byteOf(look.waterB * deep);
        return out;
    }

    out.height = static_cast<std::int16_t>(floor);
    out.ground = look.kind == Kind::Water ? Kind::Sand : look.kind;  // (the shore of an ocean biome is sand)
    std::uint8_t r = look.r, g = look.g, b = look.b;
    // Snow where it is cold at that height (the game cools the air 0.00125 a block above y 80), and bare rock above the trees on a mountain.
    const float temperature = look.temperature - std::max(0, floor - 80) * 0.00125f;
    if (temperature < 0.15f && look.kind != Kind::Water) {
        r = g = b = 255;
        out.bareSnow = look.kind != Kind::Grass && look.kind != Kind::Mycelium;  // (a cold plain has earth under its snow; a peak has rock)
        out.ground = Kind::Snow;
    } else if (look.kind == Kind::Grass && floor > 155) {
        r = g = b = 255;  // bare rock from here up: no earth on it, so the top and the side of a cliff are stone
        out.ground = Kind::Stone;
    }
    if (varied) {
        // A forest: trees generate in natural clusters with coherent 5x5 rounded canopies, forming continuous forest
        // canopies instead of noisy isolated 1x1 pillars.
        const LodTrees trees = look.kind != Kind::Water && biome < trees_.size() ? trees_[biome] : LodTrees{};
        if (trees.kind != 0 && out.height > kSeaLevel && look.kind != Kind::Sand && look.kind != Kind::Stone && look.kind != Kind::Terracotta && out.ground != Kind::Stone) {
            const int cx = x >= 0 ? x / 4 : (x - 3) / 4;
            const int cz = z >= 0 ? z / 4 : (z - 3) / 4;
            const int remX = x - cx * 4;
            const int remZ = z - cz * 4;
            const int qx = remX >= 2 ? 1 : -1;
            const int qz = remZ >= 2 ? 1 : -1;
            const float prob = std::min(0.92f, trees.perChunk * 16.0f / 256.0f);
            int bestTall = 0;
            const int cellDirs[4][2] = {{0, 0}, {qx, 0}, {0, qz}, {qx, qz}};
            for (const auto& dir : cellDirs) {
                const int scx = cx + dir[0], scz = cz + dir[1];
                const std::uint32_t th = hashPlace(scx * 0x45D9F3Bu + 0x12345u, scz * 0x45D9F3Bu + 0x67891u);
                if (static_cast<float>(th & 0xFFFFu) / 65536.0f < prob) {
                    const int tx = scx * 4 + static_cast<int>((th >> 16) & 3u);
                    const int tz = scz * 4 + static_cast<int>((th >> 18) & 3u);
                    const int dx = x - tx, dz = z - tz;
                    if (dx * dx + dz * dz <= 5) {
                        const int tall = std::max(1, trees.height + static_cast<int>((th >> 20) & 1u));
                        bestTall = std::max(bestTall, tall);
                        out.trunk |= dx == 0 && dz == 0;
                    }
                }
            }
            if (bestTall > 0) {
                const auto tint = leafTint(look, trees.kind);
                r = tint[0], g = tint[1], b = tint[2];
                out.height = static_cast<std::int16_t>(out.height + bestTall);
                out.canopy = static_cast<std::uint8_t>(std::min(bestTall, 255));
                out.tree = static_cast<std::uint8_t>(trees.kind);
            }
        }
    }
    out.r = r;
    out.g = g;
    out.b = b;
    return out;
}

LodGrid LodSurface::grid(int originX, int originZ, int cell, int cells, LodMode mode) const {
    LodGrid out;
    const int side = cells + 3;
    out.side = side;
    const auto count = static_cast<std::size_t>(side) * static_cast<std::size_t>(side);
    out.columns.resize(count);
    std::vector<int> floors(count);
    std::vector<std::pair<std::int16_t, std::int16_t>> gaps;  // (LodMode::Chunk)
    // A column is read in the middle of its cell (g = i + 1).
    const auto xOf = [&](int g) { return originX + (g - 1) * cell + cell / 2; };
    const auto zOf = [&](int g) { return originZ + (g - 1) * cell + cell / 2; };
    const auto at = [&](int gi, int gj) { return static_cast<std::size_t>(gj * side + gi); };
    const bool real = mode == LodMode::Chunk && cell == 1 && realTrees_;  // (the decorator's trees, not a guess)

    auto mark = std::chrono::steady_clock::now();  // (the time of each part, for the log)
    const auto lap = [&] {
        const auto now = std::chrono::steady_clock::now();
        const float ms = std::chrono::duration<float, std::milli>(now - mark).count();
        return mark = now, ms;
    };
    if (mode == LodMode::Chunk) {
        // The ground of whole chunks, made once each however many of their columns the cells use.
        // (and the gap under each column's top: an overhang)
        using Ground = ChunkGround;
        std::unordered_map<std::uint64_t, Ground> chunks;
        gaps.resize(count);
        for (int gj = 0; gj < side; ++gj) {
            for (int gi = 0; gi < side; ++gi) {
                const int x = xOf(gi), z = zOf(gj);
                const std::uint64_t key = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(x >> 4)) << 32) | static_cast<std::uint32_t>(z >> 4);
                auto it = chunks.find(key);
                if (it == chunks.end()) {
                    Ground ground;
                    ground.key = static_cast<std::int64_t>(key);
                    bool cached = false;
                    {
                        std::lock_guard<std::mutex> lock(cacheMutex_);
                        for (const ChunkGround& g : cache_)
                            if (g.key == ground.key) ground = g, cached = true;
                    }
                    if (!cached) {
                        if (structures_.heights) structures_.heights(x >> 4, z >> 4, ground.heights, &ground.layerBottom, &ground.under);
                        else generator_->surfaceHeights(x >> 4, z >> 4, ground.heights, &ground.layerBottom, &ground.under);
                        std::lock_guard<std::mutex> lock(cacheMutex_);
                        cache_.push_back(ground);
                        if (cache_.size() > kChunkCache) cache_.pop_front();
                    }
                    it = chunks.emplace(key, ground).first;
                }
                const auto k = static_cast<std::size_t>((x & 15) + 16 * (z & 15));
                floors[at(gi, gj)] = it->second.heights[k];
                gaps[at(gi, gj)] = {it->second.layerBottom[k], it->second.under[k]};
            }
        }
    } else if (mode == LodMode::Direct) {
        // The real height of every column, found fast: the full search on a sparse grid (every 4th column and the last), and every other column searched from a guess, the
        // interpolation of the nodes corrected by how wrong it was at the two columns just made (terrain errors run in patches), which the search usually confirms in two or three probes.
        std::vector<int> nodes;
        for (int g = 0; g < side; g += 4) nodes.push_back(g);
        if (nodes.back() != side - 1) nodes.push_back(side - 1);
        const auto n = static_cast<int>(nodes.size());
        std::vector<float> nodeHeight(static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
        for (int b = 0; b < n; ++b) {
            for (int a = 0; a < n; ++a) {
                nodeHeight[static_cast<std::size_t>(b * n + a)] =
                    static_cast<float>(generator_->surfaceHeightQuickAt(xOf(nodes[static_cast<std::size_t>(a)]), zOf(nodes[static_cast<std::size_t>(b)])));
            }
        }
        std::vector<int> segment(static_cast<std::size_t>(side));
        std::vector<float> along(static_cast<std::size_t>(side));
        std::vector<bool> isNode(static_cast<std::size_t>(side), false);
        for (const int g : nodes) isNode[static_cast<std::size_t>(g)] = true;
        for (int g = 0, s = 0; g < side; ++g) {
            while (s + 2 < n && nodes[static_cast<std::size_t>(s + 1)] <= g) ++s;
            segment[static_cast<std::size_t>(g)] = s;
            along[static_cast<std::size_t>(g)] = static_cast<float>(g - nodes[static_cast<std::size_t>(s)]) / static_cast<float>(nodes[static_cast<std::size_t>(s + 1)] - nodes[static_cast<std::size_t>(s)]);
        }
        std::vector<float> smooth(count);  // the interpolation of the nodes, at every column
        const auto h = [&](int a, int b) { return nodeHeight[static_cast<std::size_t>(b * n + a)]; };
        for (int gj = 0; gj < side; ++gj) {
            const int sj = segment[static_cast<std::size_t>(gj)];
            const float fj = along[static_cast<std::size_t>(gj)];
            for (int gi = 0; gi < side; ++gi) {
                const int si = segment[static_cast<std::size_t>(gi)];
                const float fi = along[static_cast<std::size_t>(gi)];
                const float low = h(si, sj) * (1.0f - fi) + h(si + 1, sj) * fi;
                const float high = h(si, sj + 1) * (1.0f - fi) + h(si + 1, sj + 1) * fi;
                smooth[at(gi, gj)] = low * (1.0f - fj) + high * fj;
                if (isNode[static_cast<std::size_t>(gi)] && isNode[static_cast<std::size_t>(gj)]) {
                    floors[at(gi, gj)] = static_cast<int>(smooth[at(gi, gj)]);  // (exact: the node's own height)
                    continue;
                }
                float correction = 0.0f;
                int known = 0;
                if (gi > 0) correction += static_cast<float>(floors[at(gi - 1, gj)]) - smooth[at(gi - 1, gj)], ++known;
                if (gj > 0) correction += static_cast<float>(floors[at(gi, gj - 1)]) - smooth[at(gi, gj - 1)], ++known;
                const float guess = smooth[at(gi, gj)] + (known > 0 ? correction / static_cast<float>(known) : 0.0f);
                floors[at(gi, gj)] = generator_->surfaceHeightNear(xOf(gi), zOf(gj), static_cast<int>(std::lround(guess)));
            }
        }
    } else {
        for (int gj = 0; gj < side; ++gj) {
            for (int gi = 0; gi < side; ++gi) floors[at(gi, gj)] = generator_->preliminarySurfaceAt(xOf(gi), zOf(gj));
        }
    }
    if (mode == LodMode::Residual) {
        // The real height on a sparse grid (every 4th column, and the last one), and the difference from the preliminary surface spread over the columns between.
        std::vector<int> nodes;
        for (int g = 0; g < side; g += 4) nodes.push_back(g);
        if (nodes.back() != side - 1) nodes.push_back(side - 1);
        const auto n = static_cast<int>(nodes.size());
        std::vector<float> residual(static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
        for (int b = 0; b < n; ++b) {
            for (int a = 0; a < n; ++a) {
                const int gi = nodes[static_cast<std::size_t>(a)], gj = nodes[static_cast<std::size_t>(b)];
                residual[static_cast<std::size_t>(b * n + a)] = static_cast<float>(generator_->surfaceHeightQuickAt(xOf(gi), zOf(gj)) - floors[at(gi, gj)]);
            }
        }
        // Which pair of nodes holds column g, and how far along it is.
        std::vector<int> segment(static_cast<std::size_t>(side));
        std::vector<float> along(static_cast<std::size_t>(side));
        for (int g = 0, s = 0; g < side; ++g) {
            while (s + 2 < n && nodes[static_cast<std::size_t>(s + 1)] <= g) ++s;
            segment[static_cast<std::size_t>(g)] = s;
            const float span = static_cast<float>(nodes[static_cast<std::size_t>(s + 1)] - nodes[static_cast<std::size_t>(s)]);
            along[static_cast<std::size_t>(g)] = static_cast<float>(g - nodes[static_cast<std::size_t>(s)]) / span;
        }
        for (int gj = 0; gj < side; ++gj) {
            const int sj = segment[static_cast<std::size_t>(gj)];
            const float fj = along[static_cast<std::size_t>(gj)];
            for (int gi = 0; gi < side; ++gi) {
                const int si = segment[static_cast<std::size_t>(gi)];
                const float fi = along[static_cast<std::size_t>(gi)];
                const auto r = [&](int a, int b) { return residual[static_cast<std::size_t>(b * n + a)]; };
                const float low = r(si, sj) * (1.0f - fi) + r(si + 1, sj) * fi;
                const float high = r(si, sj + 1) * (1.0f - fi) + r(si + 1, sj + 1) * fi;
                floors[at(gi, gj)] += static_cast<int>(std::lround(low * (1.0f - fj) + high * fj));
            }
        }
    }
    out.ms[0] = lap();
    for (int gj = 0; gj < side; ++gj) {
        for (int gi = 0; gi < side; ++gi) {
            LodColumn& c = out.columns[at(gi, gj)];
            c = paint(xOf(gi), zOf(gj), floors[at(gi, gj)], !real);
            if (!gaps.empty() && !c.water && c.tree == 0) c.layerBottom = gaps[at(gi, gj)].first, c.under = gaps[at(gi, gj)].second;
        }
    }
    out.ms[1] = lap();
    if (real) {
        // The decorator's own trees, block by block: each column's leaves from the lowest to the highest (the box the far terrain draws), and its log.
        struct Crown {
            int low = std::numeric_limits<int>::max(), high = std::numeric_limits<int>::min(), kind = 0;
            bool log = false;
        };
        std::vector<Crown> crowns(count);
        const int x0 = originX - 1, z0 = originZ - 1;  // (the grid's ring included)
        realTrees_(
            x0, z0, side,
            [&](int x, int z) {
                const int gi = x - x0, gj = z - z0;
                return gi >= 0 && gi < side && gj >= 0 && gj < side ? floors[at(gi, gj)] : std::numeric_limits<int>::min();
            },
            [&](int x, int y, int z, bool leaf, int kind) {
                const int gi = x - x0, gj = z - z0;
                if (gi < 0 || gi >= side || gj < 0 || gj >= side) return;
                Crown& crown = crowns[at(gi, gj)];
                if (!leaf) return void(crown.log = true);
                crown.low = std::min(crown.low, y), crown.high = std::max(crown.high, y), crown.kind = kind;
            });
        for (int gj = 0; gj < side; ++gj) {
            for (int gi = 0; gi < side; ++gi) {
                const Crown& crown = crowns[at(gi, gj)];
                LodColumn& c = out.columns[at(gi, gj)];
                if (crown.kind == 0 || c.water || crown.high <= c.height) continue;
                const BiomeId biome = generator_->biomeAt(xOf(gi), c.floor, zOf(gj));
                const auto tint = leafTint(looks_[biome < looks_.size() ? biome : 0], crown.kind);
                c.r = tint[0], c.g = tint[1], c.b = tint[2];
                c.tree = static_cast<std::uint8_t>(crown.kind);
                c.layerBottom = c.under = static_cast<std::int16_t>(std::max(crown.low, c.floor + 1));  // (the leaves' lowest block)
                c.canopy = static_cast<std::uint8_t>(std::min(crown.high - c.floor, 255));
                c.height = static_cast<std::int16_t>(crown.high);
                c.trunk = crown.log;
            }
        }
    }
    out.ms[2] = lap();
    if (real && structures_.blocks) {
        // The structures' blocks: each column's highest block that makes one is its top, its walls those of the block under it, and the run of them down from the top a
        // box over the ground when it stops above it (a roof's eaves). The rest (fences, lanterns, crops) over the top are drawn as plants are.
        struct Stack {
            int top = std::numeric_limits<int>::min();
            std::uint16_t topBlock = 0;
            std::vector<std::pair<int, std::uint16_t>> blocks;  // (solid ones)
        };
        std::unordered_map<std::size_t, Stack> stacks;
        std::vector<LodGrid::Plant> details;
        const int x0 = originX - 1, z0 = originZ - 1;
        for (int cz = (originZ - 1) >> 4; cz <= (originZ + cells) >> 4; ++cz)
            for (int cx = (originX - 1) >> 4; cx <= (originX + cells) >> 4; ++cx) {
                std::array<std::int16_t, 256> surface{};
                for (int z = 0; z < 16; ++z)
                    for (int x = 0; x < 16; ++x) {
                        const int gi = cx * 16 + x - x0, gj = cz * 16 + z - z0;
                        surface[static_cast<std::size_t>(x + 16 * z)] = static_cast<std::int16_t>(
                            (gi >= 0 && gi < side && gj >= 0 && gj < side ? floors[at(gi, gj)] : generator_->preliminarySurfaceAt(cx * 16 + x, cz * 16 + z)) + 1);
                    }
                structures_.blocks(cx, cz, surface, [&](int x, int y, int z, std::uint16_t block, bool solid) {
                    const int gi = x - x0, gj = z - z0;
                    if (gi < 0 || gi >= side || gj < 0 || gj >= side) return;
                    if (!solid) return details.push_back({static_cast<std::int16_t>(x - originX), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z - originZ), block});
                    Stack& s = stacks[at(gi, gj)];
                    s.blocks.emplace_back(y, block);
                    if (y > s.top) s.top = y, s.topBlock = block;
                });
            }
        for (auto& [k, s] : stacks) {
            LodColumn& c = out.columns[k];
            if (c.water || s.top < c.floor) continue;  // ponytail: not over water (no ocean ruins or shipwrecks), not under the ground
            std::sort(s.blocks.begin(), s.blocks.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
            int bottom = s.top;
            for (const auto& [y, block] : s.blocks)
                if (y == bottom - 1) bottom = y;
            c.topBlock = s.topBlock;
            c.sideBlock = s.blocks.size() > 1 && s.blocks[1].first == s.top - 1 ? s.blocks[1].second : s.topBlock;
            c.height = static_cast<std::int16_t>(s.top);
            c.tree = 0, c.canopy = 0, c.trunk = false;
            if (bottom > c.floor + 1) c.layerBottom = static_cast<std::int16_t>(bottom), c.under = static_cast<std::int16_t>(c.floor);
            else c.layerBottom = c.under = 0;
        }
        for (const LodGrid::Plant& d : details) {
            const int gi = d.x + 1, gj = d.z + 1;
            if (d.y > out.columns[at(gi, gj)].height) out.plants.push_back(d);
        }
    }
    out.ms[3] = lap();
    if (real && realPlants_) {
        const int x0 = originX - 1, z0 = originZ - 1;
        realPlants_(
            originX, originZ, cells,
            [&](int x, int z) {
                const int gi = x - x0, gj = z - z0;
                if (gi < 0 || gi >= side || gj < 0 || gj >= side) return std::pair{generator_->surfaceHeightAt(x, z), LodGround::Grass};  // (a patch's spot outside)
                const LodColumn& c = out.columns[at(gi, gj)];
                // (a structure's column grows no grass: the decorator's own plants are placed before the structures in the game, but on its paths and floors there is none)
                return std::pair{static_cast<int>(c.floor), c.water ? LodGround::Water : c.topBlock != 0 ? LodGround::Stone : c.ground};
            },
            [&](int x, int y, int z, std::uint16_t block) {
                out.plants.push_back({static_cast<std::int16_t>(x - originX), static_cast<std::int16_t>(y), static_cast<std::int16_t>(z - originZ), block});
            });
    }
    out.ms[4] = lap();
    return out;
}

}  // namespace falcon::worldgen
