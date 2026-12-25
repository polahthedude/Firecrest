// Falcon's terrain on a 3DS: phase 0 of docs/3ds-port-requirements.md. Makes the 4 x 4 chunks round the spawn of seed 12345 and prints
// how long each took and a hash of every block, biome and light value. The hashes must be the ones tools/bench_chunks.cpp prints on a PC:
// if they are, the generator is right on this CPU and the times are real ones.
//
// The game's own path (world/world_pipeline.hpp) is then timed on each core a game can have: core 0; core 1, the system's, of which a game
// gets a share; core 2, on a New 3DS; and two at once. A New 3DS also does it at 268 MHz without its L2 cache, which is what an old one has.
//
// The data it reads is packed into the program (romfs:/, ports/3ds/make_romfs.ps1). The report goes to the screen, to sdmc:/3ds/falcon/result.txt
// and to whoever connects to port 17492 (ports/3ds/send_3ds.ps1). START leaves.
#include "chunk_hash.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"

#include "thread_exit.hpp"

#include <3ds.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// The test draws only text: nearly everything goes to malloc (heaps.cpp).
extern "C" {
extern const u32 kFalconLinearHeap = 2 * 1024 * 1024;
u32 __stacksize__ = 64 * 1024;
}

namespace {

constexpr const char* kData = "romfs:/data";
constexpr const char* kCache = "sdmc:/3ds/falcon/cache";
constexpr std::int64_t kSeed = 12345;
constexpr int kSize = 4, kCount = kSize * kSize;

FILE* g_out = nullptr;
std::mutex g_reportMutex;
std::string g_report;  // (all that was said, for the PC)

void say(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    const std::lock_guard lock(g_reportMutex);
    g_report += line;
    std::fputs(line, stdout);
    if (g_out) {
        std::fputs(line, g_out);
        std::fflush(g_out);
        fsync(fileno(g_out));  // (on the card at once: a run that hangs leaves its last line)
    }
}

// (the tick is 268 MHz whatever the CPU runs at)
double millisSince(u64 start) { return static_cast<double>(svcGetSystemTick() - start) / CPU_TICKS_PER_MSEC; }
double heapMB() { return static_cast<double>(mallinfo().uordblks) / 1048576.0; }
double mb(u32 bytes) { return static_cast<double>(bytes) / 1048576.0; }

// The PC's end of the report: it connects, gets everything said so far and then each new line. Seen to once a frame on the main thread.
class Reporter {
public:
    void open() {
        void* buffer = memalign(0x1000, kBuffer);
        if (!buffer || R_FAILED(socInit(static_cast<u32*>(buffer), kBuffer))) return say("no network: the report is only on the SD card\n");
        listener_ = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in at{};
        at.sin_family = AF_INET;
        at.sin_port = htons(17492);
        struct stat info;  // (run_azahar.ps1 leaves this file: only this PC may connect, and Windows Firewall does not ask)
        at.sin_addr.s_addr = stat("sdmc:/3ds/falcon/auto", &info) == 0 ? htonl(INADDR_LOOPBACK) : static_cast<in_addr_t>(gethostid());
        if (bind(listener_, reinterpret_cast<sockaddr*>(&at), sizeof(at)) != 0 || listen(listener_, 1) != 0) return say("no network: the report is only on the SD card\n");
        fcntl(listener_, F_SETFL, fcntl(listener_, F_GETFL, 0) | O_NONBLOCK);
        listening_ = true;
        say("reporting at %s\n", inet_ntoa(at.sin_addr));
    }
    void tick() {
        if (!listening_) return;
        if (const int peer = accept(listener_, nullptr, nullptr); peer >= 0) {
            if (peer_ >= 0) close(peer_);
            peer_ = peer;
            sent_ = 0;
            fcntl(peer_, F_SETFL, fcntl(peer_, F_GETFL, 0) | O_NONBLOCK);
        }
        if (peer_ < 0) return;
        const std::lock_guard lock(g_reportMutex);
        if (sent_ == g_report.size()) return;
        const ssize_t n = send(peer_, g_report.data() + sent_, g_report.size() - sent_, 0);
        if (n > 0) sent_ += static_cast<std::size_t>(n);
        else if (errno != EAGAIN && errno != EWOULDBLOCK) close(peer_), peer_ = -1;
    }

private:
    static constexpr std::size_t kBuffer = 0x40000;
    int listener_ = -1, peer_ = -1;
    bool listening_ = false;
    std::size_t sent_ = 0;
};
Reporter g_reporter;

struct Job {
    std::function<void()> work;
    std::atomic<bool> done{false};
};

void threadMain(void* arg) {
    auto& job = *static_cast<Job*>(arg);
    // Round to nearest, one kind of NaN, denormals flushed to zero: the mode the console starts a program in. Any other has the VFP11 hand NaNs and
    // denormals to support code that the 3DS does not have: "undefined instruction" at the first NaN compared (aquifer.cpp, a real New 3DS,
    // 2026-12-23; Azahar does not show it). The chunks do not depend on denormals: the hashes say so.
    __asm__ volatile("vmsr fpscr, %0" : : "r"(0x03000000));
    try {
        job.work();
    } catch (const std::exception& e) {
        say("error: %s (heap %.1f MB)\n", e.what(), heapMB());
    }
    job.work = nullptr;
    runThreadDestructors();
    job.done = true;
}

// Runs the work on each of the cores at once, with the system's own needs (home menu, sleep) seen to meanwhile. False: a thread could not
// be made. 1 MB of stack: setting up the generator walks deep JSON trees.
bool onCores(const std::vector<int>& cores, const std::function<void()>& work) {
    s32 priority = 0x30;
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    std::vector<std::unique_ptr<Job>> jobs;
    std::vector<Thread> threads;
    bool all = true;
    for (const int core : cores) {
        jobs.push_back(std::make_unique<Job>());
        jobs.back()->work = work;
        const Thread t = threadCreate(threadMain, jobs.back().get(), 1024 * 1024, priority + 1, core, false);
        if (t) threads.push_back(t);
        else {
            say("no thread on core %d\n", core);
            jobs.pop_back();
            all = false;
        }
    }
    while (!std::all_of(jobs.begin(), jobs.end(), [](const auto& j) { return j->done.load(); })) {
        aptMainLoop();
        g_reporter.tick();
        gspWaitForVBlank();
    }
    for (const Thread t : threads) threadJoin(t, U64_MAX), threadFree(t);
    return all;
}

// cond_var.cpp: two threads on two cores wait on one queue, which gets one piece of work at a time. With libctru's own the notify_all at the end
// left one asleep for good.
void checkWakeUps(bool isNew) {
    constexpr int kPieces = 20000;
    std::mutex mutex;
    std::condition_variable wake;
    int waiting = 0;
    bool stop = false;
    std::atomic<int> done{0};
    const u64 t = svcGetSystemTick();
    std::atomic<bool> first{false};
    onCores(isNew ? std::vector<int>{0, 1, 2} : std::vector<int>{0, 1, 1}, [&] {
        if (!first.exchange(true)) {  // the one that hands it out
            for (int i = 0; i < kPieces; ++i) {
                {
                    const std::lock_guard lock(mutex);
                    ++waiting;
                }
                wake.notify_one();
                if (i % 4 == 0) svcSleepThread(1000);  // (they fall asleep again)
            }
            const std::lock_guard lock(mutex);
            stop = true;
            wake.notify_all();
            return;
        }
        for (std::unique_lock lock(mutex);;) {
            wake.wait(lock, [&] { return stop || waiting > 0; });
            if (waiting == 0) return;
            --waiting, ++done;
        }
    });
    std::unique_lock lock(mutex);
    const bool late = wake.wait_for(lock, std::chrono::milliseconds(20), [] { return false; });
    say("wake-ups: %d of %d, everyone awake at the end, %.0f ms; a wait of 20 ms %s\n", done.load(), kPieces, millisSince(t), late ? "WAS WOKEN" : "ran out");
}

std::shared_ptr<const falcon::BlockRegistry> g_registry;
int g_baseX = 0, g_baseZ = 0;

// Terrain, caves, the test's old decoration and the light, against the PC's hashes.
void checkBlocksAndLight() {
    std::string error;
    u64 t = svcGetSystemTick();
    g_registry = falcon::BlockRegistry::loadFromGameData(kData, kCache, error);
    if (!g_registry) return say("block registry: %s\n", error.c_str());
    say("block registry: %zu states, %.0f ms, heap %.1f MB\n", g_registry->stateCount(), millisSince(t), heapMB());
    t = svcGetSystemTick();
    auto generator = falcon::worldgen::OverworldGenerator::create(kData, *g_registry, kSeed, error);
    if (!generator) return say("generator: %s\n", error.c_str());
    const falcon::worldgen::Underground underground(*g_registry, kSeed);
    underground.attach(*generator);
    const falcon::Decorator decorator(*generator, *g_registry, kSeed);
    say("generator set up: %.0f ms, heap %.1f MB\n", millisSince(t), heapMB());
    t = svcGetSystemTick();
    const auto spawn = generator->findSpawn();
    say("spawn search: %.0f ms\n", millisSince(t));
    g_baseX = (static_cast<int>(std::floor(spawn.x)) >> 4) - kSize / 2;
    g_baseZ = (static_cast<int>(std::floor(spawn.z)) >> 4) - kSize / 2;
    {  // (warm-up, as on the PC and the Wii)
        falcon::worldgen::ChunkExtras extras;
        (void)generator->generate(g_baseX + 1000, g_baseZ + 1000, extras);
    }

    std::vector<std::shared_ptr<falcon::Chunk>> chunks(kCount);
    std::uint64_t total = 0;
    double ms = 0.0;
    for (int i = 0; i < kCount; ++i) {
        const int cx = g_baseX + i % kSize, cz = g_baseZ + i / kSize;
        falcon::worldgen::ChunkExtras extras;
        t = svcGetSystemTick();
        std::shared_ptr<falcon::Chunk> chunk = generator->generate(cx, cz, extras);
        decorator.decorate(*chunk, cx, cz, extras);
        ms += millisSince(t);
        auto grid = std::make_shared<falcon::BiomeGrid>();
        std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
        chunk->biomes = std::move(grid);
        total += hashChunk(cx, cz, *chunk);
        chunks[static_cast<std::size_t>(i)] = std::move(chunk);
    }
    say("terrain: %.0f ms per chunk; heap %.1f MB\n", ms / kCount, heapMB());
    say("blocks hash %016llx  %s\n", static_cast<unsigned long long>(total), total == 0x03409aa7446a75f6ull ? "MATCH" : "DIFFERENT (PC: 03409aa7446a75f6)");

    falcon::Level level;
    for (int i = 0; i < kCount; ++i) level.putChunk({g_baseX + i % kSize, g_baseZ + i / kSize}, chunks[static_cast<std::size_t>(i)]);
    total = 0;
    int lit = 0;
    ms = 0.0;
    for (int z = 1; z < kSize - 1; ++z) {
        for (int x = 1; x < kSize - 1; ++x, ++lit) {
            t = svcGetSystemTick();
            const auto light = falcon::computeChunkLight(falcon::snapshotLightInput(level, g_baseX + x, g_baseZ + z));
            ms += millisSince(t);
            total += hashLight(g_baseX + x, g_baseZ + z, *light);
        }
    }
    say("light: %.0f ms per chunk\n", ms / lit);
    say("light hash %016llx  %s\n", static_cast<unsigned long long>(total), total == 0x27e7cdf8a11e0043ull ? "MATCH" : "DIFFERENT (PC: 27e7cdf8a11e0043)");
}

// The game's path: the 16 chunks as a first load, shared out between the cores.
void timePipeline(const char* name, const std::vector<int>& cores) {
    if (!g_registry) return;
    std::unique_ptr<falcon::worldgen::OverworldGenerator> generator;
    std::shared_ptr<falcon::WorldPipeline> pipeline;
    // (always set up on core 0: only the chunks are timed)
    onCores({0}, [&] {
        std::string error;
        generator = falcon::worldgen::OverworldGenerator::create(kData, *g_registry, kSeed, error);
        if (generator) pipeline = falcon::WorldPipeline::create(*generator, *g_registry, kData, kCache, kSeed, error);
        if (!pipeline) say("pipeline: %s\n", error.c_str());
    });
    if (!pipeline) return;
    const double before = heapMB();
    std::atomic<int> next{0}, made{0};
    std::vector<std::uint64_t> hashes(kCount);
    const u64 t = svcGetSystemTick();
    onCores(cores, [&] {
        for (int i = next++; i < kCount; i = next++) {
            const int cx = g_baseX + i % kSize, cz = g_baseZ + i / kSize;
            falcon::worldgen::ChunkExtras extras;
            const auto chunk = pipeline->generate(cx, cz, extras);
            hashes[static_cast<std::size_t>(i)] = hashChunk(cx, cz, *chunk);
            ++made;
        }
    });
    const double ms = millisSince(t);
    std::uint64_t total = 0;
    for (const std::uint64_t h : hashes) total += h;
    say("%-22s %6.0f ms a chunk, heap %.1f->%.1f, %s\n", name, ms / kCount, before, heapMB(),
        made != kCount ? "NOT ALL MADE" : total == 0x4efda915c4ab2472ull ? "MATCH" : "DIFFERENT");
}

void copyFile(const char* from, const char* to, const char* name) {
    std::FILE* in = std::fopen((std::string(from) + name).c_str(), "rb");
    std::FILE* out = std::fopen((std::string(to) + name).c_str(), "wb");
    std::vector<char> piece(64 * 1024);
    bool good = in && out;
    while (good) {
        const std::size_t n = std::fread(piece.data(), 1, piece.size(), in);
        if (n == 0) break;
        good = std::fwrite(piece.data(), 1, n, out) == n;
    }
    if (in) std::fclose(in);
    if (out) std::fclose(out);
    if (!good) say("could not copy %s to the SD card\n", name);
}

}  // namespace

int main() {
    gfxInitDefault();
    aptSetSleepAllowed(false);  // (the lid may be closed meanwhile)
    consoleInit(GFX_TOP, nullptr);
    setenv("FALCON_LOW_MEM", "1", 1);
    bool isNew = false;
    APT_CheckNew3DS(&isNew);
    osSetSpeedupEnable(true);
    const Result data = romfsInit();
    for (const char* folder : {"sdmc:/3ds", "sdmc:/3ds/falcon", kCache}) mkdir(folder, 0777);
    g_out = std::fopen("sdmc:/3ds/falcon/result.txt", "w");
    if (!g_out) say("result.txt could not be made on the SD card\n");
    if (R_FAILED(data)) say("the program's own data did not open (%08lx)\n", data);
    // (the pipeline keeps files of its own beside the two tables, so they go where it can write)
    for (const char* table : {"/blocks.cache", "/collision.cache"}) copyFile("romfs:/cache", kCache, table);
    std::freopen("sdmc:/3ds/falcon/profile.txt", "w", stderr);  // (the generator's stage times, printed when it is destroyed)
    u32 fpscr = 0;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    say("Firecrest chunk test: %s 3DS, seed 12345\n", isNew ? "New" : "old");
    say("memory: application region %.1f MB, heap %.1f, linear %.1f\n", mb(osGetMemRegionSize(MEMREGION_APPLICATION)), mb(envGetHeapSize()), mb(envGetLinearHeapSize()));
    const Result limit = APT_SetAppCpuTimeLimit(80);
    u32 percent = 0;
    APT_GetAppCpuTimeLimit(&percent);
    say("core 1 share: %lu%% (%08lx); fpscr at start %08lx\n", percent, limit, fpscr);

    g_reporter.open();
    const u64 started = svcGetSystemTick();
    checkWakeUps(isNew);
    onCores({0}, checkBlocksAndLight);
    timePipeline("core 0", {0});
    bool quick = false;  // (run_azahar.ps1 -Quick)
    if (std::FILE* f = std::fopen("sdmc:/3ds/falcon/auto", "r")) quick = std::fgetc(f) == 'q', std::fclose(f);
    if (!quick) {
        timePipeline("core 1", {1});
        if (isNew) timePipeline("core 2", {2});
        timePipeline(isNew ? "cores 1+2" : "cores 0+1", isNew ? std::vector<int>{1, 2} : std::vector<int>{0, 1});
        if (isNew) {
            osSetSpeedupEnable(false);
            timePipeline("core 0 at 268 MHz", {0});
            osSetSpeedupEnable(true);
        }
    }
    std::fclose(stderr);
    if (std::FILE* f = std::fopen("sdmc:/3ds/falcon/profile.txt", "r")) {  // (the last line covers every pass)
        char line[400], last[400] = "";
        while (std::fgets(line, sizeof(line), f)) std::copy(std::begin(line), std::end(line), last);
        std::fclose(f);
        say("%s", last);
    }
    say("done in %.0f s. START leaves.\n", millisSince(started) / 1000.0);
    if (g_out) std::fclose(g_out);
    g_out = nullptr;
    while (aptMainLoop()) {
        hidScanInput();
        if (hidKeysDown() & KEY_START) break;
        g_reporter.tick();
        gspWaitForVBlank();
    }
    socExit();
    romfsExit();
    gfxExit();
    return 0;
}
