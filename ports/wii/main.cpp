// Falcon's terrain on a Wii: makes the 4 x 4 chunks round the spawn of seed 12345 (terrain, caves and ores, decoration), then the light of
// the middle 2 x 2, and prints how long each took and a hash of every block, biome and light value. The hashes must be the ones
// tools/bench_chunks.cpp prints on a PC for `--size 4 --light` (blocks 03409aa7446a75f6, light 27e7cdf8a11e0043): if they are, the
// generator works on this big-endian CPU and the times are real. Nothing is drawn but text.
//
// The SD card holds (made by ports/wii/make_sd.ps1):  sd:/falcon/data/...   the game's worldgen data (data/minecraft/worldgen)
//                                                     sd:/falcon/cache/blocks.cache   the block registry a PC made
// The result is also written to sd:/falcon/result.txt. HOME (or reset) goes back to the loader.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/light.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace {

FILE* g_out = nullptr;

void say(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    std::fputs(line, stdout);
    if (g_out) {
        std::fputs(line, g_out);
        std::fflush(g_out);
        fsync(fileno(g_out));  // (on the card at once: a run that hangs leaves its last line)
    }
}

double millisSince(u64 start) { return static_cast<double>(ticks_to_microsecs(gettime() - start)) / 1000.0; }
// mallinfo counts the address hole between MEM1 (24 MB at 0x80000000) and MEM2 (64 MB at 0x90000000) as used once the heap reaches MEM2.
double heapMB() {
    double used = static_cast<double>(mallinfo().uordblks) / 1048576.0;
    if (used > 200.0) used -= static_cast<double>(0x90000000u - 0x81800000u) / 1048576.0;
    return used;
}

// The same hashes as tools/bench_chunks.cpp. ponytail: copied, not shared; move them to a header if a third user turns up.
struct Hasher {
    std::uint64_t h = 0xcbf29ce484222325ull;
    void add(std::uint64_t v) {
        h ^= v;
        h *= 0x100000001b3ull;
    }
};

std::uint64_t hashChunk(int cx, int cz, const falcon::Chunk& chunk) {
    Hasher h;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32 | static_cast<std::uint32_t>(cz));
    std::vector<falcon::Block> blocks(falcon::kSectionVolume);
    for (const falcon::SectionPtr& section : chunk.sections) {
        if (!section) {
            h.add(0xFFFFFFFFull);
            continue;
        }
        section->decode(blocks.data());
        for (const falcon::Block b : blocks) h.add(static_cast<std::uint64_t>(falcon::stateId(b)));
    }
    if (chunk.biomes) {
        for (const std::uint8_t id : chunk.biomes->ids) h.add(id);
    }
    return h.h;
}

std::uint64_t hashLight(int cx, int cz, const falcon::ChunkLight& light) {
    Hasher h;
    h.add(static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32 | static_cast<std::uint32_t>(cz));
    for (int s = 0; s < falcon::kSectionCount; ++s) {
        const auto i = static_cast<std::size_t>(s);
        h.add(light.skyFill[i]);
        h.add(light.blockFill[i]);
        for (const auto* arrays : {&light.sky, &light.block}) {
            const auto& a = (*arrays)[i];
            h.add(a ? 1u : 0u);
            if (a) {
                for (const std::uint8_t byte : a->data) h.add(byte);
            }
        }
    }
    return h.h;
}

// The PC's blocks (falcon_bench_chunks --size 4 --dump), to say where the Wii's differ: per chunk 24 sections of 4096 16-bit little-endian ids, then the biome bytes.
constexpr std::size_t kChunkBlockBytes = static_cast<std::size_t>(falcon::kSectionCount) * falcon::kSectionVolume * 2;
constexpr std::size_t kChunkDumpBytes = kChunkBlockBytes + sizeof(falcon::BiomeGrid::ids);
std::vector<std::uint8_t> g_pc;
int g_shown = 0;

void compareWithPc(int i, int cx, int cz, const falcon::Chunk& chunk, const falcon::BlockRegistry& registry) {
    if (g_pc.size() < (static_cast<std::size_t>(i) + 1) * kChunkDumpBytes) return;
    const std::uint8_t* pc = g_pc.data() + static_cast<std::size_t>(i) * kChunkDumpBytes;
    std::vector<falcon::Block> blocks(falcon::kSectionVolume);
    int blockDiffs = 0, biomeDiffs = 0;
    for (int s = 0; s < falcon::kSectionCount; ++s) {
        const falcon::SectionPtr& section = chunk.sections[static_cast<std::size_t>(s)];
        if (section) section->decode(blocks.data());
        for (int k = 0; k < falcon::kSectionVolume; ++k) {
            const std::size_t o = (static_cast<std::size_t>(s) * falcon::kSectionVolume + static_cast<std::size_t>(k)) * 2;
            const std::uint16_t want = static_cast<std::uint16_t>(pc[o] | pc[o + 1] << 8);
            const std::uint16_t got = section ? falcon::stateId(blocks[static_cast<std::size_t>(k)]) : 0xFFFF;
            if (want == got) continue;
            if (++blockDiffs, g_shown < 8) {
                ++g_shown;
                const auto name = [&](std::uint16_t id) { return id == 0xFFFF ? std::string("(no section)") : registry.describe(static_cast<falcon::Block>(id)); };
                say("    at %d %d %d: wii %s, pc %s\n", cx * 16 + (k & 15), falcon::kMinY + s * 16 + (k >> 8), cz * 16 + ((k >> 4) & 15), name(got).c_str(), name(want).c_str());
            }
        }
    }
    for (std::size_t k = 0; k < sizeof(falcon::BiomeGrid::ids); ++k) biomeDiffs += chunk.biomes->ids[k] != pc[kChunkBlockBytes + k];
    if (blockDiffs || biomeDiffs) say("    chunk %d differs: %d blocks, %d biome cells\n", i + 1, blockDiffs, biomeDiffs);
}

void waitForHome() {
    WPAD_Init();  // (only here: at the start it crashed on a queue libogc had no room for, 2026-12-23; the game has its own way round that)
    say("\nPress HOME to exit.\n");
    for (;;) {
        WPAD_ScanPads();
        if (WPAD_ButtonsDown(0) & WPAD_BUTTON_HOME) break;
        if (SYS_ResetButtonDown()) break;
        VIDEO_WaitVSync();
    }
}

void initVideo() {
    VIDEO_Init();
    GXRModeObj* mode = VIDEO_GetPreferredMode(nullptr);
    void* frame = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    console_init(frame, 20, 20, mode->fbWidth, mode->xfbHeight, mode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(frame);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
}

int run() {
    if (!fatInitDefault()) {
        say("The SD card could not be read (fatInitDefault failed).\n");
        return 1;
    }
    g_out = std::fopen("sd:/falcon/result.txt", "w");
    std::freopen("sd:/falcon/profile.txt", "w", stderr);  // (the generator's stage times, printed when it is destroyed)
    say("Firecrest terrain on the Wii: seed 12345, 4 x 4 chunks, then light\n");
    say("heap at start: %.1f MB\n", heapMB());

    std::string error;
    u64 t = gettime();
    const auto registry = falcon::BlockRegistry::loadFromGameData("sd:/falcon/data", "sd:/falcon/cache", error);
    if (!registry) {
        say("block registry: %s\n", error.c_str());
        // What the card does hold, to see where the files went.
        for (const char* dir : {"sd:/", "sd:/falcon", "sd:/falcon/cache"}) {
            say("%s:", dir);
            std::error_code ec;
            for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) say(" %s", it->path().filename().string().c_str());
            say(ec ? " (cannot list: %s)\n" : "\n", ec.message().c_str());
        }
        return 1;
    }
    say("block registry: %zu states, %.0f ms, heap %.1f MB\n", registry->stateCount(), millisSince(t), heapMB());

    const std::int64_t seed = 12345;
    t = gettime();
    auto generator = falcon::worldgen::OverworldGenerator::create("sd:/falcon/data", *registry, seed, error);
    if (!generator) {
        say("generator: %s\n", error.c_str());
        return 1;
    }
    const falcon::worldgen::Underground underground(*registry, seed);
    underground.attach(*generator);
    const falcon::Decorator decorator(*generator, *registry, seed);
    say("generator set up: %.0f ms, heap %.1f MB\n", millisSince(t), heapMB());

    t = gettime();
    const auto spawn = generator->findSpawn();
    say("spawn search: %.0f ms (at %.1f %.1f)\n", millisSince(t), spawn.x, spawn.z);

    const int size = 4;
    const int baseX = (static_cast<int>(std::floor(spawn.x)) >> 4) - size / 2, baseZ = (static_cast<int>(std::floor(spawn.z)) >> 4) - size / 2;
    bool pipelineOnly = false;  // sd:/falcon/pipeline_only: skip the old decoration and the light, only the pipeline's chunks
    if (std::FILE* f = std::fopen("sd:/falcon/pipeline_only", "rb")) {
        std::fclose(f);
        pipelineOnly = true;
    }
    const int count = size * size;
    if (!pipelineOnly) {
    {  // warm-up, as on the PC
        falcon::worldgen::ChunkExtras extras;
        t = gettime();
        (void)generator->generate(baseX + 1000, baseZ + 1000, extras);
        say("warm-up chunk: %.0f ms, heap %.1f MB\n", millisSince(t), heapMB());
    }

    if (std::FILE* f = std::fopen("sd:/falcon/pc_blocks.bin", "rb")) {
        g_pc.resize(static_cast<std::size_t>(count) * kChunkDumpBytes);
        g_pc.resize(std::fread(g_pc.data(), 1, g_pc.size(), f));
        std::fclose(f);
        say("PC blocks to compare with: %s\n", g_pc.size() == static_cast<std::size_t>(count) * kChunkDumpBytes ? "loaded" : "WRONG SIZE");
    } else {
        say("PC blocks to compare with: sd:/falcon/pc_blocks.bin NOT FOUND\n");
    }
    std::vector<std::shared_ptr<falcon::Chunk>> chunks(static_cast<std::size_t>(count));
    std::uint64_t total = 0;
    double slowest = 0.0, peakHeap = 0.0, decorateMs = 0.0;
    const u64 started = gettime();
    for (int i = 0; i < count; ++i) {
        const int cx = baseX + i % size, cz = baseZ + i / size;
        const u64 one = gettime();
        falcon::worldgen::ChunkExtras extras;
        std::shared_ptr<falcon::Chunk> chunk = generator->generate(cx, cz, extras);
        const u64 decorateStart = gettime();
        decorator.decorate(*chunk, cx, cz, extras);
        decorateMs += millisSince(decorateStart);
        auto grid = std::make_shared<falcon::BiomeGrid>();
        std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
        chunk->biomes = std::move(grid);
        total += hashChunk(cx, cz, *chunk);
        const double ms = millisSince(one);
        slowest = std::max(slowest, ms);
        peakHeap = std::max(peakHeap, heapMB());
        say("  chunk %2d (%d, %d): %.0f ms\n", i + 1, cx, cz, ms);
        compareWithPc(i, cx, cz, *chunk, *registry);
        chunks[static_cast<std::size_t>(i)] = std::move(chunk);
    }
    const double wall = millisSince(started);
    say("%d chunks: %.0f ms per chunk on average, slowest %.0f ms (%.2f chunks/s); heap peak %.1f MB\n", count, wall / count, slowest, count * 1000.0 / wall, peakHeap);
    say("of which decoration %.0f ms per chunk\n", decorateMs / count);
    say("blocks hash %016llx  (PC: 03409aa7446a75f6)  %s\n", static_cast<unsigned long long>(total), total == 0x03409aa7446a75f6ull ? "MATCH" : "DIFFERENT");

    falcon::Level level;
    for (int i = 0; i < count; ++i) level.putChunk({baseX + i % size, baseZ + i / size}, chunks[static_cast<std::size_t>(i)]);
    std::uint64_t lightTotal = 0;
    const u64 lightStart = gettime();
    int lit = 0;
    for (int i = 0; i < count; ++i) {
        const int x = i % size, z = i / size;
        if (x == 0 || z == 0 || x == size - 1 || z == size - 1) continue;
        const auto light = falcon::computeChunkLight(falcon::snapshotLightInput(level, baseX + x, baseZ + z));
        lightTotal += hashLight(baseX + x, baseZ + z, *light);
        ++lit;
    }
    say("light of %d chunks: %.0f ms per chunk; heap %.1f MB\n", lit, millisSince(lightStart) / lit, heapMB());
    say("light hash %016llx  (PC: 27e7cdf8a11e0043)  %s\n", static_cast<unsigned long long>(lightTotal), lightTotal == 0x27e7cdf8a11e0043ull ? "MATCH" : "DIFFERENT");
    }

    // The game's path (world/world_pipeline.hpp: the game's placed features and structures), as the PC game makes chunks now: the same 16
    // chunks as a first load on one thread, against falcon_bench_chunks --pipeline --size 4 --threads 1 on the PC.
    generator.reset();
    say("pipeline: heap before %.1f MB\n", heapMB());
    t = gettime();
    auto fresh = falcon::worldgen::OverworldGenerator::create("sd:/falcon/data", *registry, seed, error);
    if (!fresh) {
        say("pipeline generator: %s\n", error.c_str());
        return 1;
    }
    say("pipeline: generator %.0f ms, heap %.1f MB; loading features and structures\n", millisSince(t), heapMB());
    const auto pipeline = falcon::WorldPipeline::create(*fresh, *registry, "sd:/falcon/data", "sd:/falcon/cache", seed, error);
    if (!pipeline) {
        say("pipeline: %s\n", error.c_str());
        return 1;
    }
    say("pipeline set up: %.0f ms, heap %.1f MB\n", millisSince(t), heapMB());
    std::uint64_t pipelineTotal = 0;
    double pipelineSlowest = 0.0, pipelinePeak = 0.0;
    const u64 pipelineStart = gettime();
    for (int i = 0; i < count; ++i) {
        const int cx = baseX + i % size, cz = baseZ + i / size;
        const u64 one = gettime();
        falcon::worldgen::ChunkExtras extras;
        const auto chunk = pipeline->generate(cx, cz, extras);
        pipelineTotal += hashChunk(cx, cz, *chunk);
        const double ms = millisSince(one);
        pipelineSlowest = std::max(pipelineSlowest, ms);
        pipelinePeak = std::max(pipelinePeak, heapMB());
        say("  pipeline chunk %2d (%d, %d): %.0f ms, heap %.1f MB\n", i + 1, cx, cz, ms, heapMB());
    }
    const double pipelineWall = millisSince(pipelineStart);
    say("pipeline: %.0f ms per chunk on average, slowest %.0f ms; heap peak %.1f MB\n", pipelineWall / count, pipelineSlowest, pipelinePeak);
    say("pipeline hash %016llx  (PC: 4efda915c4ab2472)  %s\n", static_cast<unsigned long long>(pipelineTotal), pipelineTotal == 0x4efda915c4ab2472ull ? "MATCH" : "DIFFERENT");
    return 0;
}

}  // namespace

// The work runs on its own thread with a 1 MB stack: the main thread's is small, and setting up the generator walks deep JSON trees.
void* worker(void*) {
    try {
        run();
    } catch (const std::exception& e) {
        say("error: %s\n", e.what());
    }
    return nullptr;
}

int main() {
    initVideo();
    say("\n\n");
    lwp_t thread = LWP_THREAD_NULL;
    if (LWP_CreateThread(&thread, worker, nullptr, nullptr, 1024 * 1024, 64) == 0) LWP_JoinThread(thread, nullptr);  // (null: libogc allocates the stack)
    else say("could not start the worker thread\n");
    if (g_out) std::fclose(g_out);
    std::fclose(stderr);  // (the generator's profile, in sd:/falcon/profile.txt)
    // Run by ports/wii/run_dolphin.ps1 (it leaves sd:/falcon/auto): power off, so Dolphin stops, writes the card back and quits.
    if (std::FILE* f = std::fopen("sd:/falcon/auto", "rb")) {
        std::fclose(f);
        fatUnmount("sd");
        SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    }
    waitForHome();
    return 0;
}
