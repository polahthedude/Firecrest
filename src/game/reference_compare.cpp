#include "falcon/assets/data_packs.hpp"
#include "falcon/game/reference_compare.hpp"
#include "falcon/game/command_data.hpp"

#include "falcon/assets/nbt.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/structures.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/light.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include <stb_image.h>  // (the declaration of stbi_zlib_decode_malloc)

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

namespace fs = std::filesystem;

namespace {

// ---- the Anvil region files the game writes ---------------------------------------------------------------------------------

class RegionFiles {
public:
    explicit RegionFiles(fs::path dir) : dir_(std::move(dir)) {}

    // Whether the game saved the chunk (cx, cz), from the region's table alone.
    bool has(int cx, int cz) {
        const std::vector<unsigned char>& file = region(cx >> 5, cz >> 5);
        if (file.size() < 8192) return false;
        const std::size_t index = static_cast<std::size_t>((cx & 31) + (cz & 31) * 32) * 4;
        return file[index] != 0 || file[index + 1] != 0 || file[index + 2] != 0;
    }

    // Every chunk the game saved, from the files there are.
    std::vector<std::pair<int, int>> all() {
        std::vector<std::pair<int, int>> out;
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir_, ec)) {
            int rx = 0, rz = 0;
            if (std::sscanf(entry.path().filename().string().c_str(), "r.%d.%d.mca", &rx, &rz) != 2) continue;
            for (int i = 0; i < 1024; ++i) {
                if (has(rx * 32 + (i & 31), rz * 32 + (i >> 5))) out.emplace_back(rx * 32 + (i & 31), rz * 32 + (i >> 5));
            }
        }
        return out;
    }

    // The NBT of the chunk (cx, cz); nullopt if the game did not save it.
    std::optional<NbtTag> chunk(int cx, int cz) {
        const std::vector<unsigned char>& file = region(cx >> 5, cz >> 5);
        if (file.size() < 8192) return std::nullopt;
        const std::size_t index = static_cast<std::size_t>((cx & 31) + (cz & 31) * 32) * 4;
        const std::uint32_t entry = (static_cast<std::uint32_t>(file[index]) << 24) | (static_cast<std::uint32_t>(file[index + 1]) << 16) |
                                    (static_cast<std::uint32_t>(file[index + 2]) << 8) | file[index + 3];
        const std::size_t offset = static_cast<std::size_t>(entry >> 8) * 4096;
        if (entry == 0 || offset + 5 > file.size()) return std::nullopt;
        const std::uint32_t length = (static_cast<std::uint32_t>(file[offset]) << 24) | (static_cast<std::uint32_t>(file[offset + 1]) << 16) |
                                     (static_cast<std::uint32_t>(file[offset + 2]) << 8) | file[offset + 3];
        const unsigned compression = file[offset + 4];
        if (length < 1 || offset + 4 + length > file.size()) return std::nullopt;
        const unsigned char* data = file.data() + offset + 5;
        const std::size_t size = length - 1;
        std::vector<unsigned char> raw;
        if (compression == 2) {
            int out = 0;
            char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(data), static_cast<int>(size), &out);
            if (inflated == nullptr) return std::nullopt;
            raw.assign(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + out);
            stbi_image_free(inflated);
        } else if (compression == 1) {
            auto un = gunzip(data, size);
            if (!un) return std::nullopt;
            raw = std::move(*un);
        } else if (compression == 3) {
            raw.assign(data, data + size);
        } else {
            std::printf("[compare] a chunk is compressed with method %u (only deflate is read: set region-file-compression=deflate)\n", compression);
            return std::nullopt;
        }
        return parseNbt(raw);
    }

private:
    const std::vector<unsigned char>& region(int rx, int rz) {
        const auto key = std::make_pair(rx, rz);
        auto it = cache_.find(key);
        if (it == cache_.end()) {
            std::vector<unsigned char> bytes;
            std::ifstream in(dir_ / ("r." + std::to_string(rx) + "." + std::to_string(rz) + ".mca"), std::ios::binary);
            if (in) bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            it = cache_.emplace(key, std::move(bytes)).first;
        }
        return it->second;
    }
    fs::path dir_;
    std::map<std::pair<int, int>, std::vector<unsigned char>> cache_;
};

// "ns:oak_stairs[facing=east,half=bottom]" for a palette entry.
std::string stateText(const NbtTag& entry) {
    if (entry.type == NbtTag::Type::String) return entry.text;  // (26.x writes a state with no properties as a plain string)
    // 26.3 writes {id: "...", properties: {...}} (the older form was {Name, Properties}); a state without properties may be a single
    // unnamed string in a compound.
    std::string out = entry.getString("id");
    if (out.empty()) out = entry.getString("Name");
    if (out.empty()) {
        for (const auto& [k, v] : entry.fields) {
            if (v.type == NbtTag::Type::String && !v.text.empty()) {
                out = v.text;
                break;
            }
        }
    }
    const NbtTag* props = entry.get("properties");
    if (props == nullptr) props = entry.get("Properties");
    if (props != nullptr && !props->fields.empty()) {
        out += '[';
        bool first = true;
        for (const auto& [k, v] : props->fields) {
            if (!first) out += ',';
            first = false;
            out += k + "=" + v.text;
        }
        out += ']';
    }
    return out;
}

// The blocks of the game's chunk: 24 sections of 4096, in Falcon's block ids (air for anything Falcon does not know).
struct ReferenceChunk {
    std::array<std::array<Block, 4096>, kSectionCount> blocks{};
    std::array<bool, kSectionCount> present{};
    std::array<std::vector<std::uint8_t>, kSectionCount> sky, block;  // the light the game saved (2048 bytes, two cells a byte), empty where it saved none
    std::unordered_map<std::string, int> unknown;
};

bool readReferenceChunk(const NbtTag& root, const BlockRegistry& registry, ReferenceChunk& out, const char* wanted = "minecraft:full") {
    const NbtTag* sections = root.get("sections");
    if (sections == nullptr) return false;
    // (a chunk the game had not finished has no trees or ores yet: comparing it counts Falcon's as extra)
    const NbtTag* status = root.get("Status");
    if (status == nullptr) status = root.get("status");  // (26.4)
    if (status != nullptr && status->text != wanted) return false;
    const Block air = commonBlocks().air;
    for (auto& s : out.blocks) s.fill(air);
    for (const NbtTag& s : sections->items) {
        const int sy = static_cast<int>(s.getInt("Y")) + 4;  // section Y -4 is the lowest
        if (sy < 0 || sy >= kSectionCount) continue;
        for (const auto& [name, into] : {std::pair{"SkyLight", &out.sky}, std::pair{"BlockLight", &out.block}}) {
            if (const NbtTag* light = s.get(name); light != nullptr && light->numbers.size() == 2048) {
                auto& bytes = (*into)[static_cast<std::size_t>(sy)];
                bytes.resize(2048);
                for (std::size_t i = 0; i < 2048; ++i) bytes[i] = static_cast<std::uint8_t>(light->numbers[i] & 0xFF);
            }
        }
        const NbtTag* states = s.get("block_states");
        if (states == nullptr) continue;
        const NbtTag* palette = states->get("palette");
        if (palette == nullptr || palette->items.empty()) continue;
        std::vector<Block> ids;
        for (const NbtTag& entry : palette->items) {
            const std::string text = stateText(entry);
            const auto parsed = registry.parse(text);
            if (!parsed) {
                ++out.unknown[text];
                ids.push_back(air);
            } else {
                ids.push_back(*parsed);
            }
        }
        out.present[static_cast<std::size_t>(sy)] = true;
        const NbtTag* data = states->get("data");
        if (ids.size() == 1 || data == nullptr || data->numbers.empty()) {
            out.blocks[static_cast<std::size_t>(sy)].fill(ids[0]);
            continue;
        }
        int bits = 4;
        while ((1u << bits) < ids.size()) ++bits;
        const int perLong = 64 / bits;
        const std::uint64_t mask = (1ull << bits) - 1;
        for (int i = 0; i < 4096; ++i) {
            const std::size_t word = static_cast<std::size_t>(i / perLong);
            if (word >= data->numbers.size()) break;
            const std::uint64_t value = (static_cast<std::uint64_t>(data->numbers[word]) >> ((i % perLong) * bits)) & mask;
            out.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)] = value < ids.size() ? ids[value] : air;
        }
    }
    return true;
}

struct Pair {
    std::uint64_t count = 0;
    int minY = 1 << 30, maxY = -(1 << 30);
};

struct Tally {
    std::uint64_t compared = 0, same = 0;
    std::map<std::pair<std::string, std::string>, Pair> differences;  // (the game's block, Falcon's block)
    std::map<std::string, std::uint64_t> missingInFalcon, extraInFalcon;
    std::map<std::string, std::uint64_t> matched;  // by block: cells where both have it
    void add(const BlockRegistry& registry, Block reference, Block falcon, int y) {
        ++compared;
        const auto name = [&](Block b) { return registry.isAir(b) ? std::string("air") : registry.type(b).name; };
        const std::string v = name(reference), f = name(falcon);
        if (v == f) {  // (the same block; a differing property is not counted here)
            ++same;
            ++matched[v];
            return;
        }
        Pair& p = differences[{v, f}];
        ++p.count;
        p.minY = std::min(p.minY, y);
        p.maxY = std::max(p.maxY, y);
    }
};

void report(const char* title, const Tally& t) {
    std::printf("\n== %s\n", title);
    std::printf("   blocks compared: %llu   same block: %llu (%.2f %%)   different: %llu\n", static_cast<unsigned long long>(t.compared), static_cast<unsigned long long>(t.same),
                t.compared ? 100.0 * static_cast<double>(t.same) / static_cast<double>(t.compared) : 0.0, static_cast<unsigned long long>(t.compared - t.same));
    std::vector<std::pair<std::pair<std::string, std::string>, Pair>> rows(t.differences.begin(), t.differences.end());
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second.count > b.second.count; });
    std::printf("   the biggest differences (the game's block -> Falcon's block, blocks, heights):\n");
    for (std::size_t i = 0; i < std::min<std::size_t>(rows.size(), 28); ++i) {
        std::printf("     %-28s -> %-26s %10llu   y %d..%d\n", rows[i].first.first.c_str(), rows[i].first.second.c_str(), static_cast<unsigned long long>(rows[i].second.count),
                    rows[i].second.minY, rows[i].second.maxY);
    }
}

}  // namespace

// Falcon's light engine on the game's own blocks: the chunks of the region files become a level as they are, Falcon lights the inner ones
// (whose 8 neighbours are there) and every cell is compared with the light the game saved. No terrain difference gets in the way, so
// what differs is the light engine. Once with the block shapes (LightEngine.shapeOccludes, world/light.hpp) and once without.
// The game's ores from its own placed features (world/features.hpp, docs/decoration-pipeline.md) against Falcon's old ore table, both on
// Falcon's terrain with the carvers: each chunk's features run once on the plain terrain of its 3 x 3 chunks, and a chunk is its terrain
// plus the writes of the 9 runs round it. Compared on the 12 x 12 chunks in the middle (a run needs its 3 x 3, a chunk the runs of its 3 x 3).
// (`tags` must outlive the structure system: it reads them as it places)
std::unique_ptr<StructureSystem> loadStructures(const fs::path& gameDataDir, const fs::path& cacheDir, const BlockRegistry& registry, const BlockTags& tags,
                                                const worldgen::OverworldGenerator& generator, std::int64_t seed) {
    std::string error;
    const auto shapes = CollisionShapes::loadFromGameData(gameDataDir, cacheDir, registry, error);
    if (!shapes) return nullptr;
    auto structures = StructureSystem::load(gameDataDir, generator.biomes(), registry, tags, *shapes, seed, error);
    if (!structures) std::printf("[compare] structures: %s\n", error.c_str());
    return structures;
}

void compareOres(RegionFiles& regions, const BlockRegistry& registry, worldgen::OverworldGenerator& generator, std::int64_t seed, const fs::path& gameDataDir,
                 const fs::path& cacheDir, const Decorator& decorator) {
    // FALCON_CMP_AT=cx,cz: the chunks around that one instead of around 0, 0 (the old decoration is still compared, for 0, 0 or not).
    int cx0 = 0, cz0 = 0;
    if (const char* at = std::getenv("FALCON_CMP_AT")) (void)std::sscanf(at, "%d,%d", &cx0, &cz0);
    const BlockTags tags(gameDataDir / "data" / "minecraft" / "tags" / "block", registry);
    std::vector<worldgen::BiomeId> possible;
    for (const worldgen::BiomeId b : generator.biomeSource().parameters().biomes) {
        if (std::find(possible.begin(), possible.end(), b) == possible.end()) possible.push_back(b);
    }
    std::string error;
    const auto shapes = CollisionShapes::loadFromGameData(gameDataDir, cacheDir, registry, error);
    const auto support = BlockSupport::loadFromGameData(gameDataDir, registry, error);
    if (!shapes || !support) {
        std::printf("\n[compare] collision shapes or plant rules: %s\n", error.c_str());
        return;
    }
    const auto structures = loadStructures(gameDataDir, cacheDir, registry, tags, generator, seed);
    if (structures) structures->setSupport(*support);
    const auto features = FeatureSet::load(gameDataDir, generator.biomes(), possible, registry, tags, *shapes, *support, error, structures.get());
    if (!features) {
        std::printf("\n[compare] the game's features: %s\n", error.c_str());
        return;
    }
    std::printf("\n[compare] the game's features: %zu placed features in %zu steps, %zu of them run by this build\n", features->featureCount(), features->stepCount(),
                features->runnableCount());
    std::printf("   not run yet:");
    for (const std::string& n : features->notRunnable()) std::printf(" %s;", n.c_str());
    std::printf("\n");

    // The structures' starts of every chunk whose pieces can reach the runs.
    GeneratorStructureContext structureContext(generator);
    std::map<std::pair<int, int>, std::vector<std::shared_ptr<const StructureStart>>> startsAt;
    if (structures) {
        std::printf("[compare] structures: %zu, not made yet:", structures->structureCount());
        for (const std::string& n : structures->unsupported()) std::printf(" %s;", n.c_str());
        std::printf("\n");
        const int reach = structures->maxReach();
        for (int cz = cz0 - 7 - reach; cz < cz0 + 7 + reach; ++cz) {
            for (int cx = cx0 - 7 - reach; cx < cx0 + 7 + reach; ++cx) startsAt[{cx, cz}] = structures->createStarts(cx, cz, structureContext);
        }
    }

    // Their terrain adaptation in the chunks' density (the beardifier), as the game makes the terrain.
    if (structures) {
        generator.setDensityAdjust([&](float* density, int x, int z, int minY, int height) {
            std::vector<std::shared_ptr<const StructureStart>> near;
            const BoundingBox around{x * 16 - 12, kMinY, z * 16 - 12, x * 16 + 27, kMaxY, z * 16 + 27};
            const int reach = structures->maxReach();
            for (int sz = z - reach; sz <= z + reach; ++sz) {
                for (int sx = x - reach; sx <= x + reach; ++sx) {
                    const auto it = startsAt.find({sx, sz});
                    if (it == startsAt.end()) continue;
                    for (const auto& start : it->second) {
                        if (start->box.intersects(around)) near.push_back(start);
                    }
                }
            }
            const auto [from, to] = structures->beardify(density, x, z, minY, height, near);
            return worldgen::OverworldGenerator::Heights{from, to};
        });
    }

    // The terrain with the carvers only, as flat arrays.
    struct Terrain {
        std::vector<Block> blocks;  // ((y - kMinY) * 16 + z) * 16 + x
        std::array<std::int16_t, 256> oceanFloor{}, worldSurface{};
        std::vector<worldgen::BiomeId> biomes;
    };
    std::map<std::pair<int, int>, Terrain> terrain;
    const worldgen::Underground carversOnly(registry, seed, false);
    carversOnly.attach(generator);
    std::array<Block, kSectionVolume> decoded{};
    for (int cz = cz0 - 8; cz < cz0 + 8; ++cz) {
        for (int cx = cx0 - 8; cx < cx0 + 8; ++cx) {
            worldgen::ChunkExtras extras;
            const std::shared_ptr<Chunk> chunk = generator.generate(cx, cz, extras);
            Terrain& t = terrain[{cx, cz}];
            t.blocks.assign(static_cast<std::size_t>(kWorldHeight) * 256, Block::Air);
            for (int sy = 0; sy < kSectionCount; ++sy) {
                const SectionPtr& s = chunk->sections[static_cast<std::size_t>(sy)];
                if (!s) continue;
                s->decode(decoded.data());
                std::copy(decoded.begin(), decoded.end(), t.blocks.begin() + static_cast<std::ptrdiff_t>(sy) * kSectionVolume);
            }
            std::copy(extras.heightmaps.oceanFloor.begin(), extras.heightmaps.oceanFloor.end(), t.oceanFloor.begin());
            std::copy(extras.heightmaps.worldSurface.begin(), extras.heightmaps.worldSurface.end(), t.worldSurface.begin());
            for (const std::uint8_t id : extras.biomes.ids) {
                if (std::find(t.biomes.begin(), t.biomes.end(), id) == t.biomes.end()) t.biomes.push_back(id);
            }
        }
    }
    generator.setChunkStage(nullptr);
    generator.setCarver(nullptr);
    generator.setDensityAdjust(nullptr);

    // One run per chunk.
    std::map<std::pair<int, int>, std::vector<DecorationRegion::Write>> runs;
    DecorationRegion region;
    const auto biomeAt = [&](int x, int y, int z) { return generator.biomeAt(x, y, z); };
    for (int cz = cz0 - 7; cz < cz0 + 7; ++cz) {
        for (int cx = cx0 - 7; cx < cx0 + 7; ++cx) {
            std::array<const Block*, 9> blocks{};
            std::array<const std::int16_t*, 9> floors{}, surfaces{};
            std::vector<worldgen::BiomeId> nearby;
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const Terrain& t = terrain.at({cx + dx, cz + dz});
                    blocks[static_cast<std::size_t>((dx + 1) + 3 * (dz + 1))] = t.blocks.data();
                    floors[static_cast<std::size_t>((dx + 1) + 3 * (dz + 1))] = t.oceanFloor.data();
                    surfaces[static_cast<std::size_t>((dx + 1) + 3 * (dz + 1))] = t.worldSurface.data();
                    for (const worldgen::BiomeId b : t.biomes) {
                        if (std::find(nearby.begin(), nearby.end(), b) == nearby.end()) nearby.push_back(b);
                    }
                }
            }
            region.load(cx, cz, blocks, surfaces, floors);
            std::vector<std::shared_ptr<const StructureStart>> reaching;
            if (structures) {
                const BoundingBox chunkBox{cx * 16, kMinY, cz * 16, cx * 16 + 15, kMaxY - 1, cz * 16 + 15};
                const int reach = structures->maxReach();
                for (int sz = cz - reach; sz <= cz + reach; ++sz) {
                    for (int sx = cx - reach; sx <= cx + reach; ++sx) {
                        for (const auto& start : startsAt[{sx, sz}]) {
                            if (start->box.intersects(chunkBox)) reaching.push_back(start);
                        }
                    }
                }
            }
            features->decorate(region, seed, nearby, biomeAt, [&](int step, WorldgenRandom& random, std::int64_t decorationSeed) {
                if (!structures) return;
                const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)> placeFeature = [&](const std::string& name, WorldgenRandom& r, int x, int y, int z) {
                    return features->placeNamed(name, region, r, x, y, z, biomeAt);
                };
                structures->placeStep(step, region, random, decorationSeed, reaching, biomeAt, placeFeature);
            });
            runs[{cx, cz}] = region.writes();
        }
    }

    // Each chunk in the middle: the old ore table, and the terrain plus the 9 runs' writes; both against the game.
    const worldgen::Underground withOldOres(registry, seed, true);
    withOldOres.attach(generator);
    Tally oldOres, newOres;
    int plantLogs = 0, plantBases = 0;  // FALCON_CMP_TREES: logs of the game that are a plant in Falcon; those with a log of Falcon's on top
    for (int cz = cz0 - 6; cz < cz0 + 6; ++cz) {
        for (int cx = cx0 - 6; cx < cx0 + 6; ++cx) {
            const auto nbt = regions.chunk(cx, cz);
            ReferenceChunk reference;
            if (!nbt || !readReferenceChunk(*nbt, registry, reference)) continue;
            std::vector<Block> merged = terrain.at({cx, cz}).blocks;
            std::vector<std::uint8_t> writers(merged.size(), 0);
            RunMerge merge(registry, *shapes);  // (as WorldPipeline::generate puts the runs together)
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) {
                    for (const DecorationRegion::Write& w : runs.at({cx + dx, cz + dz})) {
                        const int lx = w.x - cx * 16, lz = w.z - cz * 16;
                        if (lx < 0 || lx >= 16 || lz < 0 || lz >= 16) continue;
                        const std::size_t at = (static_cast<std::size_t>(w.y - kMinY) * 16 + static_cast<std::size_t>(lz)) * 16 + static_cast<std::size_t>(lx);
                        if (merge.write(merged[at], writers[at], w.block, static_cast<std::uint8_t>((dz + 1) * 3 + dx + 2), lx, w.y, lz)) merged[at] = w.block;
                    }
                }
            }
            worldgen::ChunkExtras oldExtras;
            const std::shared_ptr<Chunk> old = generator.generate(cx, cz, oldExtras);
            decorator.decorate(*old, cx, cz, oldExtras);
            // FALCON_CMP_TREES=1: each chunk's tree bases (the lowest log of a column, "x,y,z") in the game and in Falcon.
            std::map<std::pair<int, int>, std::string> gameBase, falconBase;
            for (int sy = 0; sy < kSectionCount; ++sy) {
                if (!reference.present[static_cast<std::size_t>(sy)]) continue;
                for (int i = 0; i < kSectionVolume; ++i) {
                    const int x = i & 15, z = (i >> 4) & 15, y = kMinY + sy * 16 + (i >> 8);
                    const Block game = reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)];
                    // FALCON_CMP_BOX=x0,y0,z0,x1,y1,z1: every block in that box that differs, the game's then Falcon's.
                    if (static const char* box = std::getenv("FALCON_CMP_BOX"); box != nullptr) {
                        int b[6] = {};
                        if (std::sscanf(box, "%d,%d,%d,%d,%d,%d", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) == 6) {
                            const int wx = cx * 16 + x, wz = cz * 16 + z;
                            const Block mine = merged[static_cast<std::size_t>(sy) * kSectionVolume + static_cast<std::size_t>(i)];
                            if (wx >= b[0] && wx <= b[3] && y >= b[1] && y <= b[4] && wz >= b[2] && wz <= b[5] && mine != game) {
                                std::printf("[box] %d,%d,%d game %s falcon %s\n", wx, y, wz, registry.describe(game).c_str(), registry.describe(mine).c_str());
                            }
                        }
                    }
                    if (std::getenv("FALCON_CMP_TREES")) {
                        const Block mine = merged[static_cast<std::size_t>(sy) * kSectionVolume + static_cast<std::size_t>(i)];
                        const auto isLog = [&](Block b) { const std::string& n = registry.blocks()[static_cast<std::size_t>(registry.state(b).block)].name; return n.size() > 4 && n.compare(n.size() - 4, 4, "_log") == 0; };
                        const auto note = [&](std::map<std::pair<int, int>, std::string>& m, Block b) {
                            if (isLog(b) && !m.count({x, z})) m[{x, z}] = std::to_string(cx * 16 + x) + "," + std::to_string(y) + "," + std::to_string(cz * 16 + z) + ":" + registry.blocks()[static_cast<std::size_t>(registry.state(b).block)].name;
                        };
                        if (isLog(game) && !registry.isAir(mine) && shapes->shape(mine).empty() && !registry.state(mine).has(kStateLiquid) && !registry.state(mine).has(kStateWater)) {
                            ++plantLogs;
                            const int above = sy * kSectionVolume + i + 256;
                            const bool base = above < static_cast<int>(merged.size()) && isLog(merged[static_cast<std::size_t>(above)]);  // (Falcon's trunk stands on it)
                            plantBases += base ? 1 : 0;
                            std::printf("[plantlog] %d,%d,%d game %s falcon %s%s\n", cx * 16 + x, y, cz * 16 + z, registry.describe(game).c_str(), registry.describe(mine).c_str(), base ? " (under a log)" : "");
                        }
                        note(gameBase, game);
                        note(falconBase, mine);
                    }
                    oldOres.add(registry, game, old->at(x, y, z), y);
                    newOres.add(registry, game, merged[static_cast<std::size_t>(sy) * kSectionVolume + static_cast<std::size_t>(i)], y);
                }
            }
            if (std::getenv("FALCON_CMP_TREES") && gameBase != falconBase) {
                std::printf("[trees] chunk %d,%d\n   game  :", cx, cz);
                for (const auto& [k, v] : gameBase) std::printf(" %s%s", v.c_str(), falconBase.count(k) && falconBase[k] == v ? "" : "*");
                std::printf("\n   falcon:");
                for (const auto& [k, v] : falconBase) std::printf(" %s%s", v.c_str(), gameBase.count(k) && gameBase[k] == v ? "" : "*");
                std::printf("\n");
            }
        }
    }
    generator.setChunkStage(nullptr);
    generator.setCarver(nullptr);
    if (std::getenv("FALCON_CMP_TREES")) std::printf("\n[compare] logs of the game that are a plant in Falcon: %d, of them under a log of Falcon's: %d\n", plantLogs, plantBases);
    report("Falcon's terrain and carvers, its OLD ore table and OLD decoration, against the game's finished chunks (the 12 x 12 in the middle)", oldOres);
    report("Falcon's terrain and carvers with the game's own FEATURES (world/features.hpp), against the game's finished chunks (the 12 x 12 in the middle)", newOres);
    // The plants and other things decoration places, block by block: where both have it, where only the game does, where only Falcon does.
    std::printf("\n   decoration blocks (old decoration | the game's features): same / only in the game / only in Falcon\n");
    static const char* const kPlants[] = {"short_grass", "tall_grass", "fern", "large_fern", "poppy", "dandelion", "oxeye_daisy", "cornflower", "azure_bluet",
                                          "allium", "lily_of_the_valley", "red_tulip", "orange_tulip", "white_tulip", "pink_tulip", "sunflower", "lilac",
                                          "rose_bush", "peony", "pumpkin", "melon", "sugar_cane", "brown_mushroom", "red_mushroom", "firefly_bush", "bush",
                                          "leaf_litter", "wildflowers", "pink_petals", "sweet_berry_bush", "dead_bush", "short_dry_grass", "tall_dry_grass",
                                          "cactus", "seagrass", "tall_seagrass", "kelp", "kelp_plant", "clay", "sand", "gravel", "lily_pad", "snow", "glow_lichen",
                                          "vine", "cocoa", "bee_nest", "podzol", "bamboo", "shelf_mushroom", "pale_moss_block", "pale_moss_carpet", "pale_hanging_moss",
                                          "creaking_heart", "red_mushroom_block", "brown_mushroom_block", "mushroom_stem", "mangrove_roots", "mangrove_propagule",
                                          // phase 4
                                          "ice", "packed_ice", "blue_ice", "snow_block", "magma_block", "mossy_cobblestone", "water", "lava", "cobweb",
                                          "spawner", "chest", "amethyst_block", "budding_amethyst", "calcite", "smooth_basalt", "pointed_dripstone",
                                          "dripstone_block", "moss_block", "moss_carpet", "azalea", "flowering_azalea", "rooted_dirt", "hanging_roots",
                                          "sculk", "sculk_vein", "sculk_sensor", "sculk_shrieker", "bone_block", "suspicious_sand", "sandstone",
                                          // structures
                                          "oak_planks", "oak_fence", "oak_log", "rail", "iron_chain", "wall_torch", "cave_air", "dark_oak_planks",
                                          "dirt_path", "hay_block", "bell", "white_bed", "glass_pane", "cobblestone_stairs", "oak_stairs", "tuff_bricks",
                                          "polished_tuff", "waxed_copper_block", "trial_spawner", "vault", "netherrack", "obsidian", "crying_obsidian",
                                          "mud_bricks", "terracotta", "suspicious_gravel", "prismarine", "sea_lantern", "dark_oak_log", "birch_planks",
                                          "white_wool", "cobblestone", "dark_oak_stairs", "stripped_dark_oak_log"};
    for (const char* plant : kPlants) {
        const auto count = [&](const Tally& t, bool falconSide) {
            std::uint64_t n = 0;
            for (const auto& [pair, d] : t.differences) n += (falconSide ? pair.second : pair.first) == plant ? d.count : 0;
            return n;
        };
        const auto same = [&](const Tally& t) { const auto it = t.matched.find(plant); return it == t.matched.end() ? std::uint64_t{0} : it->second; };
        if (same(oldOres) + count(oldOres, false) + count(oldOres, true) + same(newOres) + count(newOres, false) + count(newOres, true) == 0) continue;
        std::printf("     %-20s %8llu / %8llu / %8llu  |  %8llu / %8llu / %8llu\n", plant, static_cast<unsigned long long>(same(oldOres)),
                    static_cast<unsigned long long>(count(oldOres, false)), static_cast<unsigned long long>(count(oldOres, true)), static_cast<unsigned long long>(same(newOres)),
                    static_cast<unsigned long long>(count(newOres, false)), static_cast<unsigned long long>(count(newOres, true)));
    }
}

void compareLight(RegionFiles& regions, const BlockRegistry& registry, const fs::path& gameDataDir, const fs::path& cacheDir) {
    Level level;
    std::map<std::pair<int, int>, std::unique_ptr<ReferenceChunk>> saved;
    for (int cz = -8; cz < 8; ++cz) {
        for (int cx = -8; cx < 8; ++cx) {
            const auto nbt = regions.chunk(cx, cz);
            auto reference = std::make_unique<ReferenceChunk>();
            if (!nbt || !readReferenceChunk(*nbt, registry, *reference)) continue;
            auto chunk = std::make_shared<Chunk>();
            for (int sy = 0; sy < kSectionCount; ++sy) {
                if (!reference->present[static_cast<std::size_t>(sy)]) continue;
                SectionBuilder builder;
                builder.raw() = reference->blocks[static_cast<std::size_t>(sy)];  // (the same order: y, z, x)
                chunk->sections[static_cast<std::size_t>(sy)] = builder.build();
            }
            level.putChunk({cx, cz}, std::move(chunk));
            saved[{cx, cz}] = std::move(reference);
        }
    }
    std::string error;
    const auto outlines = BlockOutlines::loadFromGameData(gameDataDir, cacheDir, registry, error);
    for (const bool shapes : {true, false}) {
        installBlockOutlines(shapes ? outlines : nullptr);
        std::uint64_t compared[2] = {}, same[2] = {};
        std::map<std::string, std::uint64_t> causes[2];  // the block of the cell where they differ, and which way
        for (const auto& [where, reference] : saved) {
            const auto [cx, cz] = where;
            if (!saved.count({cx - 1, cz - 1}) || !saved.count({cx + 1, cz + 1}) || !saved.count({cx - 1, cz + 1}) || !saved.count({cx + 1, cz - 1})) continue;
            const auto light = computeChunkLight(snapshotLightInput(level, cx, cz));
            for (int sy = 0; sy < kSectionCount; ++sy) {
                for (int kind = 0; kind < 2; ++kind) {
                    const std::vector<std::uint8_t>& bytes = (kind == 0 ? reference->sky : reference->block)[static_cast<std::size_t>(sy)];
                    if (bytes.empty()) continue;
                    for (int i = 0; i < 4096; ++i) {
                        const int x = i & 15, z = (i >> 4) & 15, y = kMinY + sy * 16 + (i >> 8);
                        const int game = (bytes[static_cast<std::size_t>(i >> 1)] >> ((i & 1) * 4)) & 15;
                        const int ours = kind == 0 ? light->skyAt(x, y, z) : light->blockAt(x, y, z);
                        ++compared[kind];
                        if (game == ours) {
                            ++same[kind];
                            continue;
                        }
                        const Block b = reference->blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)];
                        ++causes[kind][registry.type(b).name + (ours > game ? " (Falcon brighter)" : " (Falcon darker)")];
                        static const bool list = std::getenv("FALCON_CMP_LIGHT_LIST") != nullptr;  // (each differing cell, and the brightest emitter within 15)
                        static int listed = 0;
                        if (list && shapes && kind == 1 && listed < 60) {
                            ++listed;
                            const int wx = cx * 16 + x, wz = cz * 16 + z;
                            std::string source = "?";
                            int best = 99;
                            for (int dy = -15; dy <= 15; ++dy) {
                                for (int dz = -15; dz <= 15; ++dz) {
                                    for (int dx = -15; dx <= 15; ++dx) {
                                        const int dist = std::abs(dx) + std::abs(dy) + std::abs(dz);
                                        if (dist >= best) continue;
                                        const Block e = level.block(wx + dx, y + dy, wz + dz);
                                        if (registry.state(e).emission > 0) best = dist, source = registry.type(e).name + " " + std::to_string(registry.state(e).emission) + " at " + std::to_string(dx) + "," + std::to_string(dy) + "," + std::to_string(dz);
                                    }
                                }
                            }
                            std::printf("   cell %d %d %d: game %d Falcon %d; nearest emitter %s\n", wx, y, wz, game, ours, source.c_str());
                        }
                    }
                }
            }
        }
        std::printf("\n== Falcon's light on the game's own blocks, %s block shapes\n", shapes ? "with" : "WITHOUT");
        for (int kind = 0; kind < 2; ++kind) {
            std::printf("   %s light: %llu cells, same: %llu (%.3f %%)\n", kind == 0 ? "sky" : "block", static_cast<unsigned long long>(compared[kind]),
                        static_cast<unsigned long long>(same[kind]), 100.0 * static_cast<double>(same[kind]) / static_cast<double>(std::max<std::uint64_t>(compared[kind], 1)));
            std::vector<std::pair<std::uint64_t, std::string>> top;
            for (const auto& [name, n] : causes[kind]) top.emplace_back(n, name);
            std::sort(top.rbegin(), top.rend());
            for (std::size_t k = 0; k < top.size() && k < 10; ++k) std::printf("     %-48s %llu\n", top[k].second.c_str(), static_cast<unsigned long long>(top[k].first));
        }
    }
    installBlockOutlines(outlines);
}

// FALCON_CMP_WORLD: every chunk of a world made by tools/worldgen_truth/world.py, in the three dimensions, against the game's path:
// the chunks stopped at the "terrain" status with Falcon's terrain, the finished ones with Falcon's finished ones.
// FALCON_CMP_WORLD=<dimension>: that one alone ("ns:path": a data pack's noise dimension).
int compareWorld(const fs::path& gameDataDir, const fs::path& cacheDir, const fs::path& worldDir, const BlockRegistry& registry, std::int64_t seed) {
    const std::string only = std::getenv("FALCON_CMP_WORLD");
    std::vector<std::string> dimensions = {"overworld", "the_nether", "the_end"};
    if (only.find(':') != std::string::npos) dimensions = {only};
    for (const std::string& dimension : dimensions) {
        if (only != "1" && only != dimension) continue;
        const std::size_t colon = dimension.find(':');
        const std::string ns = colon == std::string::npos ? "minecraft" : dimension.substr(0, colon), path = dimension.substr(colon + 1);
        std::string error;
        worldgen::GeneratorOptions options;
        if (dimension == "overworld") {
            if (!worldgen::loadWorldPreset(gameDataDir, worldgen::worldPresetFor(TerrainStyle::Hills), options, error)) return 1;
        } else if (colon != std::string::npos) {
            if (!worldgen::applyPackDimension(gameDataDir / "data" / "minecraft", dimension, options, error)) {
                std::printf("[compare] %s: %s\n", dimension.c_str(), error.c_str());
                return 1;
            }
        } else {
            options.noiseSettings = dimension == "the_nether" ? "minecraft:nether" : "minecraft:end";
            options.biomePreset = "minecraft:" + (dimension == "the_nether" ? std::string("nether") : dimension);
            if (!worldgen::applyPackDimension(gameDataDir / "data" / "minecraft", dimension, options, error)) return 1;
        }
        const auto generator = worldgen::OverworldGenerator::create(gameDataDir, registry, seed, error, options);
        if (!generator) {
            std::printf("[compare] %s generator: %s\n", dimension.c_str(), error.c_str());
            return 1;
        }
        const auto pipeline = WorldPipeline::create(*generator, registry, gameDataDir, cacheDir, seed, error);
        if (!pipeline) {
            std::printf("[compare] %s pipeline: %s\n", dimension.c_str(), error.c_str());
            return 1;
        }
        RegionFiles regions(worldDir / "dimensions" / ns / path / "region");
        for (const char* status : {"minecraft:terrain", "minecraft:features", "minecraft:full"}) {
            Tally tally;
            std::map<std::string, std::array<std::uint64_t, 2>> byBiome;  // compared, different
            std::map<std::string, int> unknown, statesOff;
            std::map<std::string, std::array<std::uint64_t, 3>> byBlock;  // FALCON_CMP_BLOCKS=1: how many the game has, Falcon has, and both have in one place
            const bool blocks = std::getenv("FALCON_CMP_BLOCKS") != nullptr;
            int chunks = 0, exact = 0, biomeCells = 0, biomesOff = 0, biomeTies = 0;
            int cells = std::getenv("FALCON_CMP_CELLS") != nullptr ? std::atoi(std::getenv("FALCON_CMP_CELLS")) : 0;
            const bool states = std::getenv("FALCON_CMP_STATES") != nullptr;  // (the whole states of those cells, not only their blocks)
            for (const auto& [cx, cz] : regions.all()) {
                ReferenceChunk reference;
                const auto nbt = regions.chunk(cx, cz);
                if (!nbt || !readReferenceChunk(*nbt, registry, reference, status)) continue;
                worldgen::ChunkExtras extras;
                const std::shared_ptr<const Chunk> made = std::string(status) == "minecraft:full" ? pipeline->generate(cx, cz, extras)
                                                          : std::string(status) == "minecraft:features" ? pipeline->featuresAlone(cx, cz) : pipeline->terrain(cx, cz);
                for (const auto& [text, n] : reference.unknown) unknown[text] += n;
                const std::uint64_t before = tally.compared - tally.same;
                for (int sy = 0; sy < kSectionCount; ++sy) {
                    if (!reference.present[static_cast<std::size_t>(sy)]) continue;
                    for (int i = 0; i < 4096; ++i) {
                        const int x = i & 15, z = (i >> 4) & 15, y = kMinY + sy * 16 + (i >> 8);
                        const Block game = reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)], mine = made->at(x, y, z);
                        const std::uint64_t same = tally.same;
                        tally.add(registry, game, mine, y);
                        if (blocks) {
                            ++byBlock[registry.type(game).name][0];
                            ++byBlock[registry.type(mine).name][1];
                            byBlock[registry.type(game).name][2] += tally.same != same ? 1 : 0;
                        }
                        auto& biome = byBiome[std::string(generator->biomeNameAt(cx * 16 + x, y, cz * 16 + z))];
                        ++biome[0];
                        if (states ? game == mine : tally.same != same) continue;  // (tally: blocks, whatever their state)
                        if (states) ++statesOff[registry.type(game).name];
                        ++biome[1];
                        if (cells-- > 0) {  // (FALCON_CMP_CELLS=<n>: the first n cells that differ)
                            std::printf("[cell] %s %d %d %d  %s -> %s\n", status, cx * 16 + x, y, cz * 16 + z, states ? registry.describe(game).c_str() : registry.type(game).name.c_str(), states ? registry.describe(mine).c_str() : registry.type(mine).name.c_str());
                            if (states) std::printf("[at] %s\n", std::string(generator->biomeNameAt(cx * 16 + x, y, cz * 16 + z)).c_str());
                        }
                    }
                }
                ++chunks;
                if (tally.compared - tally.same == before) ++exact;
                // FALCON_CMP_BIOMES=1: the biome of every block, which the features ask for.
                static const bool blockBiomes = std::getenv("FALCON_CMP_BIOMES") != nullptr;
                for (const NbtTag& s : nbt->get("sections")->items) {
                    const NbtTag* stored = blockBiomes ? s.get("biomes") : nullptr;
                    const NbtTag* palette = stored == nullptr ? nullptr : stored->get("palette");
                    if (palette == nullptr || palette->items.empty()) continue;
                    const NbtTag* data = stored->get("data");
                    int bits = 0;
                    while ((std::size_t{1} << bits) < palette->items.size()) ++bits;
                    for (int i = 0; i < 4096; ++i) {
                        std::size_t id = 0;
                        if (bits > 0 && data != nullptr) id = static_cast<std::size_t>(static_cast<std::uint64_t>(data->numbers[static_cast<std::size_t>(i / (64 / bits))]) >> (i % (64 / bits) * bits)) & ((std::size_t{1} << bits) - 1);
                        const int x = cx * 16 + (i & 15), z = cz * 16 + ((i >> 4) & 15), y = static_cast<int>(s.getInt("Y")) * 16 + (i >> 8);
                        const std::string mine(generator->biomeNameAt(x, y, z));
                        if (static int shown = 0; palette->items[id].text != mine && ++shown <= 200) std::printf("[block biome] %d %d %d  %s -> %s\n", x, y, z, palette->items[id].text.c_str(), mine.c_str());
                    }
                }
                // The biomes the terrain is made with, a cell of 4 x 4 x 4 each.
                for (const NbtTag& s : nbt->get("sections")->items) {
                    const NbtTag* stored = s.get("noise_biomes");
                    const NbtTag* palette = stored == nullptr ? nullptr : stored->get("palette");
                    if (palette == nullptr || palette->items.empty()) continue;
                    const NbtTag* data = stored->get("data");
                    int bits = 0;
                    while ((std::size_t{1} << bits) < palette->items.size()) ++bits;
                    for (int i = 0; i < 64; ++i) {
                        std::size_t id = 0;
                        if (bits > 0 && data != nullptr) id = static_cast<std::size_t>(static_cast<std::uint64_t>(data->numbers[static_cast<std::size_t>(i / (64 / bits))]) >> (i % (64 / bits) * bits)) & ((std::size_t{1} << bits) - 1);
                        const int qx = cx * 4 + (i & 3), qz = cz * 4 + ((i >> 2) & 3), qy = static_cast<int>(s.getInt("Y")) * 4 + (i >> 4);
                        const std::string& game = palette->items[id].text;
                        const std::string mine(generator->biomes().name(generator->biomeSource().noiseBiome(qx, qy, qz)));
                        ++biomeCells;
                        if (game == mine) continue;
                        // (two entries of the game's list as near as each other: it keeps the one it gave last, whatever cell that was for)
                        const worldgen::BiomeSource& source = generator->biomeSource();
                        const auto climate = source.sampleClimate(source.threadContext(), qx, qy, qz);
                        std::map<std::string, std::int64_t> best;
                        for (std::size_t p = 0; p < source.parameters().points.size(); ++p) {
                            const std::int64_t d = worldgen::climate::fitness(source.parameters().points[p], climate);
                            const auto [it, first] = best.emplace(std::string(generator->biomes().name(source.parameters().biomes[p])), d);
                            if (!first) it->second = std::min(it->second, d);
                        }
                        if (best[game] == best[mine]) {
                            ++biomeTies;
                            continue;
                        }
                        if (++biomesOff <= 20) std::printf("[biome] cell %d %d %d  %s -> %s (fitness %lld, %lld; t %lld h %lld c %lld e %lld d %lld w %lld)\n", qx * 4, qy * 4, qz * 4, game.c_str(), mine.c_str(), static_cast<long long>(best[game]), static_cast<long long>(best[mine]), static_cast<long long>(climate.temperature), static_cast<long long>(climate.humidity), static_cast<long long>(climate.continentalness), static_cast<long long>(climate.erosion), static_cast<long long>(climate.depth), static_cast<long long>(climate.weirdness));
                    }
                }
            }
            if (chunks == 0) continue;
            std::printf("[compare] biome cells: %d of %d differ, and %d more are ties\n", biomesOff, biomeCells, biomeTies);
            std::printf("\n[compare] %s, %s: %d chunks, %d of them without a difference\n", dimension.c_str(), status, chunks, exact);
            for (const auto& [text, n] : unknown) std::printf("   not in Falcon's registry: %s (x%d)\n", text.c_str(), n);
            for (const auto& [block, n] : statesOff) std::printf("   state off: %s (x%d)\n", block.c_str(), n);
            report((dimension + " " + status).c_str(), tally);
            for (const auto& [name, n] : byBlock) std::printf("[block] %-28s game %8llu  falcon %8llu  both %8llu\n", name.c_str(), static_cast<unsigned long long>(n[0]), static_cast<unsigned long long>(n[1]), static_cast<unsigned long long>(n[2]));
            for (const auto& [biome, n] : byBiome) std::printf("     %-32s %10llu of %llu differ\n", biome.c_str(), static_cast<unsigned long long>(n[1]), static_cast<unsigned long long>(n[0]));
        }
    }
    return 0;
}

int runReferenceCompare(const ResourceManager& resources, const fs::path& gameDataDir, const fs::path& cacheDir, const fs::path& worldDir) {
    std::string error;
    auto registry = BlockRegistry::loadFromGameData(gameDataDir, cacheDir, error);
    if (!registry) {
        std::printf("[compare] cannot read the block data: %s\n", error.c_str());
        return 1;
    }
    installBlockRegistry(registry);
    (void)resources;
    auto info = readLevelInfo(worldDir);
    if (!info) {
        std::printf("[compare] %s has no readable level.dat\n", worldDir.string().c_str());
        return 1;
    }
    if (const char* seed = std::getenv("FALCON_CMP_SEED")) info->seed = std::strtoll(seed, nullptr, 10);  // another seed (a probe)
    std::printf("[compare] world %s, seed %lld\n", worldDir.string().c_str(), static_cast<long long>(info->seed));

    datapacks::use(gameDataDir, worldDataPacks(worldDir));  // (the world's own data packs, as the game that made it had them)
    if (std::getenv("FALCON_CMP_WORLD") != nullptr) return compareWorld(gameDataDir, cacheDir, worldDir, *registry, info->seed);

    worldgen::GeneratorOptions options;
    if (!worldgen::loadWorldPreset(gameDataDir, worldgen::worldPresetFor(TerrainStyle::Hills), options, error)) {
        std::printf("[compare] world preset: %s\n", error.c_str());
        return 1;
    }
    auto generator = worldgen::OverworldGenerator::create(gameDataDir, *registry, info->seed, error, options);
    if (!generator) {
        std::printf("[compare] generator: %s\n", error.c_str());
        return 1;
    }
    // FALCON_CMP_DUMP=x0,y0,z0,x1,y1,z1: the blocks the game's path makes in that box (a probe of one seed: FALCON_CMP_SEED), one letter
    // each, with a key; layer by layer.
    if (const char* dump = std::getenv("FALCON_CMP_DUMP")) {
        int b[6] = {};
        if (std::sscanf(dump, "%d,%d,%d,%d,%d,%d", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return 1;
        std::string pipelineError;
        const auto pipeline = WorldPipeline::create(*generator, *registry, gameDataDir, cacheDir, info->seed, pipelineError);
        if (!pipeline) {
            std::printf("[dump] %s\n", pipelineError.c_str());
            return 1;
        }
        std::map<std::pair<int, int>, std::shared_ptr<Chunk>> chunks;
        const auto at = [&](int x, int y, int z) {
            auto& c = chunks[{x >> 4, z >> 4}];
            if (!c) {
                worldgen::ChunkExtras extras;
                c = pipeline->generate(x >> 4, z >> 4, extras);
            }
            return c->at(x & 15, y, z & 15);
        };
        std::map<std::string, char> key;
        const std::string letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        for (int y = b[1]; y <= b[4]; ++y) {
            std::printf("[dump] y %d (x %d..%d across, z %d..%d down)\n", y, b[0], b[3], b[2], b[5]);
            for (int z = b[2]; z <= b[5]; ++z) {
                std::string row;
                for (int x = b[0]; x <= b[3]; ++x) {
                    const Block bl = at(x, y, z);
                    const std::string n = registry->isAir(bl) ? std::string("air") : registry->type(bl).name;
                    if (n == "air") {
                        row += '.';
                        continue;
                    }
                    if (!key.count(n)) key[n] = letters[key.size() % letters.size()];
                    row += key[n];
                }
                std::printf("[dump] %s\n", row.c_str());
            }
        }
        for (const auto& [n, c] : key) std::printf("[key] %c %s\n", c, n.c_str());
        return 0;
    }
    Decorator decorator(*generator, *registry, info->seed);
    const worldgen::Underground underground(*registry, info->seed);  // the carvers and the ore blobs (the chunk stage the game itself runs)
    const worldgen::Underground carversAlone(*registry, info->seed, false);  // the carvers only (what the game's own path runs)

    // The spawns.
    const auto ours = generator->findSpawn();
    std::printf("[compare] Falcon's spawn: %.1f %.1f %.1f\n", ours.x, ours.y, ours.z);
    {
        std::ifstream in(worldDir / "level.dat", std::ios::binary);
        const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (const auto root = parseNbt(bytes)) {
            if (const NbtTag* data = root->get("Data")) {
                for (const auto& [name, tag] : data->fields) {
                    if (name.find("pawn") == std::string::npos) continue;
                    std::printf("[compare] the game's level.dat %s:", name.c_str());
                    if (tag.type == NbtTag::Type::Compound) {
                        for (const auto& [k, v] : tag.fields) {
                            if (v.type == NbtTag::Type::IntArray) {
                                std::printf(" %s=[", k.c_str());
                                for (const std::int64_t n : v.numbers) std::printf("%lld ", static_cast<long long>(n));
                                std::printf("]");
                            } else if (v.isNumber()) {
                                std::printf(" %s=%lld", k.c_str(), static_cast<long long>(v.integer));
                            } else if (!v.text.empty()) {
                                std::printf(" %s=%s", k.c_str(), v.text.c_str());
                            }
                        }
                    } else if (tag.isNumber()) {
                        std::printf(" %lld", static_cast<long long>(tag.integer));
                    }
                    std::printf("\n");
                }
            }
        }
    }

    // (26.x keeps each dimension in its own folder.)
    fs::path regionDir = worldDir / "dimensions" / "minecraft" / "overworld" / "region";
    if (!fs::exists(regionDir)) regionDir = worldDir / "region";
    RegionFiles regions(regionDir);
    if (std::getenv("FALCON_DUMP_NBT") != nullptr) {  // (what the files really contain: to find fields the layout moved)
        const auto dump = [&](const auto& self, const NbtTag& tag, const std::string& name, int depth, int maxDepth) -> void {
            std::string line(static_cast<std::size_t>(depth) * 2, ' ');
            line += name + " : type " + std::to_string(static_cast<int>(tag.type));
            if (tag.isInteger()) line += " = " + std::to_string(tag.integer);
            else if (tag.type == NbtTag::Type::String) line += " = " + tag.text;
            else if (tag.type == NbtTag::Type::List) line += " [" + std::to_string(tag.items.size()) + " items]";
            else if (tag.type == NbtTag::Type::LongArray || tag.type == NbtTag::Type::IntArray || tag.type == NbtTag::Type::ByteArray) line += " [" + std::to_string(tag.numbers.size()) + " numbers]";
            std::printf("%s\n", line.c_str());
            if (depth >= maxDepth) return;
            for (const auto& [k, v] : tag.fields) self(self, v, k, depth + 1, maxDepth);
            if (!tag.items.empty()) self(self, tag.items[0], "[0]", depth + 1, maxDepth);
        };
        if (const auto nbt = regions.chunk(0, 0)) dump(dump, *nbt, "chunk(0,0)", 0, 5);
        if (const auto nbt = regions.chunk(0, 0)) {
            if (const NbtTag* sections = nbt->get("sections")) {
                for (const NbtTag& s : sections->items) {
                    const NbtTag* st = s.get("block_states");
                    const NbtTag* pal = st != nullptr ? st->get("palette") : nullptr;
                    if (pal == nullptr) continue;
                    std::printf("[dump] section Y=%d palette:", static_cast<int>(s.getInt("Y")));
                    for (const NbtTag& e : pal->items) {
                        if (e.type == NbtTag::Type::String) { std::printf(" '%s'", e.text.c_str()); continue; }
                        std::printf(" {");
                        for (const auto& [k, v] : e.fields) std::printf("%s:%s%s ", k.c_str(), v.type == NbtTag::Type::String ? v.text.c_str() : "<tag>", "");
                        std::printf("}");
                    }
                    std::printf("\n");
                }
            }
        }
        std::ifstream in(worldDir / "level.dat", std::ios::binary);
        const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (const auto root = parseNbt(bytes)) dump(dump, *root, "level.dat", 0, 3);
    }
    Tally base, carvedTally, decorated;
    // The carvers alone: only the cells where the game and Falcon disagree on open (air, water, lava) against solid, or on which fluid,
    // and whether Falcon's carvers made that cell open (it was solid before them).
    Tally carverCells;
    std::uint64_t carvedBoth = 0, carvedOnlyFalcon = 0, openOnlyGame = 0;
    const auto open = [&](Block b) { return registry->isAir(b) || registry->state(b).has(kStateLiquid); };
    int chunks = 0, missing = 0;
    // The natural surface: the highest solid block that is not a tree or a plant, per column. Caves that open to the sky change it, the
    // shape of the terrain does not, so this says whether the terrain itself is the game's.
    std::uint64_t columns = 0, sameTop = 0, within1 = 0, within3 = 0;
    std::map<int, std::uint64_t> topDelta;
    const auto naturalSolid = [&](Block b) {
        if (registry->isAir(b) || !registry->state(b).has(kStateFullCollision)) return false;
        const std::string& n = registry->type(b).name;
        return n.find("leaves") == std::string::npos && n.find("_log") == std::string::npos && n.find("_wood") == std::string::npos;
    };
    std::map<int, std::uint64_t> topDifferences;  // by section: blocks different, for a feel of where
    std::map<std::string, int> allUnknown;        // states of the game that Falcon could not read, with how often
    for (int cz = -8; cz < 8; ++cz) {
        for (int cx = -8; cx < 8; ++cx) {
            const auto nbt = regions.chunk(cx, cz);
            ReferenceChunk reference;
            if (!nbt || !readReferenceChunk(*nbt, *registry, reference)) {
                ++missing;
                continue;
            }
            worldgen::ChunkExtras extras;
            std::shared_ptr<Chunk> plain = generator->generate(cx, cz, extras);
            worldgen::ChunkExtras carvedExtras;
            underground.attach(*generator);
            std::shared_ptr<Chunk> carved = generator->generate(cx, cz, carvedExtras);
            generator->setChunkStage(nullptr);
            generator->setCarver(nullptr);
            carversAlone.attach(*generator);
            worldgen::ChunkExtras aloneExtras;
            std::shared_ptr<Chunk> alone = generator->generate(cx, cz, aloneExtras);
            generator->setChunkStage(nullptr);
            generator->setCarver(nullptr);
            auto withFeatures = std::make_shared<Chunk>(*carved);
            decorator.decorate(*withFeatures, cx, cz, carvedExtras);
            ++chunks;
            for (const auto& [text, n] : reference.unknown) allUnknown[text] += n;
            if (std::getenv("FALCON_DUMP_TOPS") != nullptr && cx == 0 && cz == 0) {
                std::printf("[compare] chunk 0,0 natural surface: Falcon top / game's top per column (rows z, columns x)\n");
                for (int z = 0; z < 16; ++z) {
                    for (int x = 0; x < 16; ++x) {
                        int vTop = kMinY - 1, fTop = kMinY - 1;
                        for (int y = kMaxY - 1; y >= kMinY && (vTop < kMinY || fTop < kMinY); --y) {
                            const int sy = (y - kMinY) >> 4;
                            const int i = ((y - kMinY) & 15) * 256 + z * 16 + x;
                            if (vTop < kMinY && reference.present[static_cast<std::size_t>(sy)] && naturalSolid(reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)])) vTop = y;
                            if (fTop < kMinY && naturalSolid(plain->at(x, y, z))) fTop = y;
                        }
                        std::printf(" %3d/%-3d", fTop, vTop);
                    }
                    std::printf("\n");
                }
            }
            for (int z = 0; z < 16; ++z) {
                for (int x = 0; x < 16; ++x) {
                    int vTop = kMinY - 1, fTop = kMinY - 1;
                    for (int y = kMaxY - 1; y >= kMinY && (vTop < kMinY || fTop < kMinY); --y) {
                        const int sy = (y - kMinY) >> 4;
                        const int i = ((y - kMinY) & 15) * 256 + z * 16 + x;
                        if (vTop < kMinY && reference.present[static_cast<std::size_t>(sy)] && naturalSolid(reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)])) vTop = y;
                        if (fTop < kMinY && naturalSolid(plain->at(x, y, z))) fTop = y;
                    }
                    ++columns;
                    const int d = std::abs(vTop - fTop);
                    if (d == 0) ++sameTop;
                    if (d <= 1) ++within1;
                    if (d <= 3) ++within3;
                    ++topDelta[std::min(d, 20)];
                }
            }
            for (int sy = 0; sy < kSectionCount; ++sy) {
                if (!reference.present[static_cast<std::size_t>(sy)]) continue;
                for (int i = 0; i < 4096; ++i) {
                    const int x = i & 15, z = (i >> 4) & 15, y = kMinY + sy * 16 + (i >> 8);
                    const Block v = reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)];
                    base.add(*registry, v, plain->at(x, y, z), y);
                    carvedTally.add(*registry, v, carved->at(x, y, z), y);
                    decorated.add(*registry, v, withFeatures->at(x, y, z), y);
                    const Block a = alone->at(x, y, z);
                    const bool falconCarved = !open(plain->at(x, y, z)) && open(a);
                    if (falconCarved && open(v)) ++carvedBoth;
                    if (falconCarved && !open(v)) ++carvedOnlyFalcon;
                    if (!falconCarved && open(v) && !open(a)) ++openOnlyGame;
                    if (open(v) != open(a) || (open(v) && open(a) && registry->isAir(v) != registry->isAir(a))) carverCells.add(*registry, v, a, y);
                }
            }
        }
    }
    std::printf("[compare] %d chunks compared (%d of the 16 x 16 around the origin were not in the region files)\n", chunks, missing);
    if (!allUnknown.empty()) {
        std::printf("[compare] block states of the game that Falcon's registry could not read (%zu kinds), counted as air:\n", allUnknown.size());
        int shown = 0;
        for (const auto& [text, n] : allUnknown) {
            if (++shown > 12) break;
            std::printf("     %s  (x%d)\n", text.c_str(), n);
        }
    }
    report("Falcon's generator alone (terrain, aquifers, surface, ore veins) against the game's finished chunks", base);
    report("Falcon's generator plus its carvers and ore blobs against the game's finished chunks", carvedTally);
    report("Falcon's generator, carvers, ore blobs and its own decoration against the game's finished chunks", decorated);
    std::printf("\n== The carvers alone (Falcon's terrain and carvers, no ores or features): open (air, water, lava) against solid\n");
    std::printf("   carved by Falcon and open in the game: %llu   carved by Falcon, solid in the game: %llu   open in the game, solid in Falcon: %llu\n",
                static_cast<unsigned long long>(carvedBoth), static_cast<unsigned long long>(carvedOnlyFalcon), static_cast<unsigned long long>(openOnlyGame));
    report("The cells where they disagree on open against solid (or on air against a fluid)", carverCells);
    std::printf("\n== The natural surface (highest solid block that is not a tree or a plant), %llu columns\n", static_cast<unsigned long long>(columns));
    std::printf("   same height: %llu (%.2f %%)   within 1: %.2f %%   within 3: %.2f %%\n", static_cast<unsigned long long>(sameTop), 100.0 * static_cast<double>(sameTop) / static_cast<double>(std::max<std::uint64_t>(columns, 1)),
                100.0 * static_cast<double>(within1) / static_cast<double>(std::max<std::uint64_t>(columns, 1)), 100.0 * static_cast<double>(within3) / static_cast<double>(std::max<std::uint64_t>(columns, 1)));
    std::printf("   by how many blocks they differ:");
    for (const auto& [d, n] : topDelta) std::printf("  %d%s:%llu", d, d == 20 ? "+" : "", static_cast<unsigned long long>(n));
    std::printf("\n");
    if (std::getenv("FALCON_CMP_FIND")) {  // a chunk of each biome whose 17 x 17 chunks around the game saved
        std::map<std::string, std::pair<int, int>> found;
        const int range = std::getenv("FALCON_CMP_RANGE") ? std::atoi(std::getenv("FALCON_CMP_RANGE")) : 120;  // chunks from 0, 0
        for (int cz = -range; cz < range; cz += 4) {
            for (int cx = -range; cx < range; cx += 4) {
                const bool loose = std::string(std::getenv("FALCON_CMP_FIND")) == "2";  // 2: any saved chunk
                if (loose ? !regions.has(cx, cz) : (!regions.has(cx - 8, cz - 8) || !regions.has(cx + 8, cz + 8) || !regions.has(cx - 8, cz + 8) || !regions.has(cx + 8, cz - 8))) continue;
                const std::string& name = generator->biomes().name(generator->biomeAt(cx * 16 + 8, 64, cz * 16 + 8));
                if (!found.count(name)) found[name] = {cx, cz};
            }
        }
        for (const auto& [name, at] : found) std::printf("[biome] %-32s %d,%d\n", name.c_str(), at.first, at.second);
        return 0;
    }
    if (std::getenv("FALCON_CMP_STRUCTURES")) {  // every structure start the game saved, and Falcon's starts in the same chunks
        // FALCON_CMP_NETHER: the Nether's starts instead
        // FALCON_CMP_END: the End's starts round 0, 0 (the world has no End to compare with: a count and the pieces of the first)
        const bool nether = std::getenv("FALCON_CMP_NETHER") != nullptr, end = std::getenv("FALCON_CMP_END") != nullptr;
        if (nether || end) {
            worldgen::GeneratorOptions netherOptions;
            netherOptions.noiseSettings = nether ? "minecraft:nether" : "minecraft:end";
            netherOptions.biomePreset = nether ? "minecraft:nether" : "minecraft:the_end";
            generator = worldgen::OverworldGenerator::create(gameDataDir, *registry, info->seed, error, netherOptions);
            if (!generator) {
                std::printf("[compare] nether generator: %s\n", error.c_str());
                return 1;
            }
        }
        RegionFiles netherRegions(worldDir / "dimensions" / "minecraft" / "the_nether" / "region");
        RegionFiles& startRegions = nether ? netherRegions : regions;
        if (end && std::getenv("FALCON_CMP_DIM_BLOCKS")) {  // the End through the game's path (no End saved to compare with: the pillars and a count)
            std::string pipelineError;
            const auto pipeline = WorldPipeline::create(*generator, *registry, gameDataDir, cacheDir, info->seed, pipelineError);
            if (!pipeline) {
                std::printf("[compare] end pipeline: %s\n", pipelineError.c_str());
                return 1;
            }
            // A world that has been to the End: every saved End chunk (FALCON_CMP_AT / FALCON_CMP_DIM_RANGE, default round 0, 0, 8) against
            // the game's path, by biome. (The player's own changes there - the dragon fight, the crystals - count as differences.)
            RegionFiles endRegions(worldDir / "dimensions" / "minecraft" / "the_end" / "region");
            {
                int ax = 0, az = 0;
                if (const char* at = std::getenv("FALCON_CMP_AT")) (void)std::sscanf(at, "%d,%d", &ax, &az);
                const int range = std::getenv("FALCON_CMP_DIM_RANGE") ? std::atoi(std::getenv("FALCON_CMP_DIM_RANGE")) : 8;
                Tally ours;
                std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> byBiome;  // same, compared
                int chunks = 0;
                std::array<Block, kSectionVolume> a{};
                for (int cz = az - range; cz < az + range; ++cz) {
                    for (int cx = ax - range; cx < ax + range; ++cx) {
                        const auto nbt = endRegions.chunk(cx, cz);
                        ReferenceChunk reference;
                        if (!nbt || !readReferenceChunk(*nbt, *registry, reference)) continue;
                        worldgen::ChunkExtras extras;
                        const auto made = pipeline->generate(cx, cz, extras);
                        auto& tally = byBiome[std::string(generator->biomeNameAt(cx * 16 + 8, 64, cz * 16 + 8))];
                        for (int sy = 0; sy < kSectionCount; ++sy) {
                            if (!reference.present[static_cast<std::size_t>(sy)]) continue;
                            if (made->sections[static_cast<std::size_t>(sy)]) made->sections[static_cast<std::size_t>(sy)]->decode(a.data());
                            else a.fill(Block::Air);
                            for (int i = 0; i < kSectionVolume; ++i) {
                                const Block game = reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)];
                                const std::uint64_t before = ours.same;
                                ours.add(*registry, game, a[static_cast<std::size_t>(i)], kMinY + sy * 16 + (i >> 8));
                                tally.first += ours.same - before;
                                ++tally.second;
                            }
                        }
                        ++chunks;
                    }
                }
                if (chunks > 0) {
                    std::printf("[compare] %d End chunks compared\n", chunks);
                    report("The End: the game's path", ours);
                    for (const auto& [biome, t] : byBiome) std::printf("     %-32s %.3f %% of %llu\n", biome.c_str(), 100.0 * static_cast<double>(t.first) / static_cast<double>(std::max<std::uint64_t>(t.second, 1)),
                                                                        static_cast<unsigned long long>(t.second));
                    return 0;
                }
            }
            const auto blockAt = [&](const Chunk& c, int x, int y, int z) { return c.at(x & 15, y, z & 15); };
            const auto nameOf = [&](Block b) { return registry->isAir(b) ? std::string("air") : registry->type(b).name; };
            for (const EndSpike& s : endSpikes(info->seed)) {
                worldgen::ChunkExtras extras;
                const auto c = pipeline->generate(s.centerX >> 4, s.centerZ >> 4, extras);
                std::printf("[end] pillar %4d %4d r %d h %3d%s: top %s, above %s, middle %s\n", s.centerX, s.centerZ, s.radius, s.height, s.guarded ? " caged" : "",
                            nameOf(blockAt(*c, s.centerX, s.height, s.centerZ)).c_str(), nameOf(blockAt(*c, s.centerX, s.height + 1, s.centerZ)).c_str(),
                            nameOf(blockAt(*c, s.centerX, s.height - 10, s.centerZ)).c_str());
            }
            std::map<std::string, std::uint64_t> outer;
            for (int cz = -8; cz < 8; ++cz) {
                for (int cx = 62; cx < 78; ++cx) {  // (x 992 to 1247: the outer islands)
                    worldgen::ChunkExtras extras;
                    const auto c = pipeline->generate(cx, cz, extras);
                    for (int y = 0; y < 256; ++y) {
                        for (int z = 0; z < 16; ++z) {
                            for (int x = 0; x < 16; ++x) {
                                const std::string n = nameOf(c->at(x, y, z));
                                if (n != "air") ++outer[n];
                            }
                        }
                    }
                }
            }
            for (const auto& [n, count] : outer) std::printf("[end] outer %-20s %llu\n", n.c_str(), static_cast<unsigned long long>(count));
            return 0;
        }
        if (nether && std::getenv("FALCON_CMP_DIM_BLOCKS")) {  // the Nether's blocks through the game's own path, and through the old one
            auto carver = std::make_shared<const worldgen::Underground>(*registry, info->seed, false);
            carver->attach(*generator, carver);
            const NetherDecorator old(*generator, *registry, info->seed, 1);
            std::string pipelineError;
            const auto pipeline = WorldPipeline::create(*generator, *registry, gameDataDir, cacheDir, info->seed, pipelineError);
            if (!pipeline) {
                std::printf("[compare] nether pipeline: %s\n", pipelineError.c_str());
                return 1;
            }
            Tally ours, before;
            std::map<std::string, std::array<std::uint64_t, 3>> counts;  // by block: same / only in the game / only in Falcon (the new path)
            std::map<std::string, std::pair<std::uint64_t, std::uint64_t>> byBiome;  // (the new path) same, compared
            int chunks = 0;
            std::array<Block, kSectionVolume> a{}, b{};
            int ax = 0, az = 0;  // FALCON_CMP_AT=cx,cz and FALCON_CMP_DIM_RANGE=r: the chunks compared (round 0, 0, 8 each way by default)
            if (const char* at = std::getenv("FALCON_CMP_AT")) (void)std::sscanf(at, "%d,%d", &ax, &az);
            const int range = std::getenv("FALCON_CMP_DIM_RANGE") ? std::atoi(std::getenv("FALCON_CMP_DIM_RANGE")) : 8;
            for (int cz = az - range; cz < az + range; ++cz) {
                for (int cx = ax - range; cx < ax + range; ++cx) {
                    const auto nbt = netherRegions.chunk(cx, cz);
                    ReferenceChunk reference;
                    if (!nbt || !readReferenceChunk(*nbt, *registry, reference)) continue;
                    worldgen::ChunkExtras newExtras, oldExtras;
                    const auto made = pipeline->generate(cx, cz, newExtras);
                    const auto oldChunk = generator->generate(cx, cz, oldExtras);
                    old.decorate(*oldChunk, cx, cz, oldExtras);
                    auto& biomeTally = byBiome[std::string(generator->biomeNameAt(cx * 16 + 8, 64, cz * 16 + 8))];
                    for (int sy = 0; sy < kSectionCount; ++sy) {
                        if (!reference.present[static_cast<std::size_t>(sy)]) continue;
                        const auto decode = [](const SectionPtr& s, std::array<Block, kSectionVolume>& out) {
                            if (s) s->decode(out.data());
                            else out.fill(Block::Air);
                        };
                        decode(made->sections[static_cast<std::size_t>(sy)], a);
                        decode(oldChunk->sections[static_cast<std::size_t>(sy)], b);
                        for (int i = 0; i < kSectionVolume; ++i) {
                            const int y = kMinY + sy * 16 + (i >> 8);
                            const Block game = reference.blocks[static_cast<std::size_t>(sy)][static_cast<std::size_t>(i)];
                            const std::uint64_t sameBefore = ours.same;
                            ours.add(*registry, game, a[static_cast<std::size_t>(i)], y);
                            biomeTally.first += ours.same - sameBefore;
                            ++biomeTally.second;
                            before.add(*registry, game, b[static_cast<std::size_t>(i)], y);
                            const auto name = [&](Block x) { return registry->isAir(x) ? std::string("air") : registry->type(x).name; };
                            const std::string g = name(game), f = name(a[static_cast<std::size_t>(i)]);
                            if (g == f) ++counts[g][0];
                            else {
                                ++counts[g][1];
                                ++counts[f][2];
                            }
                        }
                    }
                    ++chunks;
                }
            }
            std::printf("[compare] %d Nether chunks compared\n", chunks);
            report("The Nether: the old path (terrain, the carver, NetherDecorator)", before);
            report("The Nether: the game's path now (terrain, the carver, the game's features and structures)", ours);
            std::printf("\n   by biome (each chunk's middle, the new path):\n");
            for (const auto& [biome, t] : byBiome) std::printf("     %-32s %.3f %% of %llu\n", biome.c_str(), 100.0 * static_cast<double>(t.first) / static_cast<double>(std::max<std::uint64_t>(t.second, 1)),
                                                                static_cast<unsigned long long>(t.second));
            std::printf("\n   feature blocks (the new path): same / only in the game / only in Falcon\n");
            for (const char* n : {"glowstone", "ancient_debris", "nether_quartz_ore", "nether_gold_ore", "magma_block", "basalt", "blackstone", "lava", "fire",
                                  "soul_fire", "crimson_stem", "warped_stem", "nether_wart_block", "warped_wart_block", "shroomlight", "crimson_roots",
                                  "warped_roots", "nether_sprouts", "crimson_fungus", "warped_fungus", "weeping_vines", "weeping_vines_plant",
                                  "twisting_vines", "twisting_vines_plant", "brown_mushroom", "red_mushroom", "gravel", "soul_sand", "nether_bricks"}) {
                const auto& c = counts[n];
                std::printf("     %-24s %8llu / %8llu / %8llu\n", n, static_cast<unsigned long long>(c[0]), static_cast<unsigned long long>(c[1]), static_cast<unsigned long long>(c[2]));
            }
            return 0;
        }
        const BlockTags structureTags(gameDataDir / "data" / "minecraft" / "tags" / "block", *registry);
        const auto structures = loadStructures(gameDataDir, cacheDir, *registry, structureTags, *generator, info->seed);
        GeneratorStructureContext structureContext(*generator);
        structureContext.minY = generator->router().settings().minY;
        structureContext.maxY = structureContext.minY + generator->router().settings().height;
        structureContext.seaLevel = generator->seaLevel();
        if ((nether || end) && std::getenv("FALCON_CMP_FEATURE_LIST")) {  // the dimension's placed features this build cannot run
            std::string featureError;
            const auto shapes = CollisionShapes::loadFromGameData(gameDataDir, cacheDir, *registry, featureError);
            const auto support = BlockSupport::loadFromGameData(gameDataDir, *registry, featureError);
            const std::vector<worldgen::BiomeId> possible = generator->biomeSource().possibleBiomes();
            FeatureDimension dimension;
            dimension.levelMinY = generator->router().settings().minY;
            dimension.genMinY = generator->router().settings().fullMinY;
            dimension.genHeight = generator->router().settings().fullHeight;
            dimension.levelHeight = 256;
            dimension.seaLevel = generator->seaLevel();
            const auto features = shapes && support ? FeatureSet::load(gameDataDir, generator->biomes(), possible, *registry, structureTags, *shapes, *support, featureError, structures.get(), dimension) : nullptr;
            if (!features) {
                std::printf("[features] %s\n", featureError.c_str());
                return 1;
            }
            std::printf("[features] %zu placed features, %zu run\n", features->featureCount(), features->runnableCount());
            for (const std::string& n : features->notRunnable()) std::printf("[features] not run: %s\n", n.c_str());
            return 0;
        }
        // FALCON_CMP_LIST=r: the starts within r chunks of 0, 0 in any dimension (the End: 160)
        const char* list = std::getenv("FALCON_CMP_LIST");
        if (structures && (end || list != nullptr)) {
            const int r = list != nullptr ? std::atoi(list) : 160;
            std::map<std::string, int> count;
            bool first = true;
            for (int cz = -r; cz < r; ++cz) {
                for (int cx = -r; cx < r; ++cx) {
                    for (const auto& start : structures->createStarts(cx, cz, structureContext)) {
                        ++count[structures->structureName(start->structure)];
                        std::printf("[end] %d,%d %s pieces %zu\n", cx, cz, structures->structureName(start->structure).c_str(), start->pieces.size());
                        for (const auto& p : start->pieces) {
                            if (!first) break;
                            const auto& b = p->box;
                            std::printf("[ec] %s %d %d %d %d %d %d\n", p->id(), b.minX, b.minY, b.minZ, b.maxX, b.maxY, b.maxZ);
                        }
                        first = false;
                    }
                }
            }
            for (const auto& [name, n] : count) std::printf("[end] %s %d\n", name.c_str(), n);
            return 0;
        }
        if (structures && std::getenv("FALCON_CMP_STRONGHOLDS")) {  // the first strongholds, piece by piece (no saved one to compare with)
            const auto rings = structures->ringChunks("minecraft:strongholds", structureContext);
            for (std::size_t i = 0; i < rings.size(); ++i) {
                std::printf("[ring] %zu %d %d\n", i, rings[i].first, rings[i].second);
                int nearX = 0, nearZ = 0;  // FALCON_CMP_NEAR=cx,cz: the rings within 12 chunks of that one instead of the first three
                const bool nearGiven = std::getenv("FALCON_CMP_NEAR") && std::sscanf(std::getenv("FALCON_CMP_NEAR"), "%d,%d", &nearX, &nearZ) == 2;
                if (nearGiven ? std::abs(rings[i].first - nearX) > 12 || std::abs(rings[i].second - nearZ) > 12 : i >= 3) continue;
                for (const auto& start : structures->createStarts(rings[i].first, rings[i].second, structureContext)) {
                    for (const auto& p : start->pieces) {
                        const auto& b = p->box;
                        std::printf("[sh] %d %d %s %d %d %d %d %d %d\n", rings[i].first, rings[i].second, p->id(), b.minX, b.minY, b.minZ, b.maxX, b.maxY, b.maxZ);
                    }
                }
            }
        }
        std::map<std::string, std::array<int, 4>> byType;  // same, only in the game, only in Falcon, same but other pieces
        const auto describe = [](const std::string& id, std::size_t pieces, const std::array<long long, 6>& bb) {
            char text[256];
            std::snprintf(text, sizeof(text), "%s pieces %zu [%lld %lld %lld %lld %lld %lld]", id.c_str(), pieces, bb[0], bb[1], bb[2], bb[3], bb[4], bb[5]);
            return std::string(text);
        };
        const int range = std::getenv("FALCON_CMP_RANGE") ? std::atoi(std::getenv("FALCON_CMP_RANGE")) : 160;  // chunks from 0, 0
        for (int cz = -range; cz < range; ++cz) {
            for (int cx = -range; cx < range; ++cx) {
                if (!startRegions.has(cx, cz)) continue;
                const auto nbt = startRegions.chunk(cx, cz);
                const NbtTag* saved = nbt ? nbt->get("structures") : nullptr;
                const NbtTag* starts = saved != nullptr ? saved->get("starts") : nullptr;
                std::vector<std::string> game, ours;
                if (structures) {
                    for (const auto& start : structures->createStarts(cx, cz, structureContext)) {
                        const auto& b = start->pieces[0]->box;
                        ours.push_back(describe(structures->structureName(start->structure), start->pieces.size(), {b.minX, b.minY, b.minZ, b.maxX, b.maxY, b.maxZ}));
                    }
                }
                if (starts != nullptr) {
                    for (const auto& [name, start] : starts->fields) {
                        if (start.getString("id") == "INVALID") continue;  // (26.4 keeps a start under its structure's name, with no id of its own)
                        const NbtTag* pieces = start.get("Children");
                        std::array<long long, 6> bb{};
                        if (pieces != nullptr && !pieces->items.empty()) {
                            if (const NbtTag* b = pieces->items[0].get("BB"); b != nullptr && b->numbers.size() == 6) {
                                for (int i = 0; i < 6; ++i) bb[static_cast<std::size_t>(i)] = b->numbers[static_cast<std::size_t>(i)];
                            }
                        }
                        game.push_back(describe(name, pieces != nullptr ? pieces->items.size() : 0, bb));
                    }
                }
                // (the game saves template pieces that settle on the terrain at the height they settled on: x and z decide)
                const auto noY = [](const std::string& d) {
                    const std::size_t open = d.find('[');
                    long long v[6] = {};
                    if (open == std::string::npos || std::sscanf(d.c_str() + open, "[%lld %lld %lld %lld %lld %lld]", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return d;
                    return d.substr(0, open) + std::to_string(v[0]) + " " + std::to_string(v[2]) + " " + std::to_string(v[3]) + " " + std::to_string(v[5]);
                };
                for (const std::string& g : game) {
                    const std::string type = g.substr(0, g.find(' '));
                    bool same = std::find(ours.begin(), ours.end(), g) != ours.end();
                    for (const std::string& o : ours) same = same || noY(o) == noY(g);
                    if (same) {
                        ++byType[type][0];
                        continue;
                    }
                    bool sameType = false;
                    for (const std::string& o : ours) sameType = sameType || o.substr(0, o.find(' ')) == type;
                    ++byType[type][sameType ? 3 : 1];
                    std::printf("[start] %d,%d game   %s\n", cx, cz, g.c_str());
                    for (const std::string& o : ours) {
                        if (o.substr(0, o.find(' ')) == type) std::printf("[start] %d,%d falcon %s\n", cx, cz, o.c_str());
                    }
                }
                for (const std::string& o : ours) {
                    const std::string type = o.substr(0, o.find(' '));
                    bool inGame = false;
                    for (const std::string& g : game) inGame = inGame || g.substr(0, g.find(' ')) == type;
                    if (!inGame) {
                        ++byType[type][2];
                        std::printf("[start] %d,%d only falcon %s\n", cx, cz, o.c_str());
                    }
                }
            }
        }
        std::printf("\n== Structure starts in the chunks the game saved: same / only in the game / only in Falcon / same chunk, other pieces\n");
        for (const auto& [type, n] : byType) std::printf("   %-40s %5d %5d %5d %5d\n", type.c_str(), n[0], n[1], n[2], n[3]);
        return 0;
    }
    compareOres(regions, *registry, *generator, info->seed, gameDataDir, cacheDir, decorator);
    compareLight(regions, *registry, gameDataDir, cacheDir);
    return 0;
}

}  // namespace falcon
