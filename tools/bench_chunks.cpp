// How fast chunks are made, and a hash of what is made: for speeding up terrain generation without changing a single block.
//
//   falcon_bench_chunks [--size N] [--threads T] [--seed S] [--light] [--no-caves] [--no-decorate] [--sample gen|light <file>]
//   falcon_bench_chunks --pipeline [--size N] [--threads T] [--seed S] [--pack <.zip>]... [--dimension <id>] [--at <cx> <cz>]   the game's path (world/world_pipeline.hpp): a first load of N x N chunks
//
// Makes the N x N chunks round the spawn of the seed the way the game's workers do (terrain, the caves and ores, the decoration), on T threads, then (with --light) the light of
// the ones that have all their neighbours. Prints the time per chunk and a hash of every block, biome and light value: the hash is the same for any T and must stay the same
// when something is only made faster. FALCON_PROFILE_WORLDGEN=1 adds where the time of the terrain went. It reads the game's data the way the tests do (locateAssets).
#include "falcon/assets/asset_locator.hpp"
#include "falcon/assets/data_packs.hpp"
#include "falcon/platform/sampling_profiler.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/worldgen/noise_router.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include "chunk_hash.hpp"

#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using Clock = std::chrono::steady_clock;

namespace {

double millisSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

}  // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);  // (the lines show up as they are made, also into a file)
    int size = 12;
    unsigned threads = 1;
    std::int64_t seed = 12345;
    bool withLight = false, withCaves = true, withDecoration = true, pipelineBench = false;
    std::vector<std::filesystem::path> packs;  // --pack <folder or .zip>, the lowest first; --dimension <a pack's, "ns:name">; --at <chunk x> <z>: not at the spawn
    std::string dimension;
    std::optional<std::pair<int, int>> at;
    std::string samplePhase, sampleFile;  // --sample gen|light <file>
    bool census = false;                  // --census: how many blocks of each plant and tree part the chunks hold (for checking the decoration against the game)
    std::string dumpFile;                 // --dump <file>: every block (16-bit little-endian ids, 0xFFFF for an empty section) and biome byte, chunk by chunk, for the Wii test to compare
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--size" && i + 1 < argc) size = std::atoi(argv[++i]);
        else if (a == "--threads" && i + 1 < argc) threads = static_cast<unsigned>(std::atoi(argv[++i]));
        else if (a == "--seed" && i + 1 < argc) seed = std::strtoll(argv[++i], nullptr, 10);
        else if (a == "--light") withLight = true;
        else if (a == "--no-caves") withCaves = false;
        else if (a == "--no-decorate") withDecoration = false;
        else if (a == "--pipeline") pipelineBench = true;
        else if (a == "--dump" && i + 1 < argc) dumpFile = argv[++i];
        else if (a == "--census") census = true;
        else if (a == "--pack" && i + 1 < argc) packs.emplace_back(argv[++i]);
        else if (a == "--dimension" && i + 1 < argc) dimension = argv[++i];
        else if (a == "--at" && i + 2 < argc) at = {std::atoi(argv[i + 1]), std::atoi(argv[i + 2])}, i += 2;
        else if (a == "--sample" && i + 2 < argc) {
            samplePhase = argv[++i];
            sampleFile = argv[++i];
        }
        else {
            std::fputs("usage: falcon_bench_chunks [--size N] [--threads T] [--seed S] [--light] [--no-caves] [--no-decorate] [--sample gen|light <file>]\n", stderr);
            return 2;
        }
    }
    threads = std::max(1u, threads);
    if (!sampleFile.empty()) {
#ifdef _WIN32
        _putenv_s("FALCON_SAMPLE", sampleFile.c_str());
#else
        setenv("FALCON_SAMPLE", sampleFile.c_str(), 1);
#endif
    }

    const falcon::AssetSearchResult assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::fputs("the game's assets were not found (the tests look in the same places)\n", stderr);
        return 1;
    }
    const std::filesystem::path root = assets.location->root.parent_path();
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(root, std::filesystem::temp_directory_path() / "falcon_bench_chunks", error);
    if (!registry) {
        std::fprintf(stderr, "block registry: %s\n", error.c_str());
        return 1;
    }
    falcon::datapacks::use(root, packs);
    falcon::worldgen::GeneratorOptions options;
    if (dimension == "the_nether") options.noiseSettings = "minecraft:nether", options.biomePreset = "minecraft:nether";
    if (dimension == "the_end") options.noiseSettings = "minecraft:end", options.biomePreset = "minecraft:the_end";
    if (!dimension.empty() ? !falcon::worldgen::applyPackDimension(root / "data" / "minecraft", dimension, options, error)
                           : !packs.empty() && !falcon::worldgen::loadWorldPreset(root, "minecraft:normal", options, error)) {
        std::fprintf(stderr, "world type or dimension: %s\n", error.c_str());
        return 1;
    }
    auto generator = falcon::worldgen::OverworldGenerator::create(root, *registry, seed, error, options);
    if (!generator) {
        std::fprintf(stderr, "generator: %s\n", error.c_str());
        return 1;
    }
    if (pipelineBench) {
        // A first load through the game's path: every chunk is made once, as the renderer's workers do (the caches start empty, so the terrain of
        // the 5 x 5 round each chunk and the feature runs of its 3 x 3 are made as they are first needed). The hash covers every block and biome.
        const auto pipeline = falcon::WorldPipeline::create(*generator, *registry, root, std::filesystem::temp_directory_path() / "falcon_bench_chunks", seed, error, std::getenv("FALCON_OLD_ORDER") == nullptr);  // (=1: as a world from before 0.26.0)
        if (!pipeline) {
            std::fprintf(stderr, "pipeline: %s\n", error.c_str());
            return 1;
        }
        const auto spawn = generator->findSpawn();
        int baseX = (static_cast<int>(std::floor(spawn.x)) >> 4) - size / 2, baseZ = (static_cast<int>(std::floor(spawn.z)) >> 4) - size / 2;
        if (at) baseX = at->first, baseZ = at->second;
        const int count = size * size;
        std::vector<std::uint64_t> hashes(static_cast<std::size_t>(count));
        std::array<std::atomic<int>, 17> packed{}, terrainPacked{};  // (sections by the bits a block needs for their kinds of block)
        const auto tally = [](std::array<std::atomic<int>, 17>& into, const falcon::Chunk& chunk) {
            for (const falcon::SectionPtr& s : chunk.sections) ++into[!s || s->isUniform() ? 0 : s->palette.empty() ? 16 : static_cast<std::size_t>(std::bit_width(s->palette.size() - 1))];
        };
        std::atomic<int> next{0};
        if (samplePhase == "gen") falcon::profiler::start();
        const auto started = Clock::now();
        std::vector<std::thread> pool;
        for (unsigned t = 0; t < threads; ++t) {
            pool.emplace_back([&] {
                if (samplePhase == "gen") falcon::profiler::registerThread("gen");
                for (int i = next++; i < count; i = next++) {
                    const int cx = baseX + i % size, cz = baseZ + i / size;
                    falcon::worldgen::ChunkExtras extras;
                    const auto chunk = pipeline->generate(cx, cz, extras);
                    hashes[static_cast<std::size_t>(i)] = hashChunk(cx, cz, *chunk);
                    tally(packed, *chunk);
                    tally(terrainPacked, *pipeline->terrain(cx, cz));
                }
            });
        }
        for (std::thread& t : pool) t.join();
        const double ms = millisSince(started);
        if (samplePhase == "gen") falcon::profiler::finish();
        std::uint64_t sum = 0;
        for (const std::uint64_t h : hashes) sum += h;
        std::printf("pipeline: %d chunks on %u threads in %.0f ms: %.1f ms per chunk (wall), %.1f ms of work per chunk; hash %016llx\n", count, threads, ms, ms / count,
                    ms * threads / count, static_cast<unsigned long long>(sum));
        for (const auto& [name, counts] : {std::pair{"finished", &packed}, {"terrain", &terrainPacked}}) {
            std::printf("%s sections by the bits a block needs:", name);
            for (std::size_t bits = 0; bits < counts->size(); ++bits)
                if (const int n = (*counts)[bits].load()) std::printf(" %zu: %d", bits, n);
            std::printf("\n");
        }
        falcon::datapacks::use(root, {});  // (its files close before the statics they use go)
        if (std::getenv("FALCON_LOW_MEM") != nullptr) std::printf("spill: %s\n", pipeline->spillReport().c_str());
        return 0;
    }
    const falcon::worldgen::Underground underground(*registry, seed);
    if (withCaves) underground.attach(*generator);
    const falcon::Decorator decorator(*generator, *registry, seed);

    const auto spawn = generator->findSpawn();
    const int baseX = (static_cast<int>(std::floor(spawn.x)) >> 4) - size / 2, baseZ = (static_cast<int>(std::floor(spawn.z)) >> 4) - size / 2;
    const int count = size * size;
    std::vector<std::shared_ptr<falcon::Chunk>> chunks(static_cast<std::size_t>(count));
    std::vector<std::uint64_t> hashes(static_cast<std::size_t>(count));

    // Warm-up on one chunk elsewhere: first-use costs (tables, thread-local buffers) are not what is measured.
    {
        falcon::worldgen::ChunkExtras extras;
        (void)generator->generate(baseX + 1000, baseZ + 1000, extras);
    }

    std::atomic<int> next{0};
    if (samplePhase == "gen") falcon::profiler::start();
    const auto started = Clock::now();
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            if (samplePhase == "gen") falcon::profiler::registerThread("gen");
            for (int i = next++; i < count; i = next++) {
                const int cx = baseX + i % size, cz = baseZ + i / size;
                falcon::worldgen::ChunkExtras extras;
                std::shared_ptr<falcon::Chunk> chunk = generator->generate(cx, cz, extras);
                if (withDecoration) decorator.decorate(*chunk, cx, cz, extras);
                auto grid = std::make_shared<falcon::BiomeGrid>();
                std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
                chunk->biomes = std::move(grid);
                hashes[static_cast<std::size_t>(i)] = hashChunk(cx, cz, *chunk);
                chunks[static_cast<std::size_t>(i)] = std::move(chunk);
            }
        });
    }
    for (std::thread& t : pool) t.join();
    const double wall = millisSince(started);
    if (samplePhase == "gen") falcon::profiler::finish();
    std::uint64_t total = 0;
    for (const std::uint64_t h : hashes) total += h;
    std::printf("%d chunks on %u thread%s: %.2f ms of wall time per chunk (%.1f chunks/s), %.2f ms of thread time per chunk; blocks hash %016llx\n", count, threads, threads == 1 ? "" : "s",
                wall / count, count * 1000.0 / wall, wall * threads / count, static_cast<unsigned long long>(total));
    if (census) {
        std::map<std::string, long> counts;
        std::vector<falcon::Block> blocks(falcon::kSectionVolume);
        for (const auto& chunk : chunks) {
            for (const falcon::SectionPtr& section : chunk->sections) {
                if (!section || section->isUniform()) continue;
                section->decode(blocks.data());
                for (const falcon::Block b : blocks) {
                    const std::string& name = registry->type(b).name;
                    static const char* const kWatched[] = {"grass", "fern", "flower", "poppy", "dandelion", "tulip", "orchid", "allium", "bluet", "daisy", "cornflower", "lily",
                                                           "sunflower", "lilac", "rose", "peony", "cactus", "bush", "sugar_cane", "pumpkin", "melon", "mushroom", "litter",
                                                           "petals", "berry", "shrub", "_log", "leaves", "kelp", "seagrass", "snow"};
                    for (const char* w : kWatched) {
                        if (name.find(w) != std::string::npos && name != "grass_block" && name != "snow_block") {
                            ++counts[name];
                            break;
                        }
                    }
                }
            }
        }
        for (const auto& [name, n] : counts) std::printf("  %-24s %ld\n", name.c_str(), n);
    }
    if (!dumpFile.empty()) {
        std::vector<std::uint8_t> out;
        std::vector<falcon::Block> blocks(falcon::kSectionVolume);
        for (const auto& chunk : chunks) {
            for (const falcon::SectionPtr& section : chunk->sections) {
                if (section) section->decode(blocks.data());
                for (const falcon::Block b : blocks) {
                    const std::uint16_t id = section ? falcon::stateId(b) : 0xFFFF;
                    out.push_back(static_cast<std::uint8_t>(id));
                    out.push_back(static_cast<std::uint8_t>(id >> 8));
                }
            }
            out.insert(out.end(), chunk->biomes->ids.begin(), chunk->biomes->ids.end());
        }
        std::FILE* f = std::fopen(dumpFile.c_str(), "wb");
        if (!f || std::fwrite(out.data(), 1, out.size(), f) != out.size()) std::fprintf(stderr, "could not write %s\n", dumpFile.c_str());
        if (f) std::fclose(f);
    }

    if (withLight) {
        falcon::Level level;
        for (int i = 0; i < count; ++i) level.putChunk({baseX + i % size, baseZ + i / size}, chunks[static_cast<std::size_t>(i)]);
        std::vector<std::uint64_t> lightHashes(static_cast<std::size_t>(count), 0);
        std::atomic<int> nextLight{0};
        if (samplePhase == "light") falcon::profiler::start();
        const auto lightStart = Clock::now();
        std::vector<std::thread> lightPool;
        for (unsigned t = 0; t < threads; ++t) {
            lightPool.emplace_back([&] {
                if (samplePhase == "light") falcon::profiler::registerThread("light");
                for (int i = nextLight++; i < count; i = nextLight++) {
                    const int x = i % size, z = i / size;
                    if (x == 0 || z == 0 || x == size - 1 || z == size - 1) continue;  // needs all eight neighbours
                    const auto light = falcon::computeChunkLight(falcon::snapshotLightInput(level, baseX + x, baseZ + z));
                    lightHashes[static_cast<std::size_t>(i)] = hashLight(baseX + x, baseZ + z, *light);
                }
            });
        }
        for (std::thread& t : lightPool) t.join();
        const double lightWall = millisSince(lightStart);
        if (samplePhase == "light") falcon::profiler::finish();
        const int lit = (size - 2) * (size - 2);
        std::uint64_t lightTotal = 0;
        for (const std::uint64_t h : lightHashes) lightTotal += h;
        std::printf("light of %d chunks: %.2f ms of wall time per chunk, %.2f ms of thread time per chunk; light hash %016llx\n", lit, lightWall / lit, lightWall * threads / lit,
                    static_cast<unsigned long long>(lightTotal));
    }
    return 0;
}
