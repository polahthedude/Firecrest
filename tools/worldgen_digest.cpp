// Hashes of a great many generated chunks, for proving that a faster generator makes the same world: run it built from the old code and from the
// new, and compare what they print.
//
//   falcon_worldgen_digest [--size N] [--threads T] [--quick]
//
// Each line: a dimension or world type, a seed, a place, and one hash of N x N chunks there (blocks, biomes, heightmaps, the aquifer's fluid updates
// and the ground heights the LODs ask for). The places are round the origin, at negative coordinates and next to the world's edge. The last lines are finished
// chunks of the game's own path (structures, the density they bend, features).
#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include "chunk_hash.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace {

std::uint64_t hashExtras(const falcon::worldgen::ChunkExtras& e) {
    Hasher h;
    for (const std::uint8_t b : e.biomes.ids) h.add(b);
    for (const auto* map : {&e.heightmaps.worldSurface, &e.heightmaps.oceanFloor, &e.heightmaps.motionBlocking})
        for (const std::int16_t y : *map) h.add(static_cast<std::uint16_t>(y));
    for (const std::uint32_t f : e.fluidUpdates) h.add(f);
    return h.h;
}

// The sum of `one` over size x size chunks round a centre, on the threads.
std::uint64_t overChunks(int size, unsigned threads, int cx, int cz, const std::function<std::uint64_t(int, int)>& one) {
    std::atomic<int> next{0};
    std::atomic<std::uint64_t> total{0};
    std::vector<std::thread> pool;
    for (unsigned t = 0; t < threads; ++t) {
        pool.emplace_back([&] {
            for (int i = next++; i < size * size; i = next++) total += one(cx - size / 2 + i % size, cz - size / 2 + i / size);
        });
    }
    for (std::thread& t : pool) t.join();
    return total;
}

}  // namespace

int main(int argc, char** argv) {
    int size = 12;
    unsigned threads = std::max(1u, std::thread::hardware_concurrency() / 2);
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--size" && i + 1 < argc) size = std::atoi(argv[++i]);
        else if (a == "--threads" && i + 1 < argc) threads = static_cast<unsigned>(std::max(1, std::atoi(argv[++i])));
        else if (a == "--quick") quick = true;
    }
    const auto assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) return std::fputs("the game's assets were not found\n", stderr), 1;
    const std::filesystem::path root = assets.location->root.parent_path(), cache = std::filesystem::temp_directory_path() / "falcon_worldgen_digest";
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData(root, cache, error);
    if (!registry) return std::fprintf(stderr, "block registry: %s\n", error.c_str()), 1;
    falcon::installBlockRegistry(registry);

    const char* const kinds[] = {"overworld", "nether", "end", "amplified", "large_biomes"};
    const std::vector<std::int64_t> seeds = quick ? std::vector<std::int64_t>{12345} : std::vector<std::int64_t>{12345, 0, -7, 8675309, -4242424242424242LL};
    const int places[][2] = {{0, 0}, {-731, 418}, {5210, -90}, {-1874980, 1874970}};  // (chunks; the last is 20 from the world's corner)
    long chunks = 0;
    for (const char* kind : kinds) {
        for (const std::int64_t seed : seeds) {
            falcon::worldgen::GeneratorOptions options;
            options.trackFluidUpdates = true;
            options.noiseSettings = std::string("minecraft:") + kind;
            if (std::string(kind) == "nether") options.biomePreset = "minecraft:nether";
            if (std::string(kind) == "end") options.biomePreset = "minecraft:the_end";
            auto generator = falcon::worldgen::OverworldGenerator::create(root, *registry, seed, error, options);
            if (!generator) return std::fprintf(stderr, "%s: %s\n", kind, error.c_str()), 1;
            const falcon::worldgen::Underground underground(*registry, seed);
            if (std::string(kind) == "nether") {
                auto carver = std::make_shared<const falcon::worldgen::Underground>(*registry, seed, false);
                carver->attach(*generator, carver);
            } else if (std::string(kind) != "end") {
                underground.attach(*generator);
            }
            for (const auto& at : places) {
                const std::uint64_t h = overChunks(size, threads, at[0], at[1], [&](int x, int z) {
                    falcon::worldgen::ChunkExtras extras;
                    const auto chunk = generator->generate(x, z, extras);
                    std::uint64_t sum = hashChunk(x, z, *chunk) + hashExtras(extras) * 3;
                    if ((x & 3) == 0 && (z & 3) == 0) {
                        std::array<std::int16_t, 256> tops, bottoms, under;
                        generator->surfaceHeights(x, z, tops, &bottoms, &under);
                        Hasher g;
                        for (const auto* map : {&tops, &bottoms, &under})
                            for (const std::int16_t y : *map) g.add(static_cast<std::uint16_t>(y));
                        sum += g.h * 5;
                    }
                    return sum;
                });
                chunks += size * size;
                std::printf("%-12s seed %-18lld at %8d %8d  %016llx\n", kind, static_cast<long long>(seed), at[0], at[1], static_cast<unsigned long long>(h));
                std::fflush(stdout);
            }
        }
    }
    // ("finished": as worlds made before 0.26.0 have them; "neighbours": the features seeing what the chunks beside theirs hold)
    for (const bool neighbours : {false, true}) for (const std::int64_t seed : seeds) {
        auto generator = falcon::worldgen::OverworldGenerator::create(root, *registry, seed, error);
        const auto pipeline = generator ? falcon::WorldPipeline::create(*generator, *registry, root, cache, seed, error, neighbours) : nullptr;
        if (!pipeline) return std::fprintf(stderr, "pipeline: %s\n", error.c_str()), 1;
        for (const auto& at : places) {
            const std::uint64_t h = overChunks(size, threads, at[0], at[1], [&](int x, int z) {
                falcon::worldgen::ChunkExtras extras;
                return hashChunk(x, z, *pipeline->generate(x, z, extras)) + hashExtras(extras) * 3;
            });
            chunks += size * size;
            std::printf("%-12s seed %-18lld at %8d %8d  %016llx\n", neighbours ? "neighbours" : "finished", static_cast<long long>(seed), at[0], at[1], static_cast<unsigned long long>(h));
            std::fflush(stdout);
        }
    }
    std::printf("%ld chunks\n", chunks);
    return 0;
}
