// A probe for docs/world-exchange.md, not a feature of the game: it shows that each step of moving a world between the game and Firecrest
// works, and what it weighs. It reads the player's own game data (as the client does) and never writes into a world it reads.
//
//   falcon_world_exchange measure <game world> [overworld|the_nether|the_end [an export of it, before the game opened it]]
//       every finished chunk of a world the game made, against what Firecrest generates there: how many blocks would be edits
//   falcon_world_exchange compare <game world> <game world> [an export]
//       the finished chunks of two worlds, block for block
//   falcon_world_exchange check <game world>
//       the finished chunks as the client reads them, against this tool's own reading, in all three dimensions
//   falcon_world_exchange import <game world> <saves folder> <name>
//       a Firecrest world from it: the seed, the differing blocks as edits, chests and signs, the player
//   falcon_world_exchange patch <game world> <firecrest world> <new game world>
//       the way back for an imported world: a copy of the game's own, with only the changed blocks put into its chunks
//   falcon_world_exchange export <firecrest world> <new game world> [player uuid]
//       a game world from a Firecrest one: only the changed chunks are written, the game makes the rest from the seed
//
// ponytail: the Overworld's chunks, chests and signs, a few fields of mobs and the player. The plan lists what a feature needs besides.
#include "falcon/assets/asset_locator.hpp"
#include "falcon/assets/nbt.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/game_world.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/new_world.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/underground.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <functional>
#include <vector>

// (stb_image's zlib reader, which the core library holds)
extern "C" char* stbi_zlib_decode_malloc(const char* buffer, int len, int* outlen);
extern "C" void stbi_image_free(void* what);

namespace {

using namespace falcon;
namespace fs = std::filesystem;
using Type = NbtTag::Type;

std::vector<unsigned char> readAll(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
void writeAll(const fs::path& file, const std::vector<unsigned char>& bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream(file, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

NbtTag num(Type type, std::int64_t v) { return NbtTag::ofInteger(type, v); }
NbtTag i32(std::int64_t v) { return num(Type::Int, v); }
NbtTag str(std::string v) { return NbtTag::ofString(std::move(v)); }
NbtTag real(Type type, double v) {
    NbtTag t;
    t.type = type;
    t.real = v;
    return t;
}
NbtTag array(Type type, std::vector<std::int64_t> v) {
    NbtTag t;
    t.type = type;
    t.numbers = std::move(v);
    return t;
}
NbtTag doubles(double x, double y, double z) { return NbtTag::ofList({real(Type::Double, x), real(Type::Double, y), real(Type::Double, z)}); }
NbtTag floats(float a, float b) { return NbtTag::ofList({real(Type::Float, a), real(Type::Float, b)}); }
std::string named(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }

// ---- reading region files ----------------------------------------------------------------------------------------------------

double g_parseMs = 0;  // unpacking and parsing the chunks read
int g_parsed = 0, g_sameBytes = 0;  // ... and those that write back byte for byte

// Every chunk of one dimension's folder `kind` ("region", "entities"), a file at a time.
void forEachChunk(const fs::path& dir, const std::function<void(const NbtTag&)>& visit) {
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (entry.path().extension() != ".mca") continue;
        const std::vector<unsigned char> file = readAll(entry.path());
        if (file.size() < 8192) continue;
        const auto be = [&](std::size_t at) {
            return (static_cast<std::uint32_t>(file[at]) << 24) | (static_cast<std::uint32_t>(file[at + 1]) << 16) | (static_cast<std::uint32_t>(file[at + 2]) << 8) | file[at + 3];
        };
        for (std::size_t i = 0; i < 1024; ++i) {
            const std::size_t offset = static_cast<std::size_t>(be(i * 4) >> 8) * 4096;
            if (offset == 0 || offset + 5 > file.size()) continue;
            const std::uint32_t length = be(offset);
            if (length < 1 || offset + 4 + length > file.size()) continue;
            const unsigned compression = file[offset + 4];
            const unsigned char* data = file.data() + offset + 5;
            const auto p0 = std::chrono::steady_clock::now();
            std::vector<unsigned char> raw;
            if (compression == 2) {
                int out = 0;
                char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(data), static_cast<int>(length - 1), &out);
                if (inflated == nullptr) continue;
                raw.assign(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + out);
                stbi_image_free(inflated);
            } else if (compression == 1) {
                if (auto un = gunzip(data, length - 1)) raw = std::move(*un);
            } else if (compression == 3) {
                raw.assign(data, data + length - 1);
            } else {
                std::printf("a chunk is compressed with method %u: not read\n", compression);  // (4: LZ4; 127: a custom one)
                continue;
            }
            const auto root = parseNbt(raw);
            g_parseMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - p0).count();
            ++g_parsed;
            if (root) g_sameBytes += serializeNbt(*root) == raw, visit(*root);
        }
    }
}

std::string stateText(const NbtTag& e) {
    if (e.type == Type::String) return e.text;
    std::string out = e.getString("id", e.getString(""));
    if (const NbtTag* props = e.get("properties"); props != nullptr && !props->fields.empty()) {
        out += '[';
        for (const auto& [k, v] : props->fields) out += k + "=" + v.text + ",";
        out.back() = ']';
    }
    return out;
}

// The blocks of a saved chunk: (index within the chunk's column, state text), section by section. False if it is not finished.
bool savedBlocks(const NbtTag& chunk, const BlockRegistry& registry, std::vector<Block>& out, std::vector<bool>& present, std::map<std::string, int>& unknown) {
    const std::string status = chunk.getString("status", chunk.getString("Status"));
    const NbtTag* sections = chunk.get("sections");
    if (status != "minecraft:full" || sections == nullptr) return false;
    out.assign(static_cast<std::size_t>(kSectionCount) * 4096, Block::Air);
    present.assign(kSectionCount, false);
    for (const NbtTag& s : sections->items) {
        const int sy = static_cast<int>(s.getInt("Y")) - kMinY / 16;
        const NbtTag* states = s.get("block_states");
        if (sy < 0 || sy >= kSectionCount || states == nullptr) continue;
        const NbtTag* palette = states->get("palette");
        if (palette == nullptr || palette->items.empty()) continue;
        std::vector<Block> ids;
        for (const NbtTag& e : palette->items) {
            const auto parsed = registry.parse(stateText(e));
            if (!parsed) ++unknown[stateText(e)];
            ids.push_back(parsed.value_or(Block::Air));
        }
        present[static_cast<std::size_t>(sy)] = true;
        const NbtTag* data = states->get("data");
        int bits = 4;
        while ((1u << bits) < ids.size()) ++bits;
        const int perLong = 64 / bits;
        for (int i = 0; i < 4096; ++i) {
            std::size_t value = 0;
            if (ids.size() > 1 && data != nullptr && static_cast<std::size_t>(i / perLong) < data->numbers.size())
                value = static_cast<std::size_t>((static_cast<std::uint64_t>(data->numbers[static_cast<std::size_t>(i / perLong)]) >> (i % perLong * bits)) & ((1ull << bits) - 1));
            out[static_cast<std::size_t>(sy) * 4096 + static_cast<std::size_t>(i)] = value < ids.size() ? ids[value] : Block::Air;
        }
    }
    return true;
}

// ---- Firecrest's generation --------------------------------------------------------------------------------------------------

struct Game {
    std::shared_ptr<const BlockRegistry> registry;
    fs::path root, cache;
    std::unique_ptr<worldgen::OverworldGenerator> generator;
    std::shared_ptr<WorldPipeline> pipeline;
    bool neighbours = true;  // (LevelInfo::neighbours of the world it is for)

    bool load() {
        const auto assets = locateAssets(std::nullopt);
        if (!assets.location) return std::fputs("the game's assets were not found (FALCON_ASSETS_DIR)\n", stderr), false;
        root = assets.location->root.parent_path();
        cache = fs::temp_directory_path() / "falcon_world_exchange";
        std::string error;
        registry = BlockRegistry::loadFromGameData(root, cache, error);
        if (!registry) return std::fprintf(stderr, "block registry: %s\n", error.c_str()), false;
        installBlockRegistry(registry);
        const auto items = ItemRegistry::loadFromGameData(root, cache, registry.get(), error);  // (chests and the inventory)
        if (!items) return std::fprintf(stderr, "item registry: %s\n", error.c_str()), false;
        installItemRegistry(items);
        return true;
    }
    bool dimension(const std::string& name, std::int64_t seed) {
        std::string error;
        worldgen::GeneratorOptions options;
        if (name == "overworld") {
            if (!worldgen::loadWorldPreset(root, worldgen::worldPresetFor(TerrainStyle::Hills), options, error)) return std::fprintf(stderr, "%s\n", error.c_str()), false;
        } else {
            options.noiseSettings = name == "the_nether" ? "minecraft:nether" : "minecraft:end";
            options.biomePreset = name == "the_nether" ? "minecraft:nether" : "minecraft:the_end";
        }
        generator = worldgen::OverworldGenerator::create(root, *registry, seed, error, options);
        if (!generator) return std::fprintf(stderr, "generator: %s\n", error.c_str()), false;
        pipeline = WorldPipeline::create(*generator, *registry, root, cache, seed, error, neighbours);
        if (!pipeline) return std::fprintf(stderr, "pipeline: %s\n", error.c_str()), false;
        return true;
    }
};

// ---- game -> Firecrest ---------------------------------------------------------------------------------------------------------

struct Diff {
    int chunks = 0, unfinished = 0, visited = 0;
    std::uint64_t blocks = 0, ofVisited = 0, onlyProperties = 0;
    std::vector<int> perChunk;
    std::map<std::string, std::uint64_t> kinds;  // "game block -> Firecrest's"
    std::map<std::string, int> unknown;
    std::set<std::pair<int, int>> written;  // chunks an export wrote: counted apart, and those beside them
    std::uint64_t groups[3][2] = {};        // written, beside a written one, the rest: {chunks, blocks that differ}
    double generateMs = 0, readMs = 0;
};

// Every finished chunk of the dimension's region files against the same chunk generated here; each cell that differs goes into `edits`.
void diffDimension(Game& game, const fs::path& dimensionDir, WorldEdits& edits, Diff& d, const std::function<void(const NbtTag&)>& alsoChunk) {
    std::vector<Block> saved;
    std::vector<bool> present;
    forEachChunk(dimensionDir / "region", [&](const NbtTag& chunk) {
        const auto r0 = std::chrono::steady_clock::now();
        if (!savedBlocks(chunk, *game.registry, saved, present, d.unknown)) {
            ++d.unfinished;
            return;
        }
        d.readMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - r0).count();
        const int cx = static_cast<int>(chunk.getInt("xPos")), cz = static_cast<int>(chunk.getInt("zPos"));
        const bool visited = chunk.getInt("InhabitedTime") > 0;
        worldgen::ChunkExtras extras;
        const auto t0 = std::chrono::steady_clock::now();
        const std::shared_ptr<const Chunk> mine = game.pipeline->generate(cx, cz, extras);
        d.generateMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        int here = 0;
        for (int sy = 0; sy < kSectionCount; ++sy) {
            if (!present[static_cast<std::size_t>(sy)]) continue;
            for (int i = 0; i < 4096; ++i) {
                const int x = i & 15, z = (i >> 4) & 15, y = kMinY + sy * 16 + (i >> 8);
                const Block theirs = saved[static_cast<std::size_t>(sy) * 4096 + static_cast<std::size_t>(i)], ours = mine->at(x, y, z);
                if (theirs == ours || (game.registry->isAir(theirs) && game.registry->isAir(ours) && game.registry->type(theirs).name == game.registry->type(ours).name)) continue;
                ++here;
                edits.set(cx * 16 + x, y, cz * 16 + z, theirs);
                if (game.registry->type(theirs).name == game.registry->type(ours).name) ++d.onlyProperties;
                else ++d.kinds[game.registry->type(theirs).name + " -> " + game.registry->type(ours).name];
            }
        }
        ++d.chunks;
        d.blocks += static_cast<std::uint64_t>(here);
        if (visited) ++d.visited, d.ofVisited += static_cast<std::uint64_t>(here);
        d.perChunk.push_back(here);
        int group = d.written.count({cx, cz}) ? 0 : 2;
        for (int dz = -1; dz <= 1 && group == 2; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
                if (d.written.count({cx + dx, cz + dz})) group = 1;
        ++d.groups[group][0];
        d.groups[group][1] += static_cast<std::uint64_t>(here);
        alsoChunk(chunk);
    });
}

std::int64_t seedOf(const fs::path& world) {
    const auto info = readLevelInfo(world);
    if (!info) std::fprintf(stderr, "%s: no readable level.dat\n", world.string().c_str());
    return info ? info->seed : 0;
}

int measure(Game& game, const fs::path& world, const std::string& dimension, const fs::path& exported) {
    const std::int64_t seed = seedOf(world);
    if (!game.dimension(dimension, seed)) return 1;
    WorldEdits edits;
    Diff d;
    if (!exported.empty())
        forEachChunk(exported / "dimensions" / "minecraft" / dimension / "region", [&](const NbtTag& c) { d.written.insert({static_cast<int>(c.getInt("xPos")), static_cast<int>(c.getInt("zPos"))}); });
    g_parseMs = 0, g_parsed = 0, g_sameBytes = 0;
    const auto t0 = std::chrono::steady_clock::now();
    diffDimension(game, world / "dimensions" / "minecraft" / dimension, edits, d, [](const NbtTag&) {});
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (d.chunks == 0) return std::puts("no finished chunks"), 1;
    std::sort(d.perChunk.begin(), d.perChunk.end());
    const auto same = static_cast<std::size_t>(std::count(d.perChunk.begin(), d.perChunk.end(), 0));
    const std::size_t before = heapBytes();
    const auto held = std::make_unique<WorldEdits>(edits);  // (a copy, to weigh what the edits alone take in memory)
    const std::size_t memory = heapBytes() - before;
    const NbtTag nbt = edits.toNbt(*game.registry);
    const std::size_t bytes = gzipStored(serializeNbt(nbt)).size();
    std::printf("%s, seed %lld: %d finished chunks (%d unfinished skipped, %d with InhabitedTime > 0)\n", dimension.c_str(), static_cast<long long>(seed), d.chunks, d.unfinished, d.visited);
    std::printf("  blocks that differ: %llu of %llu (%.3f %%), %llu of them in their properties only\n", static_cast<unsigned long long>(d.blocks), static_cast<unsigned long long>(d.chunks) * 98304ull,
                100.0 * static_cast<double>(d.blocks) / (static_cast<double>(d.chunks) * 98304.0), static_cast<unsigned long long>(d.onlyProperties));
    std::printf("  per chunk: %zu the same, median %d, 90 %% at most %d, most %d, mean %.1f\n", same, d.perChunk[d.perChunk.size() / 2], d.perChunk[d.perChunk.size() * 9 / 10], d.perChunk.back(),
                static_cast<double>(d.blocks) / d.chunks);
    std::printf("  in falcon_save.dat: %zu bytes (%.1f a chunk, %.1f a block)\n", bytes, static_cast<double>(bytes) / d.chunks, d.blocks ? static_cast<double>(bytes) / static_cast<double>(d.blocks) : 0.0);
    std::printf("  in memory, loaded: %zu KB (%.0f bytes a block)\n", memory / 1024, d.blocks ? static_cast<double>(memory) / static_cast<double>(d.blocks) : 0.0);
    std::printf("  only the chunks a player has been near: %llu blocks, %.1f a chunk\n", static_cast<unsigned long long>(d.ofVisited), d.visited ? static_cast<double>(d.ofVisited) / d.visited : 0.0);
    std::printf("  reading: %.2f ms a chunk record unpacked and parsed, %.2f ms more to take a finished one's blocks out\n", g_parseMs / g_parsed, d.readMs / d.chunks);
    std::printf("  written back from the parsed form byte for byte: %d of %d chunk records\n", g_sameBytes, g_parsed);
    std::printf("  time: %.1f s, %.1f ms a chunk of it generating (one thread)\n", seconds, d.generateMs / d.chunks);
    std::vector<std::pair<std::uint64_t, std::string>> rows;
    for (const auto& [k, n] : d.kinds) rows.emplace_back(n, k);
    std::sort(rows.rbegin(), rows.rend());
    for (std::size_t i = 0; i < std::min<std::size_t>(rows.size(), 12); ++i) std::printf("    %8llu  %s\n", static_cast<unsigned long long>(rows[i].first), rows[i].second.c_str());
    const char* const groups[] = {"written by the export", "beside a written one", "the rest"};
    for (int g = 0; g < 3 && !d.written.empty(); ++g)
        std::printf("  %s: %llu chunks, %.1f blocks differ a chunk\n", groups[g], static_cast<unsigned long long>(d.groups[g][0]), d.groups[g][0] ? static_cast<double>(d.groups[g][1]) / static_cast<double>(d.groups[g][0]) : 0.0);
    for (const auto& [k, n] : d.unknown) std::printf("  not a block Firecrest knows: %s (%d palettes)\n", k.c_str(), n);
    return 0;
}

// What the client reads through GameChunks against this file's own reading of the same chunks, block for block and biome for biome.
int check(Game& game, const fs::path& world) {
    int wrong = 0;
    for (const char* dimension : {"overworld", "the_nether", "the_end"}) {
        if (!game.dimension(dimension, seedOf(world))) return 1;
        const std::vector<std::string> names = worldgen::biomeNamesOf(game.generator->biomes());
        const fs::path dir = world / "dimensions" / "minecraft" / dimension;
        GameChunks chunks(dir, *game.registry, names);
        std::vector<Block> saved;
        std::vector<bool> present;
        std::map<std::string, int> unknown;
        int same = 0, differ = 0, unfinished = 0, entities = 0;
        std::uint64_t biomes = 0, otherBiomes = 0;
        double ms = 0, makeMs = 0;
        forEachChunk(dir / "region", [&](const NbtTag& c) {
            const int cx = static_cast<int>(c.getInt("xPos")), cz = static_cast<int>(c.getInt("zPos"));
            std::vector<NbtTag> held;
            const auto t0 = std::chrono::steady_clock::now();
            const auto mine = chunks.read(cx, cz, held);
            const auto t1 = std::chrono::steady_clock::now();
            if (!savedBlocks(c, *game.registry, saved, present, unknown)) return void(mine ? ++differ : ++unfinished);
            if (!mine) return void(++differ);
            ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
            if ((same + differ) % 8 == 0) {
                worldgen::ChunkExtras extras;
                (void)game.pipeline->generate(cx, cz, extras);
                makeMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t1).count() * 8;
            }
            entities += static_cast<int>(held.size());
            bool equal = true;
            for (std::size_t i = 0; i < saved.size() && equal; ++i)
                equal = mine->at(static_cast<int>(i & 15), kMinY + static_cast<int>(i >> 8), static_cast<int>(i >> 4 & 15)) == saved[i];
            ++(equal ? same : differ);
            for (const NbtTag& s : c.get("sections")->items) {
                const int y0 = static_cast<int>(s.getInt("Y")) * 16;
                const NbtTag* own = s.get("biomes");
                if (own == nullptr || y0 < kMinY || y0 > kMaxY) continue;
                const NbtTag *palette = own->get("palette"), *data = own->get("data");
                unsigned bits = 1;
                while ((1u << bits) < palette->items.size()) ++bits;
                for (std::size_t q = 0; q < 64; ++q) {
                    const std::size_t qx = q & 3, qz = q >> 2 & 3, qy = q >> 4, i = (qy * 4 + 2) * 256 + (qz * 4 + 2) * 16 + qx * 4 + 2;
                    const std::size_t kind = data == nullptr ? 0 : static_cast<std::uint64_t>(data->numbers[i / (64 / bits)]) >> (i % (64 / bits) * bits) & ((1u << bits) - 1);
                    const NbtTag& e = palette->items[kind];
                    const int id = mine->biomes->ids[(qz * 4 + qx) * BiomeGrid::kQuartsY + static_cast<std::size_t>((y0 - kMinY) / 4) + qy];
                    ++biomes, otherBiomes += named(names[static_cast<std::size_t>(id)]) != (e.type == Type::String ? e.text : e.getString(""));
                }
            }
        });
        std::printf("%s: %d chunks the same, %d not, %d unfinished; %llu of %llu biome cells differ; %d block entities; %.2f ms a chunk read, %.2f generated\n", dimension, same, differ, unfinished,
                    static_cast<unsigned long long>(otherBiomes), static_cast<unsigned long long>(biomes), entities, ms / std::max(1, same + differ), makeMs / std::max(1, same + differ));
        wrong += differ + (otherBiomes != 0);
    }
    return wrong != 0;
}

int import(Game& game, const fs::path& world, const fs::path& saves, const std::string& name) {
    const std::int64_t seed = seedOf(world);
    if (!game.dimension("overworld", seed)) return 1;
    const auto level = parseNbt(readAll(world / "level.dat"));
    const NbtTag* data = level ? level->get("Data") : nullptr;
    if (data == nullptr) return 1;
    NewWorldSettings settings;
    settings.name = name;
    settings.mode = data->getInt("GameType") == 1 ? NewWorldMode::Creative : NewWorldMode::Survival;
    std::string error;
    if (!createWorldFolder(saves, name, settings, seed, data->getInt("LastPlayed"), error)) return std::fprintf(stderr, "%s\n", error.c_str()), 1;

    WorldEdits edits;
    BlockStorages storages;
    Diff d;
    int lost = 0;
    const fs::path overworld = world / "dimensions" / "minecraft" / "overworld";
    GameChunks chunks(overworld, *game.registry, {});
    diffDimension(game, overworld, edits, d, [&](const NbtTag& chunk) {
        std::vector<NbtTag> held;
        worldgen::ChunkExtras rest;  // (unopened chests: Firecrest rolls those it generates itself)
        (void)chunks.read(static_cast<int>(chunk.getInt("xPos")), static_cast<int>(chunk.getInt("zPos")), held);
        for (const NbtTag& e : held) lost += !takeOverBlockEntity(e, storages, rest);
    });
    WorldSave save = readGameSave(world, *readLevelInfo(world), {}).save;
    save.containers = storages.toNbt();
    const fs::path file = saves / name / "falcon_save.dat";
    error = writeWorldSave(file, save, edits, *game.registry);
    if (!error.empty()) return std::fprintf(stderr, "%s\n", error.c_str()), 1;
    std::printf("imported %d chunks: %llu edits in %zu chunks, %zu block entities kept, %d not, player %s, falcon_save.dat %llu bytes\n", d.chunks, static_cast<unsigned long long>(d.blocks), edits.chunkCount(),
                storages.size(), lost, save.hasPlayer ? "yes" : "no", static_cast<unsigned long long>(fs::file_size(file)));
    return 0;
}

// ---- two game worlds -------------------------------------------------------------------------------------------------------------

// The finished chunks both worlds have, block for block; with an export's world, the chunks it wrote apart from those beside them.
int compare(Game& game, const fs::path& a, const fs::path& b, const fs::path& exported) {
    const auto region = [](const fs::path& w) { return w / "dimensions" / "minecraft" / "overworld" / "region"; };
    const auto at = [](const NbtTag& c) { return std::make_pair(static_cast<int>(c.getInt("xPos")), static_cast<int>(c.getInt("zPos"))); };
    std::map<std::pair<int, int>, std::vector<Block>> first;
    std::vector<Block> blocks;
    std::vector<bool> present;
    std::map<std::string, int> unknown;
    forEachChunk(region(a), [&](const NbtTag& c) {
        if (savedBlocks(c, *game.registry, blocks, present, unknown)) first[at(c)] = blocks;
    });
    std::set<std::pair<int, int>> written;
    if (!exported.empty()) forEachChunk(region(exported), [&](const NbtTag& c) { written.insert(at(c)); });
    std::uint64_t groups[3][2] = {};
    std::map<std::string, std::uint64_t> beside;  // "first -> second" in the chunks beside a written one
    forEachChunk(region(b), [&](const NbtTag& c) {
        const auto pos = at(c);
        const auto other = first.find(pos);
        if (other == first.end() || !savedBlocks(c, *game.registry, blocks, present, unknown)) return;
        int group = written.count(pos) ? 0 : 2;
        for (int dz = -1; dz <= 1 && group == 2; ++dz)
            for (int dx = -1; dx <= 1; ++dx)
                if (written.count({pos.first + dx, pos.second + dz})) group = 1;
        ++groups[group][0];
        for (std::size_t i = 0; i < blocks.size(); ++i) {
            if (blocks[i] == other->second[i]) continue;
            ++groups[group][1];
            if (group == 1) ++beside[game.registry->type(other->second[i]).name + " -> " + game.registry->type(blocks[i]).name];
        }
    });
    const char* const names[] = {"written by the export", "beside a written one", "the rest"};
    for (int g = 0; g < 3; ++g)
        if (groups[g][0]) std::printf("  %s: %llu chunks, %.1f blocks differ a chunk\n", names[g], static_cast<unsigned long long>(groups[g][0]), static_cast<double>(groups[g][1]) / static_cast<double>(groups[g][0]));
    std::vector<std::pair<std::uint64_t, std::string>> rows;
    for (const auto& [k, n] : beside) rows.emplace_back(n, k);
    std::sort(rows.rbegin(), rows.rend());
    for (std::size_t i = 0; i < std::min<std::size_t>(rows.size(), 8); ++i) std::printf("    %8llu  %s\n", static_cast<unsigned long long>(rows[i].first), rows[i].second.c_str());
    return 0;
}

// ---- Firecrest -> game ---------------------------------------------------------------------------------------------------------

// A palette as the game writes it: names, or {id, properties} for a state with properties (a plain name among those as {"": name}).
NbtTag paletteOf(const std::vector<Block>& states, const BlockRegistry& registry) {
    bool compounds = false;
    for (const Block b : states) compounds |= !registry.type(b).properties.empty();
    std::vector<NbtTag> out;
    for (const Block b : states) {
        const auto& type = registry.type(b);
        if (!compounds) {
            out.push_back(str(named(type.name)));
        } else if (type.properties.empty()) {
            out.push_back(NbtTag::compound().put("", str(named(type.name))));
        } else {
            NbtTag props = NbtTag::compound();
            for (const auto& p : type.properties) props.put(p.name, str(std::string(registry.get(b, p.name))));
            out.push_back(NbtTag::compound().put("id", str(named(type.name))).put("properties", std::move(props)));
        }
    }
    return NbtTag::ofList(std::move(out));
}

// Packs `indices` as the game does: `bits` each, none across two longs.
NbtTag packed(const std::vector<int>& indices, int bits) {
    std::vector<std::uint64_t> words((indices.size() + static_cast<std::size_t>(64 / bits) - 1) / static_cast<std::size_t>(64 / bits));
    for (std::size_t i = 0; i < indices.size(); ++i) words[i / static_cast<std::size_t>(64 / bits)] |= static_cast<std::uint64_t>(indices[i]) << (i % static_cast<std::size_t>(64 / bits) * static_cast<std::size_t>(bits));
    return array(Type::LongArray, {words.begin(), words.end()});
}

int bitsFor(std::size_t n, int least) {
    int bits = least;
    while ((std::size_t{1} << bits) < n) ++bits;
    return bits;
}

// The chunk as the game saves it. No heightmaps and no light: the game makes both when it reads a chunk without them.
NbtTag gameChunk(int cx, int cz, const Chunk& chunk, const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::vector<NbtTag> blockEntities) {
    std::vector<NbtTag> sections;
    std::array<Block, 4096> blocks{};
    for (int sy = 0; sy < kSectionCount; ++sy) {
        for (int i = 0; i < 4096; ++i) blocks[static_cast<std::size_t>(i)] = chunk.at(i & 15, kMinY + sy * 16 + (i >> 8), (i >> 4) & 15);
        std::vector<Block> palette;
        std::map<Block, int> at;
        std::vector<int> indices(4096);
        for (std::size_t i = 0; i < 4096; ++i) {
            const auto [it, fresh] = at.emplace(blocks[i], static_cast<int>(palette.size()));
            if (fresh) palette.push_back(blocks[i]);
            indices[i] = it->second;
        }
        NbtTag states = NbtTag::compound();
        states.put("palette", paletteOf(palette, registry));
        if (palette.size() > 1) states.put("data", packed(indices, bitsFor(palette.size(), 4)));

        // 26.4 keeps a biome for every block of a finished chunk (4096), where earlier versions kept one for every 4 x 4 x 4 cell.
        std::vector<NbtTag> biomePalette;
        std::map<std::string, int> biomeAt;
        std::vector<int> biomeIndices(4096);
        for (int i = 0; i < 4096; ++i) {
            const std::string name(generator.biomeNameAt(cx * 16 + (i & 15), kMinY + sy * 16 + (i >> 8), cz * 16 + ((i >> 4) & 15)));
            const auto [it, fresh] = biomeAt.emplace(name, static_cast<int>(biomePalette.size()));
            if (fresh) biomePalette.push_back(str(named(name)));
            biomeIndices[static_cast<std::size_t>(i)] = it->second;
        }
        const std::size_t kinds = biomePalette.size();
        NbtTag biome = NbtTag::compound();
        biome.put("palette", NbtTag::ofList(std::move(biomePalette)));
        if (kinds > 1) biome.put("data", packed(biomeIndices, bitsFor(kinds, 1)));
        sections.push_back(NbtTag::compound().put("Y", num(Type::Byte, sy + kMinY / 16)).put("block_states", std::move(states)).put("biomes", std::move(biome)));
    }
    NbtTag root = NbtTag::compound();
    root.put("DataVersion", i32(kCurrentDataVersion)).put("xPos", i32(cx)).put("zPos", i32(cz)).put("yPos", i32(kMinY / 16)).put("status", str("minecraft:full"));
    root.put("sections", NbtTag::ofList(std::move(sections))).put("block_entities", NbtTag::ofList(std::move(blockEntities)));
    return root;
}

// Region files from whole chunks, stored uncompressed (compression 3: the game reads it and writes its own the next time).
void writeRegions(const fs::path& dir, const std::map<std::pair<int, int>, NbtTag>& chunks) {
    std::map<std::pair<int, int>, std::vector<unsigned char>> files;
    for (const auto& [at, chunk] : chunks) {
        std::vector<unsigned char>& file = files[{at.first >> 5, at.second >> 5}];
        if (file.empty()) file.assign(8192, 0);
        const std::vector<unsigned char> body = serializeNbt(chunk);
        const std::size_t offset = file.size(), length = body.size() + 1, sectors = (length + 4 + 4095) / 4096;
        if (sectors > 255) {
            std::printf("chunk %d,%d is too big for a region file\n", at.first, at.second);  // (the game puts such a one in c.x.z.mcc)
            continue;
        }
        const auto be = [&](std::size_t where, std::uint32_t v) {
            for (int i = 0; i < 4; ++i) file[where + static_cast<std::size_t>(i)] = static_cast<unsigned char>(v >> (24 - 8 * i));
        };
        file.resize(offset + sectors * 4096, 0);
        be(offset, static_cast<std::uint32_t>(length));
        file[offset + 4] = 3;
        std::copy(body.begin(), body.end(), file.begin() + static_cast<std::ptrdiff_t>(offset + 5));
        be(static_cast<std::size_t>((at.first & 31) + (at.second & 31) * 32) * 4, static_cast<std::uint32_t>(offset / 4096 << 8 | sectors));
    }
    for (const auto& [at, file] : files) writeAll(dir / ("r." + std::to_string(at.first) + "." + std::to_string(at.second) + ".mca"), file);
}

NbtTag gameItem(const ItemStack& stack) {
    NbtTag components = NbtTag::compound();
    for (const auto& [name, entry] : componentEntries(stack.components)) {  // (either of the two forms a stack keeps them in)
        const std::string value = componentValue(stack.components, name);
        if (auto parsed = parseSnbt(value)) components.put(named(name), std::move(*parsed));
        else std::printf("component not carried over: %s=%s\n", name.c_str(), value.c_str());
    }
    if (stack.damage != 0) components.put("minecraft:damage", i32(stack.damage));
    if (!stack.customName.empty()) components.put("minecraft:custom_name", str(stack.customName));
    NbtTag t = NbtTag::compound();
    t.put("id", str(named(stack.type().name))).put("count", i32(stack.count));
    if (!components.fields.empty()) t.put("components", std::move(components));
    return t;
}

// ---- back into the game's own chunks --------------------------------------------------------------------------------------------

NbtTag* field(NbtTag& t, const char* key) {
    for (auto& [name, value] : t.fields)
        if (name == key) return &value;
    return nullptr;
}

// Puts the blocks into the saved chunk and leaves everything else of it as it was: other blocks (unknown ones too), block entities, what the game
// keeps that Firecrest has no notion of. Returns how many blocks really changed. ponytail: blocks only; a changed chest or sign needs its block
// entity merged the same way, field by field.
int patchChunk(NbtTag& chunk, const std::vector<std::pair<std::array<int, 3>, Block>>& blocks, const BlockRegistry& registry) {
    NbtTag* sections = field(chunk, "sections");
    if (sections == nullptr) return 0;
    int changed = 0;
    for (NbtTag& s : sections->items) {
        const int y0 = static_cast<int>(s.getInt("Y")) * 16;
        NbtTag* states = field(s, "block_states");
        if (states == nullptr) continue;
        NbtTag* palette = field(*states, "palette");
        if (palette == nullptr || palette->items.empty()) continue;
        std::vector<NbtTag> entries = palette->items;
        std::vector<std::optional<Block>> known;
        for (const NbtTag& e : entries) known.push_back(registry.parse(stateText(e)));
        std::vector<int> indices;
        bool touched = false;
        for (const auto& [at, block] : blocks) {
            if (at[1] < y0 || at[1] >= y0 + 16) continue;
            if (indices.empty()) {  // (unpacked at the section's first edit)
                const NbtTag* data = states->get("data");
                const int bits = bitsFor(entries.size(), 4), perLong = 64 / bits;
                indices.assign(4096, 0);
                for (int i = 0; data != nullptr && i < 4096; ++i)
                    indices[static_cast<std::size_t>(i)] = static_cast<int>((static_cast<std::uint64_t>(data->numbers[static_cast<std::size_t>(i / perLong)]) >> (i % perLong * bits)) & ((1ull << bits) - 1));
            }
            const std::size_t i = static_cast<std::size_t>((at[1] - y0) * 256 + (at[2] & 15) * 16 + (at[0] & 15));
            if (known[static_cast<std::size_t>(indices[i])] == block) continue;
            std::size_t to = 0;
            while (to < known.size() && known[to] != block) ++to;
            if (to == known.size()) {
                NbtTag entry = paletteOf({block}, registry).items.front();
                entries.push_back(std::move(entry));
                known.emplace_back(block);
            }
            indices[i] = static_cast<int>(to);
            touched = true, ++changed;
        }
        if (!touched) continue;
        if (std::any_of(entries.begin(), entries.end(), [](const NbtTag& e) { return e.type == Type::Compound; }))  // (a list holds one kind)
            for (NbtTag& e : entries)
                if (e.type == Type::String) e = NbtTag::compound().put("", str(e.text));
        const int bits = bitsFor(entries.size(), 4);
        palette->items = std::move(entries);
        states->put("data", packed(indices, bits));
    }
    if (changed != 0) {  // the game makes both again
        std::erase_if(chunk.fields, [](const auto& f) { return f.first == "Heightmaps"; });
        chunk.put("isLightOn", NbtTag::ofBool(false));
    }
    return changed;
}

// The game's world copied, with the Firecrest save's edits put into its own chunks.
int patch(Game& game, const fs::path& world, const fs::path& firecrest, const fs::path& to) {
    if (fs::exists(to)) return std::fputs("the target exists\n", stderr), 1;
    WorldSave save;
    WorldEdits edits;
    std::string error;
    if (!readWorldSave(firecrest / "falcon_save.dat", save, edits, *game.registry, error)) return std::fprintf(stderr, "no save: %s\n", error.c_str()), 1;
    std::map<std::pair<int, int>, std::vector<std::pair<std::array<int, 3>, Block>>> byChunk;
    edits.forEachNear(0, 0, 30'000'000, [&](int x, int y, int z, Block b) { byChunk[{x >> 4, z >> 4}].push_back({{x, y, z}, b}); });
    fs::copy(world, to, fs::copy_options::recursive);
    int blocks = 0, chunks = 0, absent = static_cast<int>(byChunk.size());
    const fs::path dir = to / "dimensions" / "minecraft" / "overworld" / "region";
    for (const auto& entry : fs::directory_iterator(dir)) {
        int rx = 0, rz = 0;
        if (std::sscanf(entry.path().filename().string().c_str(), "r.%d.%d.mca", &rx, &rz) != 2) continue;
        std::vector<unsigned char> file = readAll(entry.path());
        bool wrote = false;
        for (const auto& [at, list] : byChunk) {
            if (at.first >> 5 != rx || at.second >> 5 != rz || file.size() < 8192) continue;
            const std::size_t slot = static_cast<std::size_t>((at.first & 31) + (at.second & 31) * 32) * 4;
            const std::size_t offset = static_cast<std::size_t>((file[slot] << 16) | (file[slot + 1] << 8) | file[slot + 2]) * 4096;
            if (offset == 0 || offset + 5 > file.size()) continue;
            const std::size_t length = (static_cast<std::size_t>(file[offset]) << 24) | (static_cast<std::size_t>(file[offset + 1]) << 16) | (static_cast<std::size_t>(file[offset + 2]) << 8) | file[offset + 3];
            const unsigned compression = file[offset + 4];
            if ((compression != 2 && compression != 3) || length < 1 || offset + 4 + length > file.size()) continue;  // ponytail: zlib (the game's default) and none
            std::vector<unsigned char> raw(file.begin() + static_cast<std::ptrdiff_t>(offset + 5), file.begin() + static_cast<std::ptrdiff_t>(offset + 4 + length));
            if (compression == 2) {
                int out = 0;
                char* inflated = stbi_zlib_decode_malloc(reinterpret_cast<const char*>(raw.data()), static_cast<int>(raw.size()), &out);
                if (inflated == nullptr) continue;
                raw.assign(reinterpret_cast<unsigned char*>(inflated), reinterpret_cast<unsigned char*>(inflated) + out);
                stbi_image_free(inflated);
            }
            auto root = parseNbt(raw);
            if (!root || root->getString("status") != "minecraft:full") continue;
            --absent;
            const int n = patchChunk(*root, list, *game.registry);
            if (n == 0) continue;
            // The new record goes at the file's end, uncompressed; the old sectors are free for the game to use again.
            const std::vector<unsigned char> body = serializeNbt(*root);
            const std::size_t end = (file.size() + 4095) / 4096, sectors = (body.size() + 5 + 4095) / 4096;
            if (sectors > 255) continue;
            file.resize((end + sectors) * 4096, 0);
            const auto be = [&](std::size_t where, std::uint32_t v) {
                for (int i = 0; i < 4; ++i) file[where + static_cast<std::size_t>(i)] = static_cast<unsigned char>(v >> (24 - 8 * i));
            };
            be(end * 4096, static_cast<std::uint32_t>(body.size() + 1));
            file[end * 4096 + 4] = 3;
            std::copy(body.begin(), body.end(), file.begin() + static_cast<std::ptrdiff_t>(end * 4096 + 5));
            be(slot, static_cast<std::uint32_t>(end << 8 | sectors));
            blocks += n, ++chunks, wrote = true;
        }
        if (wrote) writeAll(entry.path(), file);
    }
    std::printf("patched: %d blocks in %d of the game's chunks; %d chunks with edits are not in the game's world\n", blocks, chunks, absent);
    return 0;
}

NbtTag dataFile(NbtTag data) { return NbtTag::compound().put("data", std::move(data)).put("DataVersion", i32(kCurrentDataVersion)); }
void writeNbtFile(const fs::path& file, const NbtTag& root) { writeAll(file, gzipStored(serializeNbt(root))); }

int exportWorld(Game& game, const fs::path& from, const fs::path& to, const std::string& uuid) {
    const auto info = readLevelInfo(from);
    if (!info || !info->madeByFalcon) return std::fputs("not a Firecrest world\n", stderr), 1;
    game.neighbours = info->neighbours;
    if (info->style != TerrainStyle::Hills || !info->preset.empty()) return std::fputs("this probe writes Default worlds only\n", stderr), 1;
    if (fs::exists(to)) return std::fputs("the target exists\n", stderr), 1;  // (never over a world)
    if (!game.dimension("overworld", info->seed)) return 1;
    WorldSave save;
    WorldEdits edits;
    std::string error;
    edits.nameBiomes(worldgen::biomeNamesOf(game.generator->biomes()));
    if (!readWorldSave(from / "falcon_save.dat", save, edits, *game.registry, error)) return std::fprintf(stderr, "no save: %s\n", error.c_str()), 1;
    const auto t0 = std::chrono::steady_clock::now();

    BlockStorages storages;
    storages.fromNbt(save.containers);
    // The chunks to write: those with edits or with something in a block.
    std::set<std::pair<int, int>> changed;
    edits.forEachNear(0, 0, 30'000'000, [&](int x, int, int z, Block) { changed.insert({x >> 4, z >> 4}); });
    for (const auto& [at, s] : storages.all()) changed.insert({at[0] >> 4, at[2] >> 4});

    std::map<std::pair<int, int>, NbtTag> chunks;
    for (const auto& [cx, cz] : changed) {
        worldgen::ChunkExtras extras;
        Chunk chunk = *game.pipeline->generate(cx, cz, extras);
        edits.applyTo({cx, cz}, chunk);
        std::vector<NbtTag> blockEntities;
        for (const auto& [at, s] : storages.all()) {
            if (at[0] >> 4 != cx || at[2] >> 4 != cz) continue;
            const std::string block = game.registry->type(chunk.at(at[0] & 15, at[1], at[2] & 15)).name;
            const std::string bare = block.substr(block.find(':') + 1);
            // ponytail: the block entity's id is the block's name but for these four. A real exporter needs the whole list.
            std::string id = bare;
            if (s->kind == StorageKind::Spawner) id = "mob_spawner";
            if (s->kind == StorageKind::Brushable) id = "brushable_block";
            if (s->kind == StorageKind::Sign) id = bare.find("hanging") != std::string::npos ? "hanging_sign" : "sign";
            if (s->kind == StorageKind::Shulker) id = "shulker_box";
            NbtTag e = s->data.type == Type::Compound ? s->data : NbtTag::compound();
            e.put("id", str(named(id))).put("x", i32(at[0])).put("y", i32(at[1])).put("z", i32(at[2]));
            if (s->kind != StorageKind::Sign) {
                std::vector<NbtTag> items;
                for (int i = 0; i < s->items.size(); ++i) {
                    if (s->items.item(i).isEmpty()) continue;
                    NbtTag item = gameItem(s->items.item(i));
                    item.put("Slot", num(Type::Byte, i));
                    items.push_back(std::move(item));
                }
                e.put("Items", NbtTag::ofList(std::move(items)));
            }
            blockEntities.push_back(std::move(e));
        }
        chunks[{cx, cz}] = gameChunk(cx, cz, chunk, *game.generator, *game.registry, std::move(blockEntities));
    }
    const fs::path overworld = to / "dimensions" / "minecraft" / "overworld";
    writeRegions(overworld / "region", chunks);

    // Mobs: their kind, place, health and name.
    std::map<std::pair<int, int>, std::vector<NbtTag>> entities;
    int mobs = 0;
    if (const NbtTag* list = save.mobs.type == Type::Compound ? save.mobs.get("mobs") : nullptr) {
        for (const NbtTag& m : list->items) {
            const double x = m.getDouble("x"), y = m.getDouble("y"), z = m.getDouble("z");
            const std::int64_t id = m.getInt("uuid");
            NbtTag e = NbtTag::compound();
            e.put("id", str(named(m.getString("id")))).put("Pos", doubles(x, y, z)).put("Motion", doubles(0, 0, 0)).put("Rotation", floats(static_cast<float>(m.getDouble("yaw")), 0));
            e.put("Health", real(Type::Float, m.getDouble("health", 20))).put("UUID", array(Type::IntArray, {0x46434552, 0, static_cast<std::int32_t>(id >> 32), static_cast<std::int32_t>(id)}));
            e.put("PersistenceRequired", NbtTag::ofBool(true));
            if (!m.getString("name").empty()) e.put("CustomName", str(m.getString("name")));
            if (m.getBool("noAi")) e.put("NoAI", NbtTag::ofBool(true));
            entities[{static_cast<int>(std::floor(x)) >> 4, static_cast<int>(std::floor(z)) >> 4}].push_back(std::move(e));
            ++mobs;
        }
    }
    std::map<std::pair<int, int>, NbtTag> entityChunks;
    for (auto& [at, list] : entities) {
        NbtTag t = NbtTag::compound();
        t.put("DataVersion", i32(kCurrentDataVersion)).put("Position", array(Type::IntArray, {at.first, at.second})).put("Entities", NbtTag::ofList(std::move(list)));
        entityChunks[at] = std::move(t);
    }
    writeRegions(overworld / "entities", entityChunks);

    // level.dat as the game writes it (with Firecrest's own note kept), and the data files it keeps apart.
    const auto old = parseNbt(readAll(from / "level.dat"));
    const NbtTag* data = old ? old->get("Data") : nullptr;
    if (data == nullptr) return 1;
    std::int64_t half[2] = {0, 0};  // the uuid's two halves
    for (std::size_t i = 0, digits = 0; i < uuid.size(); ++i) {
        const char c = uuid[i];
        if (c == '-') continue;
        half[digits / 16] = static_cast<std::int64_t>(static_cast<std::uint64_t>(half[digits / 16]) << 4 | static_cast<std::uint64_t>(c <= '9' ? c - '0' : (c | 32) - 'a' + 10));
        ++digits;
    }
    NbtTag level = *data;
    std::erase_if(level.fields, [](const auto& f) { return f.first == "WorldGenSettings"; });  // (the game no longer reads it from here)
    level.put("Time", num(Type::Long, save.gameTime)).put("initialized", NbtTag::ofBool(true)).put("WasModded", NbtTag::ofBool(false));
    const auto spawnAt = [&] {
        double x = 0.5, y = 100, z = 0.5;
        std::ifstream(from / "falcon_spawn.txt") >> x >> y >> z;
        return array(Type::IntArray, {static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y)), static_cast<int>(std::floor(z))});
    };
    level.put("spawn", NbtTag::compound().put("pos", spawnAt()).put("yaw", real(Type::Float, 0)).put("pitch", real(Type::Float, 0)).put("dimension", str("minecraft:overworld")));
    level.put("singleplayer_uuid", array(Type::IntArray, {static_cast<std::int32_t>(half[0] >> 32), static_cast<std::int32_t>(half[0]), static_cast<std::int32_t>(half[1] >> 32), static_cast<std::int32_t>(half[1])}));
    writeNbtFile(to / "level.dat", NbtTag::compound().put("Data", std::move(level)));

    const auto dimension = [](const char* type, const char* settings, const char* source, const char* preset) {
        NbtTag biomes = NbtTag::compound();
        if (preset != nullptr) biomes.put("preset", str(preset));
        biomes.put("type", str(source));
        NbtTag generator = NbtTag::compound();
        generator.put("settings", str(settings)).put("biome_source", std::move(biomes)).put("type", str("minecraft:noise"));
        return NbtTag::compound().put("generator", std::move(generator)).put("type", str(type));
    };
    NbtTag dimensions = NbtTag::compound();
    dimensions.put("minecraft:overworld", dimension("minecraft:overworld", "minecraft:overworld", "minecraft:multi_noise", "minecraft:overworld"));
    dimensions.put("minecraft:the_nether", dimension("minecraft:the_nether", "minecraft:nether", "minecraft:multi_noise", "minecraft:nether"));
    dimensions.put("minecraft:the_end", dimension("minecraft:the_end", "minecraft:end", "minecraft:the_end", nullptr));
    NbtTag generation = NbtTag::compound();
    generation.put("seed", num(Type::Long, info->seed)).put("generate_structures", NbtTag::ofBool(true)).put("bonus_chest", NbtTag::ofBool(false)).put("dimensions", std::move(dimensions));
    writeNbtFile(to / "data" / "minecraft" / "world_gen_settings.dat", dataFile(std::move(generation)));
    writeNbtFile(to / "data" / "minecraft" / "world_clocks.dat",
                 dataFile(NbtTag::compound().put("minecraft:overworld", NbtTag::compound().put("total_ticks", num(Type::Long, save.dayTime)))));

    if (save.hasPlayer) {
        const SavedPlayer& s = save.player;
        std::vector<NbtTag> inventory, ender;
        NbtTag worn = NbtTag::compound();
        const char* const names[] = {"feet", "legs", "chest", "head", "offhand"};
        for (const auto& [slot, stack] : s.inventory) {
            NbtTag item = gameItem(stack);
            if (slot >= 36 && slot <= 40) worn.put(names[slot - 36], std::move(item));
            else item.put("Slot", num(Type::Byte, slot)), inventory.push_back(std::move(item));
        }
        for (const auto& [slot, stack] : save.enderChest) {
            NbtTag item = gameItem(stack);
            item.put("Slot", num(Type::Byte, slot));
            ender.push_back(std::move(item));
        }
        NbtTag p = NbtTag::compound();
        p.put("DataVersion", i32(kCurrentDataVersion)).put("Pos", doubles(s.x, s.y, s.z)).put("Motion", doubles(0, 0, 0)).put("Rotation", floats(s.yaw, s.pitch));
        p.put("Dimension", str("minecraft:overworld")).put("Health", real(Type::Float, s.health)).put("foodLevel", i32(s.food)).put("foodSaturationLevel", real(Type::Float, s.saturation));
        p.put("XpLevel", i32(s.level)).put("XpP", real(Type::Float, s.progress)).put("SelectedItemSlot", i32(s.selectedSlot)).put("playerGameType", i32(s.gameType < 0 ? info->gameType : s.gameType));
        p.put("Inventory", NbtTag::ofList(std::move(inventory))).put("EnderItems", NbtTag::ofList(std::move(ender))).put("equipment", std::move(worn));
        writeNbtFile(to / "players" / "data" / (uuid + ".dat"), p);
    }
    std::printf("exported: %zu changed chunks, %zu block entities, %d mobs, player %s, %.1f s\n", chunks.size(), storages.size(), mobs, save.hasPlayer ? "yes" : "no",
                std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    Game game;
    if (mode == "measure" && argc >= 3) return game.load() ? measure(game, argv[2], argc > 3 ? argv[3] : "overworld", argc > 4 ? argv[4] : "") : 1;
    if (mode == "compare" && argc >= 4) return game.load() ? compare(game, argv[2], argv[3], argc > 4 ? argv[4] : "") : 1;
    if (mode == "patch" && argc >= 5) return game.load() ? patch(game, argv[2], argv[3], argv[4]) : 1;
    if (mode == "check" && argc >= 3) return game.load() ? check(game, argv[2]) : 1;
    if (mode == "import" && argc >= 5) return game.load() ? import(game, argv[2], argv[3], argv[4]) : 1;
    if (mode == "export" && argc >= 4) return game.load() ? exportWorld(game, argv[2], argv[3], argc > 4 ? argv[4] : "f3d28cb0-7225-3cb1-baeb-2dadd2be89ae") : 1;
    std::fputs("usage: falcon_world_exchange measure|compare|check|import|export|patch ... (see tools/world_exchange.cpp)\n", stderr);
    return 2;
}
