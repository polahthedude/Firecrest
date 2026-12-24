// Falcon's terrain drawn by the Wii's GPU (GX): the first step of the real port. A worker thread generates, lights and meshes the chunks
// round the camera with the game's own code (seed 12345, made live on the Wii); the main thread draws them in flat colours and shows the
// frame rate. Nothing is textured yet.
//
// The camera is the game's player (world/player.hpp: its own physics, 20 ticks a second, colliding with the game's shapes; chunks not made
// yet are solid, as in the game).
// Controls: Nunchuk stick walks (without one, B walks forward), A jumps (up while flying), Z sneaks (down while flying), C sprints,
// + turns creative flight on and off, D-pad looks, 1 saves a screenshot, HOME quits.
// With sd:/falcon/auto on the card (ports/wii/run_dolphin.ps1 -Program viewer) it waits for the spawn area, then walks east at a sprint
// for 30 seconds (jumping when something is in the way), saves screenshots (sd:/falcon/shot*.bmp), writes the numbers and where the player
// is each second to sd:/falcon/viewer.txt and powers off.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/decoration.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/light.hpp"
#include "falcon/world/mesher.hpp"
#include "falcon/world/player.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/worldgen/underground.hpp"
#include "models.hpp"

#include <fat.h>
#include <gccore.h>
#include <malloc.h>
#include <ogc/lwp_watchdog.h>
#include <unistd.h>
#include <wiiuse/wpad.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace {

constexpr int kRadius = 3;  // chunks drawn round the camera (the render distance; 4 could not keep up with sprinting)

FILE* g_out = nullptr;
void say(const char* format, ...) {
    char line[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (g_out) {
        std::fputs(line, g_out);
        std::fflush(g_out);
    }
}

double millisSince(u64 start) { return static_cast<double>(ticks_to_microsecs(gettime() - start)) / 1000.0; }
// Heap in use. Once malloc moves on from MEM1 to MEM2 it counts the hole between the two (about 233 MB of addresses) as used: take it off.
std::uintptr_t g_mem1End = 0, g_mem2Start = 0;
double heapMB() {
    double used = static_cast<double>(mallinfo().uordblks);
    if (reinterpret_cast<std::uintptr_t>(sbrk(0)) >= g_mem2Start && g_mem2Start > g_mem1End) used -= static_cast<double>(g_mem2Start - g_mem1End);
    return used / 1048576.0;
}

// ---- display lists: the GX commands of a section's quads, made once on the worker and replayed every frame ----
// Each vertex: position (three s16 with 10 fraction bits: the mesher's own 1/1024 units), RGBA8 colour (tint x light x face shade),
// texture coordinates (two s16 with 10 fraction bits, in repeats of the picture). Before each run of quads with one picture the list
// itself points the GPU's texture 0 at it: a BP write of TX_SETIMAGE3_I0 (register 0x94, the picture's address / 32). Every picture is
// 16 x 16 RGB5A3, so the address is all that changes.
//
// The quads of a section are kept in 15 groups, each its own 32-byte-aligned list in one allocation: opaque and cut-out quads each by
// the way they face (falcon::Face: east, west, up, down, south, north; then other angles), and the translucent ones (water, ice), drawn
// last and blended. A direction turned away from the camera is skipped whole.
constexpr int kDirections = 7, kGroups = 2 * kDirections + 1, kCutoutGroups = kDirections, kWaterGroup = 2 * kDirections;
constexpr std::size_t kVertexBytes = 14;
BakedModels g_models;

// The quads of `vertices` in picture order, and how many runs of one picture (each a BP write and a GX_Begin) that makes.
std::vector<std::uint32_t> quadsByPicture(const std::vector<falcon::MeshVertex>& vertices, std::size_t& runs) {
    std::vector<std::uint32_t> quads(vertices.size() / 4);
    for (std::size_t q = 0; q < quads.size(); ++q) quads[q] = static_cast<std::uint32_t>(q);
    std::stable_sort(quads.begin(), quads.end(), [&](std::uint32_t a, std::uint32_t b) { return vertices[a * 4].layer < vertices[b * 4].layer; });
    runs = 0;
    for (std::size_t i = 0; i < quads.size(); ++i) runs += i == 0 || vertices[quads[i] * 4].layer != vertices[quads[i - 1] * 4].layer;
    return quads;
}

std::uint8_t* writeQuads(std::uint8_t* p, const std::vector<falcon::MeshVertex>& vertices, const std::vector<std::uint32_t>& quads) {
    constexpr std::size_t kBatch = 16383;  // quads in one GX_Begin (at most 65535 vertices)
    for (std::size_t i = 0; i < quads.size();) {
        const int layer = vertices[quads[i] * 4].layer;
        std::size_t n = 1;
        while (i + n < quads.size() && n < kBatch && vertices[quads[i + n] * 4].layer == layer) ++n;
        const std::uint32_t bp = 0x94u << 24 | (MEM_VIRTUAL_TO_PHYSICAL(g_models.texture(layer)) >> 5);
        *p++ = 0x61;  // (GX_LOAD_BP_REG)
        std::memcpy(p, &bp, 4);  // (the Wii is big-endian, as the GPU wants)
        p += 4;
        *p++ = GX_QUADS | GX_VTXFMT0;
        *p++ = static_cast<std::uint8_t>((n * 4) >> 8);
        *p++ = static_cast<std::uint8_t>(n * 4);
        for (std::size_t k = i; k < i + n; ++k) {
            for (std::size_t c = 0; c < 4; ++c) {
                const falcon::MeshVertex& v = vertices[quads[k] * 4 + c];
                std::memcpy(p, &v.x, 2);
                std::memcpy(p + 2, &v.y, 2);
                std::memcpy(p + 4, &v.z, 2);
                const int light = std::max<int>(v.sky, v.block);  // 0..255; no day cycle yet
                const int f = 38 + 217 * light / 255;              // (a little light even in the dark)
                const int scale = f * v.shade / 255;               // the face's direction and ambient occlusion
                p[6] = static_cast<std::uint8_t>(v.r * scale / 255);
                p[7] = static_cast<std::uint8_t>(v.g * scale / 255);
                p[8] = static_cast<std::uint8_t>(v.b * scale / 255);
                p[9] = 255;
                std::memcpy(p + 10, &v.u, 2);
                std::memcpy(p + 12, &v.v, 2);
                p += kVertexBytes;
            }
        }
        i += n;
    }
    return p;
}

struct SectionDraw {
    int cx = 0, sy = 0, cz = 0;
    std::uint64_t visibility = falcon::kVisibilityOpen;  // which of its faces see each other (for cave culling)
    bool meshed = false;  // false: only its visibility is known (a section is meshed when cave culling first reaches it)
    std::uint8_t* data = nullptr;
    std::array<u32, kGroups> offset{}, size{};
    std::size_t vertices = 0;
};

void buildLists(SectionDraw& d, const falcon::SectionMesh& mesh) {
    std::array<std::vector<falcon::MeshVertex>, kGroups> groups;
    const auto sortQuads = [&groups](const std::vector<falcon::MeshVertex>& vertices, const std::vector<std::uint8_t>& faces, int first) {
        for (std::size_t q = 0; q * 4 < vertices.size(); ++q) {
            const int g = first + (q < faces.size() ? std::min<int>(faces[q], falcon::kAnyFacing) : falcon::kAnyFacing);
            groups[static_cast<std::size_t>(g)].insert(groups[static_cast<std::size_t>(g)].end(), vertices.begin() + static_cast<std::ptrdiff_t>(q * 4),
                                                         vertices.begin() + static_cast<std::ptrdiff_t>(q * 4 + 4));
        }
    };
    sortQuads(mesh.opaque, mesh.opaqueFace, 0);
    sortQuads(mesh.cutout, mesh.cutoutFace, kCutoutGroups);
    groups[kWaterGroup] = mesh.translucent;
    std::array<std::vector<std::uint32_t>, kGroups> order;
    std::size_t total = 0;
    for (int g = 0; g < kGroups; ++g) {
        const auto& v = groups[static_cast<std::size_t>(g)];
        if (v.empty()) continue;
        std::size_t runs = 0;
        order[static_cast<std::size_t>(g)] = quadsByPicture(v, runs);
        total += (runs * 8 + v.size() * kVertexBytes + 31) & ~std::size_t{31};  // (a run: 5 bytes of BP write, 3 of GX_Begin; at most 16383 quads, which no section reaches)
        d.vertices += v.size();
    }
    if (total == 0) return;
    d.data = static_cast<std::uint8_t*>(memalign(32, total));
    if (!d.data) return;
    std::uint8_t* p = d.data;
    for (int g = 0; g < kGroups; ++g) {
        if (groups[static_cast<std::size_t>(g)].empty()) continue;
        std::uint8_t* start = p;
        p = writeQuads(p, groups[static_cast<std::size_t>(g)], order[static_cast<std::size_t>(g)]);
        while ((p - d.data) % 32) *p++ = 0;  // GX_NOP up to the 32-byte end
        d.offset[static_cast<std::size_t>(g)] = static_cast<u32>(start - d.data);
        d.size[static_cast<std::size_t>(g)] = static_cast<u32>(p - start);
    }
    DCFlushRange(d.data, static_cast<u32>(total));
}

// The camera's turn and a section's offset from it, as one matrix: rows right, up and back (the camera looks along -z). Built here
// rather than with guLookAt and guMtxConcat, whose result drew nothing (not looked into further).
void cameraBasis(const guVector& f, guVector& right, guVector& up) {
    const float len = std::sqrt(f.x * f.x + f.z * f.z);  // (never 0: the pitch stops short of straight up or down)
    right = {-f.z / len, 0, f.x / len};                    // forward x up
    up = {-right.z * f.y, right.z * f.x - right.x * f.z, right.x * f.y};  // right x forward
}

void cameraMatrix(Mtx m, const guVector& f, float ox, float oy, float oz) {
    guVector r, u;
    cameraBasis(f, r, u);
    const float rows[3][3] = {{r.x, r.y, r.z}, {u.x, u.y, u.z}, {-f.x, -f.y, -f.z}};
    for (int i = 0; i < 3; ++i) {
        m[i][0] = rows[i][0];
        m[i][1] = rows[i][1];
        m[i][2] = rows[i][2];
        m[i][3] = rows[i][0] * ox + rows[i][1] * oy + rows[i][2] * oz;
    }
}

// Cave culling, as the game does it: from the camera's section, step into a neighbour only through a face its entry face can see
// (SectionMesh::visibility), and never back against a direction already taken. Sections not reached are hidden behind rock.
using SectionMap = std::map<std::tuple<int, int, int>, SectionDraw>;
std::vector<const SectionDraw*> reachableSections(const SectionMap& sections, int cx, int sy, int cz) {
    std::vector<const SectionDraw*> out;
    const auto start = sections.find({cx, sy, cz});
    if (start == sections.end()) {  // (its own section not made yet: draw everything)
        for (const auto& [where, d] : sections) out.push_back(&d);
        return out;
    }
    struct Step {
        const SectionDraw* s;
        int entry;          // the face it was entered by (-1: the camera's own section)
        std::uint8_t dirs;  // the directions taken to get here
    };
    // Faces as SectionMesh numbers them: west, east, down, up, north, south (the opposite of f is f ^ 1).
    constexpr int kStep[6][3] = {{-1, 0, 0}, {1, 0, 0}, {0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}};
    std::set<const SectionDraw*> seen{&start->second};
    std::vector<Step> queue{{&start->second, -1, 0}};
    for (std::size_t i = 0; i < queue.size(); ++i) {
        const Step step = queue[i];
        out.push_back(step.s);
        for (int e = 0; e < 6; ++e) {
            if (step.dirs & (1u << (e ^ 1))) continue;  // no stepping back
            if (step.entry >= 0 && !(step.s->visibility & (1ull << (step.entry * 6 + e)))) continue;
            const int ny = step.s->sy + kStep[e][1];
            if (ny < 0 || ny >= falcon::kSectionCount) continue;
            const auto next = sections.find({step.s->cx + kStep[e][0], ny, step.s->cz + kStep[e][2]});
            if (next == sections.end() || !seen.insert(&next->second).second) continue;
            queue.push_back({&next->second, e ^ 1, static_cast<std::uint8_t>(step.dirs | (1u << e))});
        }
    }
    return out;
}

// ---- the worker: generate, light and mesh the chunks round the camera, nearest first ----

std::atomic<int> g_camCX{0}, g_camCZ{0};
std::atomic<bool> g_ready{false}, g_failed{false}, g_quit{false};
std::atomic<int> g_chunksMeshed{0};
falcon::Level g_level;  // the chunks made: the worker adds and drops them under g_lock; the player reads them under g_lock
std::atomic<int> g_groundY{100};  // the top of the terrain in the middle of the camera's chunk (the set flight keeps above it)
std::atomic<int> g_missing{0}, g_missingAhead{0};  // chunks within the render distance not drawn yet, all and in the half ahead
float g_spawnX = 0, g_spawnY = 100, g_spawnZ = 0;
std::string g_error;
mutex_t g_lock;
std::vector<SectionDraw> g_done;    // meshed sections waiting for the main thread (under g_lock)
std::vector<std::array<int, 3>> g_wanted;  // sections the camera can reach that have no mesh yet, nearest first (under g_lock)
unsigned g_wantedVersion = 0;               // (under g_lock)
std::vector<falcon::ChunkPos> g_gone;  // chunks the worker dropped: the main thread frees their lists (under g_lock)
double g_genMs = 0, g_lightMs = 0, g_meshMs = 0, g_visibilityMs = 0;
int g_gens = 0, g_lights = 0, g_meshes = 0, g_visibilities = 0;  // (g_meshes: sections; g_visibilities: chunks)

void* workerBody();
// The worker's work, with whatever it throws shown as the error (an exception out of an LWP thread would take the program down).
void* worker(void*) {
    try {
        return workerBody();
    } catch (const std::exception& e) {
        g_error = std::string("worker: ") + e.what();
        g_failed = true;
    }
    return nullptr;
}

void* workerBody() {
    std::string error;
    const auto registry = falcon::BlockRegistry::loadFromGameData("sd:/falcon/data", "sd:/falcon/cache", error);
    if (!registry) {
        g_error = "block registry: " + error;
        g_failed = true;
        return nullptr;
    }
    falcon::installBlockRegistry(registry);
    const std::int64_t seed = 12345;
    auto generator = falcon::worldgen::OverworldGenerator::create("sd:/falcon/data", *registry, seed, error);
    if (!generator) {
        g_error = "generator: " + error;
        g_failed = true;
        return nullptr;
    }
    const falcon::worldgen::Underground underground(*registry, seed);
    underground.attach(*generator);
    const falcon::Decorator decorator(*generator, *registry, seed);
    // The game's features and structures (world/world_pipeline.hpp), as the PC game makes chunks; sd:/falcon/old_decoration goes back to
    // Falcon's own decoration (faster, not the game's).
    std::shared_ptr<falcon::WorldPipeline> pipeline;
    if (std::FILE* f = std::fopen("sd:/falcon/old_decoration", "rb")) {
        std::fclose(f);
    } else {
        const u64 t = gettime();
        pipeline = falcon::WorldPipeline::create(*generator, *registry, "sd:/falcon/data", "sd:/falcon/cache", seed, error);
        if (!pipeline) {
            g_error = "pipeline: " + error;
            g_failed = true;
            return nullptr;
        }
        say("world pipeline: %.0f ms, heap %.1f MB\n", millisSince(t), heapMB());
        falcon::installCollisionShapes(pipeline->collisionShapes());  // (what the player collides with)
    }
    if (!g_models.load("sd:/falcon/models.bin", error)) {
        g_error = "models: " + error;
        g_failed = true;
        return nullptr;
    }
    const BakedModels& models = g_models;
    const auto spawn = generator->findSpawn();
    g_spawnX = static_cast<float>(spawn.x);
    g_spawnZ = static_cast<float>(spawn.z);
    g_spawnY = static_cast<float>(generator->surfaceHeightAt(static_cast<int>(std::floor(spawn.x)), static_cast<int>(std::floor(spawn.z))) + 12);
    g_groundY = static_cast<int>(g_spawnY) - 12;
    g_camCX = static_cast<int>(std::floor(spawn.x)) >> 4;
    g_camCZ = static_cast<int>(std::floor(spawn.z)) >> 4;
    say("set up: heap %.1f MB (models %.1f MB, %u pictures), spawn %.1f %.1f %.1f\n", heapMB(), static_cast<double>(models.memoryBytes()) / 1048576.0,
        static_cast<unsigned>(models.textureCount()), g_spawnX, g_spawnY, g_spawnZ);
    g_ready = true;

    // The offsets round the camera, in the order they are made: nearest first to a point two chunks ahead of the way the camera last
    // moved, so the world ahead comes before the sides and what is behind.
    std::vector<std::pair<int, int>> ring;
    for (int dz = -kRadius; dz <= kRadius; ++dz) {
        for (int dx = -kRadius; dx <= kRadius; ++dx) ring.emplace_back(dx, dz);
    }
    int lastX = g_camCX, lastZ = g_camCZ, aheadX = 0, aheadZ = 0;
    const auto orderRing = [&ring, &aheadX, &aheadZ] {
        std::stable_sort(ring.begin(), ring.end(), [&](const auto& a, const auto& b) {
            const int ax = a.first - aheadX, az = a.second - aheadZ, bx = b.first - aheadX, bz = b.second - aheadZ;
            return ax * ax + az * az < bx * bx + bz * bz;
        });
    };
    orderRing();

    falcon::Level& level = g_level;
    std::unordered_set<std::uint64_t> meshed;          // chunks whose sections' visibility went out (ready to be drawn)
    std::unordered_set<std::uint64_t> sectionsMeshed;  // sections meshed
    std::vector<std::array<int, 3>> wanted;
    unsigned wantedVersion = ~0u;
    const auto key = [](int x, int z) { return static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32 | static_cast<std::uint32_t>(z); };
    const auto sectionKey = [](int x, int sy, int z) {
        return static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) << 32 | (static_cast<std::uint64_t>(static_cast<std::uint32_t>(z) & 0xFFFFFF) << 8) |
               static_cast<std::uint64_t>(sy);
    };
    const auto generate = [&](int cx, int cz) {
        const u64 t = gettime();
        falcon::worldgen::ChunkExtras extras;
        std::shared_ptr<falcon::Chunk> chunk = pipeline ? pipeline->generate(cx, cz, extras) : generator->generate(cx, cz, extras);
        if (!pipeline) decorator.decorate(*chunk, cx, cz, extras);
        if (!chunk->biomes) {
            auto grid = std::make_shared<falcon::BiomeGrid>();
            std::copy(extras.biomes.ids.begin(), extras.biomes.ids.end(), grid->ids.begin());
            chunk->biomes = std::move(grid);
        }
        LWP_MutexLock(g_lock);
        level.putChunk({cx, cz}, std::move(chunk));
        LWP_MutexUnlock(g_lock);
        g_genMs += millisSince(t);
        ++g_gens;
    };

    while (!g_quit) {
        const int pcx = g_camCX, pcz = g_camCZ;
        if (pcx != lastX || pcz != lastZ) {
            aheadX = 2 * ((pcx > lastX) - (pcx < lastX));
            aheadZ = 2 * ((pcz > lastZ) - (pcz < lastZ));
            lastX = pcx;
            lastZ = pcz;
            orderRing();
            g_groundY = generator->surfaceHeightAt(pcx * 16 + 8, pcz * 16 + 8);
        }
        // Drop what is far behind.
        std::vector<falcon::ChunkPos> far;
        for (const auto& [pos, chunk] : level.chunks()) {
            if (std::abs(pos.x - pcx) > kRadius + 2 || std::abs(pos.z - pcz) > kRadius + 2) far.push_back(pos);  // (memory: the pipeline's caches need room)
        }
        for (const falcon::ChunkPos& pos : far) {
            LWP_MutexLock(g_lock);
            level.removeChunk(pos);
            LWP_MutexUnlock(g_lock);
            for (int sy = 0; sy < falcon::kSectionCount; ++sy) sectionsMeshed.erase(sectionKey(pos.x, sy, pos.z));
            if (meshed.erase(key(pos.x, pos.z))) {
                --g_chunksMeshed;
                LWP_MutexLock(g_lock);
                g_gone.push_back(pos);
                LWP_MutexUnlock(g_lock);
            }
        }
        int missing = 0, missingAhead = 0;
        for (const auto& [dx, dz] : ring) {
            if (meshed.count(key(pcx + dx, pcz + dz))) continue;
            ++missing;
            missingAhead += dx * aheadX + dz * aheadZ > 0;
        }
        g_missing = missing;
        g_missingAhead = missingAhead;
        // First the sections the camera can reach that have no mesh yet, nearest first.
        LWP_MutexLock(g_lock);
        if (wantedVersion != g_wantedVersion) {
            wanted = g_wanted;
            wantedVersion = g_wantedVersion;
        }
        LWP_MutexUnlock(g_lock);
        bool worked = false;
        for (const auto& [cx, sy, cz] : wanted) {
            if (!meshed.count(key(cx, cz)) || !sectionsMeshed.insert(sectionKey(cx, sy, cz)).second) continue;
            // ponytail: the neighbours' light may not be made yet (the mesher then takes full sky light for the one-block border);
            // remesh a section when its neighbours are lit if the seams ever show.
            const u64 t = gettime();
            const falcon::SectionMesh mesh = falcon::meshSection(falcon::snapshotNeighborhood(level, cx, sy, cz), models, cx * 16, falcon::kMinY + sy * 16, cz * 16, true, true);
            SectionDraw d;
            d.cx = cx;
            d.sy = sy;
            d.cz = cz;
            d.visibility = mesh.visibility;
            d.meshed = true;
            buildLists(d, mesh);
            g_meshMs += millisSince(t);
            ++g_meshes;
            LWP_MutexLock(g_lock);
            g_done.push_back(d);
            LWP_MutexUnlock(g_lock);
            worked = true;
            break;
        }
        if (worked) continue;
        // Then the next chunk: made, lit, and its sections' visibility sent (meshing waits till cave culling reaches them).
        for (const auto& [dx, dz] : ring) {
            const int cx = pcx + dx, cz = pcz + dz;
            if (meshed.count(key(cx, cz))) continue;
            // Its 3 x 3 must be made (light and the mesh look one block into the neighbours), then it is lit, then meshed.
            bool missing = false;
            for (int nz = -1; nz <= 1 && !missing; ++nz) {
                for (int nx = -1; nx <= 1; ++nx) {
                    if (!level.chunk({cx + nx, cz + nz})) {
                        generate(cx + nx, cz + nz);
                        missing = true;
                        break;
                    }
                }
            }
            if (missing) {
                worked = true;
                break;
            }
            falcon::Chunk* chunk = level.chunk({cx, cz});
            if (!chunk->light) {
                const u64 t = gettime();
                chunk->light = falcon::computeChunkLight(falcon::snapshotLightInput(level, cx, cz));
                g_lightMs += millisSince(t);
                ++g_lights;
            }
            const u64 t = gettime();
            std::vector<SectionDraw> sections;
            for (int sy = 0; sy < falcon::kSectionCount; ++sy) {
                SectionDraw d;  // (every section goes, empty ones too: cave culling walks through them)
                d.cx = cx;
                d.sy = sy;
                d.cz = cz;
                d.visibility = falcon::sectionVisibility(chunk->sections[static_cast<std::size_t>(sy)]);
                sections.push_back(d);
            }
            g_visibilityMs += millisSince(t);
            ++g_visibilities;
            meshed.insert(key(cx, cz));
            LWP_MutexLock(g_lock);
            g_done.insert(g_done.end(), sections.begin(), sections.end());
            LWP_MutexUnlock(g_lock);
            ++g_chunksMeshed;
            worked = true;
            break;
        }
        if (!worked) usleep(20000);  // nothing to make
    }
    return nullptr;
}

// ---- text over the picture: a 3 x 5 font written straight into the frame buffer (YUYV, two pixels per 32-bit word) ----

const char* glyph(char c) {
    static const char* const kDigits[10] = {"111101101101111", "010110010010111", "111001111100111", "111001111001111", "101101111001001",
                                            "111100111001111", "111100111101111", "111001001001001", "111101111101111", "111101111001111"};
    static const char* const kLetters[26] = {"010101111101101", "110101110101110", "011100100100011", "110101101101110", "111100110100111",
                                             "111100110100100", "011100101101011", "101101111101101", "111010010010111", "001001001101010",
                                             "101101110101101", "100100100100111", "101111111101101", "110101101101101", "010101101101010",
                                             "110101110100100", "010101101110011", "110101110101101", "011100010001110", "111010010010010",
                                             "101101101101111", "101101101101010", "101101111111101", "101101010101101", "101101010010010",
                                             "111001010100111"};
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if (c >= '0' && c <= '9') return kDigits[c - '0'];
    if (c >= 'A' && c <= 'Z') return kLetters[c - 'A'];
    switch (c) {
        case '.': return "000000000000010";
        case ':': return "000010000010000";
        case '/': return "001001010100100";
        case '-': return "000000111000000";
        case '%': return "101001010100101";
        default: return "000000000000000";
    }
}

void drawText(u32* xfb, int widthPixels, int x, int y, const char* text) {
    const int stride = widthPixels / 2;  // words per row
    constexpr u32 kWhite = 0xFF80FF80, kShadow = 0x10801080;
    const int chars = std::min(static_cast<int>(std::strlen(text)), (widthPixels - x - 8) / 16);  // (what fits on the line)
    const int words = chars * 8;  // 4 words a character (3 of glyph, 1 of space), 2 words a font pixel
    for (int row = -2; row < 22; ++row) {  // a dark band behind the line
        u32* line = xfb + (y + row) * stride + x / 2;
        for (int w = -1; w < words + 1; ++w) line[w] = kShadow;
    }
    for (int i = 0; i < chars; ++i) {
        const char* g = glyph(text[i]);
        for (int gy = 0; gy < 5; ++gy) {
            for (int gx = 0; gx < 3; ++gx) {
                if (g[gy * 3 + gx] != '1') continue;
                for (int r = 0; r < 4; ++r) {
                    u32* at = xfb + (y + gy * 4 + r) * stride + x / 2 + i * 8 + gx * 2;
                    at[0] = at[1] = kWhite;
                }
            }
        }
    }
}

// The frame buffer as a 24-bit BMP on the SD card.
bool saveShot(const u32* xfb, int width, int height, const char* path) {
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return false;
    const auto le = [f](std::uint32_t v, int bytes) {
        for (int i = 0; i < bytes; ++i) std::fputc(static_cast<int>((v >> (8 * i)) & 0xFF), f);
    };
    const std::uint32_t rowBytes = static_cast<std::uint32_t>(width) * 3, image = rowBytes * static_cast<std::uint32_t>(height);
    std::fputc('B', f);
    std::fputc('M', f);
    le(54 + image, 4), le(0, 4), le(54, 4), le(40, 4), le(static_cast<std::uint32_t>(width), 4), le(static_cast<std::uint32_t>(height), 4), le(1, 2), le(24, 2), le(0, 4),
        le(image, 4), le(2835, 4), le(2835, 4), le(0, 4), le(0, 4);
    std::vector<std::uint8_t> row(rowBytes);
    const auto clamp = [](double v) { return static_cast<std::uint8_t>(std::clamp(v, 0.0, 255.0)); };
    for (int y = height - 1; y >= 0; --y) {  // (BMP rows go bottom up)
        for (int x = 0; x < width; x += 2) {
            const u32 w = xfb[y * (width / 2) + x / 2];
            const double y0 = w >> 24, u = static_cast<double>((w >> 16) & 0xFF) - 128, y1 = (w >> 8) & 0xFF, v = static_cast<double>(w & 0xFF) - 128;
            for (int k = 0; k < 2; ++k) {
                const double yy = k ? y1 : y0;
                std::uint8_t* px = &row[static_cast<std::size_t>(x + k) * 3];
                px[0] = clamp(yy + 1.772 * u);
                px[1] = clamp(yy - 0.344 * u - 0.714 * v);
                px[2] = clamp(yy + 1.402 * v);
            }
        }
        std::fwrite(row.data(), 1, row.size(), f);
    }
    std::fclose(f);
    return true;
}

}  // namespace

int main() {
    g_mem1End = reinterpret_cast<std::uintptr_t>(SYS_GetArena1Hi());
    g_mem2Start = reinterpret_cast<std::uintptr_t>(SYS_GetArena2Lo());
    VIDEO_Init();
    WPAD_Init();
    WPAD_SetDataFormat(WPAD_CHAN_0, WPAD_FMT_BTNS_ACC_IR);
    GXRModeObj* mode = VIDEO_GetPreferredMode(nullptr);
    u32* xfb[2] = {static_cast<u32*>(MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode))), static_cast<u32*>(MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode)))};
    VIDEO_Configure(mode);
    VIDEO_SetNextFramebuffer(xfb[0]);
    VIDEO_SetBlack(false);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (mode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();

    constexpr u32 kFifoSize = 256 * 1024;
    // (uncached: dirty cache lines over the FIFO would be written back on top of the commands the GPU reads)
    void* fifo = MEM_K0_TO_K1(memalign(32, kFifoSize));
    std::memset(fifo, 0, kFifoSize);
    GX_Init(fifo, kFifoSize);
    GX_SetCopyClear(GXColor{0x87, 0xb5, 0xff, 0xff}, GX_MAX_Z24);  // sky blue
    GX_SetViewport(0, 0, mode->fbWidth, mode->efbHeight, 0, 1);
    GX_SetDispCopyYScale(GX_GetYScaleFactor(mode->efbHeight, mode->xfbHeight));
    const u32 xfbHeight = mode->xfbHeight;
    GX_SetScissor(0, 0, mode->fbWidth, mode->efbHeight);
    GX_SetDispCopySrc(0, 0, mode->fbWidth, mode->efbHeight);
    GX_SetDispCopyDst(mode->fbWidth, xfbHeight);
    GX_SetCopyFilter(mode->aa, mode->sample_pattern, GX_TRUE, mode->vfilter);
    GX_SetFieldMode(mode->field_rendering, (mode->viHeight == 2 * mode->xfbHeight) ? GX_ENABLE : GX_DISABLE);
    GX_SetDispCopyGamma(GX_GM_1_0);
    GX_SetCullMode(GX_CULL_FRONT);  // (GX takes the mesher's counter-clockwise quads as back faces: this drops the ones turned away)

    GX_ClearVtxDesc();
    GX_SetVtxDesc(GX_VA_POS, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    GX_SetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_S16, 10);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GX_SetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_S16, 10);
    GX_SetNumChans(1);
    GX_SetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHTNULL, GX_DF_NONE, GX_AF_NONE);
    GX_SetNumTexGens(1);
    GX_SetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GX_SetNumTevStages(1);
    GX_SetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GX_SetTevOp(GX_TEVSTAGE0, GX_MODULATE);  // the picture times the vertex colour

    Mtx44 projection;
    guPerspective(projection, 70, static_cast<f32>(mode->fbWidth) / static_cast<f32>(mode->efbHeight), 0.1F, 300.0F);
    GX_LoadProjectionMtx(projection, GX_PERSPECTIVE);

    bool automatic = false;
    if (fatInitDefault()) {
        g_out = std::fopen("sd:/falcon/viewer.txt", "w");
        if (std::FILE* f = std::fopen("sd:/falcon/auto", "rb")) {
            automatic = true;
            std::fclose(f);
        }
    } else {
        g_error = "the SD card could not be read";
        g_failed = true;
    }
    say("Firecrest viewer: seed 12345, render distance %d\n", kRadius);

    LWP_MutexInit(&g_lock, false);
    LWP_SetThreadPriority(LWP_THREAD_NULL, 80);  // this thread (drawing) above the worker's 40
    lwp_t thread = LWP_THREAD_NULL;
    // (a lower priority than this thread's, so drawing never waits on it; it runs while this one waits for the GPU and the TV)
    if (!g_failed) LWP_CreateThread(&thread, worker, nullptr, nullptr, 1024 * 1024, 40);

    std::map<std::tuple<int, int, int>, SectionDraw> sections;
    std::vector<const SectionDraw*> reachable;
    int walkedX = 0, walkedY = -1, walkedZ = 0;
    float camX = 0, camY = 100, camZ = 0, yaw = 0, pitch = -20;  // the camera: yaw 0 looks along +x, pitch up is positive
    bool placed = false, spawned = false;
    falcon::Player player;
    player.canFly = !automatic;  // (creative for now: + flies, and two quick jumps; the auto walk is survival, as its jumps would fly)
    player.yaw = -90.0F;   // (the game's yaw: 0 looks south (+z), -90 east (+x); its pitch is positive looking down)
    u64 lastTick = gettime();
    double tickTime = 0.0;  // ms into the next tick
    double walkedFromX = 0.0, walkedFromZ = 0.0;  // (the auto walk: where the player was a second ago)
    int fb = 0, frames = 0, fps = 0;
    double workMs = 0, workSum = 0;
    u64 second = gettime();
    const u64 started = gettime();
    // The set path: wait till everything round spawn is made, then fly along +x at sprinting speed (5.6 blocks a second) for 30 seconds.
    int phase = 0;
    u64 phaseStart = gettime();
    double fillSeconds = 0;
    char status[160] = "LOADING", status2[160] = "", status3[160] = "";
    char shotName[64];
    int shots = 0;

    for (;;) {
        const u64 frameStart = gettime();
        WPAD_ScanPads();
        const u32 held = WPAD_ButtonsHeld(0), down = WPAD_ButtonsDown(0);
        if ((down & WPAD_BUTTON_HOME) || SYS_ResetButtonDown()) break;
        if (g_ready && !placed) {
            // Texture 0's size, format, wrapping and filter, once: the display lists only change its address.
            GXTexObj texture;
            GX_InitTexObj(&texture, const_cast<void*>(g_models.texture(0)), BakedModels::kTile, BakedModels::kTile, GX_TF_RGB5A3, GX_REPEAT, GX_REPEAT, GX_FALSE);
            GX_InitTexObjLOD(&texture, GX_NEAR, GX_NEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
            GX_LoadTexObj(&texture, GX_TEXMAP0);
            placed = true;
            player.setPosition(g_spawnX, g_spawnY - 11.0, g_spawnZ);  // (on the surface: g_spawnY is 12 over its top block)
            phaseStart = gettime();
        }

        // The player: the keys read into the game's input, ticked 20 times a second once the chunks round it are made (until then it
        // waits where it is), the camera at its eye between ticks.
        falcon::PlayerInput input;
        const float turn = 90.0F / 60.0F;
        float dYaw = 0, dPitch = 0;
        if (!automatic) {
            if (held & WPAD_BUTTON_LEFT) dYaw -= turn;
            if (held & WPAD_BUTTON_RIGHT) dYaw += turn;
            if (held & WPAD_BUTTON_UP) dPitch -= turn;
            if (held & WPAD_BUTTON_DOWN) dPitch += turn;
            input.forward = (held & WPAD_BUTTON_B) != 0;
            input.jump = (held & WPAD_BUTTON_A) != 0;
            if (down & WPAD_BUTTON_PLUS) player.toggleFlying();
            expansion_t ext;
            WPAD_Expansion(0, &ext);
            if (ext.type == WPAD_EXP_NUNCHUK) {
                const float mag = ext.nunchuk.js.mag, ang = ext.nunchuk.js.ang * static_cast<float>(M_PI) / 180.0F;
                const float fwd = mag * std::cos(ang), side = mag * std::sin(ang);  // (the stick's angle: 0 up, 90 right)
                input.forward |= fwd > 0.35F;
                input.backward = fwd < -0.35F;
                input.right = side > 0.35F;
                input.left = side < -0.35F;
                input.shift = (ext.nunchuk.btns_held & NUNCHUK_BUTTON_Z) != 0;
                input.sprint = (ext.nunchuk.btns_held & NUNCHUK_BUTTON_C) != 0;
            }
        } else if (phase == 2) {
            input.forward = input.sprint = true;
            input.jump = player.horizontalCollision;  // (over what is in the way)
        }
        player.turn(dYaw / 0.15, dPitch / 0.15);  // (Entity.turn: 0.15 degrees a unit)
        const u64 now = gettime();
        tickTime += millisSince(lastTick);
        lastTick = now;
        if (placed && !spawned) {  // (the 3 x 3 chunks round the spawn made: then the player starts)
            LWP_MutexLock(g_lock);
            const int scx = static_cast<int>(std::floor(player.x)) >> 4, scz = static_cast<int>(std::floor(player.z)) >> 4;
            spawned = true;
            for (int dz = -1; dz <= 1; ++dz) {
                for (int dx = -1; dx <= 1; ++dx) spawned &= g_level.chunk({scx + dx, scz + dz}) != nullptr;
            }
            // The surface height is the terrain's before the trees: up out of a trunk or leaves till the body is free (as the game
            // moves a spawn up until it fits).
            if (spawned) {
                double y = player.y;
                while (y < falcon::kMinY + 16 * falcon::kSectionCount && falcon::Player::collides(g_level, player.x, y, player.z)) y += 1.0;
                if (y != player.y) say("spawn moved up %.0f blocks out of a block\n", y - player.y);
                player.setPosition(player.x, y, player.z);
            }
            LWP_MutexUnlock(g_lock);
            tickTime = 0;
        }
        if (spawned) {
            for (int ticks = 0; tickTime >= 50.0 && ticks < 5; ++ticks) {  // (at most 5 ticks a frame after a stall)
                LWP_MutexLock(g_lock);
                // (LocalPlayer.tick: only while the chunk it stands in is there; past the made world it waits for the chunk)
                if (g_level.chunk({static_cast<int>(std::floor(player.x)) >> 4, static_cast<int>(std::floor(player.z)) >> 4}) != nullptr) player.tick(input, g_level);
                LWP_MutexUnlock(g_lock);
                tickTime -= 50.0;
            }
            tickTime = std::min(tickTime, 50.0);
        }
        const double partial = tickTime / 50.0;
        const std::array<double, 3> eye = player.cameraPosition(partial);
        camX = static_cast<float>(eye[0]);
        camY = static_cast<float>(eye[1]);
        camZ = static_cast<float>(eye[2]);
        yaw = player.yaw + 90.0F;
        pitch = -player.pitch;
        const float yr = yaw * static_cast<float>(M_PI) / 180.0F;
        if (placed) {
            g_camCX = static_cast<int>(std::floor(camX)) >> 4;
            g_camCZ = static_cast<int>(std::floor(camZ)) >> 4;
        }

        // What the worker made or dropped.
        LWP_MutexLock(g_lock);
        std::vector<SectionDraw> arrived;
        arrived.swap(g_done);
        std::vector<falcon::ChunkPos> gone;
        gone.swap(g_gone);
        LWP_MutexUnlock(g_lock);
        for (const falcon::ChunkPos& pos : gone) {
            for (int sy = 0; sy < falcon::kSectionCount; ++sy) {
                const auto it = sections.find({pos.x, sy, pos.z});
                if (it == sections.end()) continue;
                std::free(it->second.data);
                sections.erase(it);
            }
        }
        bool topologyChanged = !gone.empty();  // (new sections, or sections gone: walk the caves again)
        for (const SectionDraw& d : arrived) {
            const auto [it, added] = sections.try_emplace({d.cx, d.sy, d.cz}, d);
            if (!added && d.meshed) {
                std::free(it->second.data);
                it->second = d;
            }
            topologyChanged |= !d.meshed;
        }
        // Cave culling: only what the camera's section can see into. Walked again when the camera changes section or sections come or go.
        const int camCX = static_cast<int>(std::floor(camX)) >> 4, camCZ = static_cast<int>(std::floor(camZ)) >> 4;
        const int camSY = std::clamp((static_cast<int>(std::floor(camY)) - falcon::kMinY) >> 4, 0, falcon::kSectionCount - 1);
        if (topologyChanged || camCX != walkedX || camSY != walkedY || camCZ != walkedZ) {
            reachable = reachableSections(sections, camCX, camSY, camCZ);
            walkedX = camCX;
            walkedY = camSY;
            walkedZ = camCZ;
            // What to mesh: the reached sections with no mesh yet, in the order the walk met them (nearest first).
            std::vector<std::array<int, 3>> wanted;
            for (const SectionDraw* d : reachable) {
                if (!d->meshed) wanted.push_back({d->cx, d->sy, d->cz});
            }
            LWP_MutexLock(g_lock);
            g_wanted = std::move(wanted);
            ++g_wantedVersion;
            LWP_MutexUnlock(g_lock);
        }

        // Drawing: each section at its place relative to the camera (small numbers, so floats stay exact).
        GX_SetViewport(0, 0, mode->fbWidth, mode->efbHeight, 0, 1);
        GX_LoadProjectionMtx(projection, GX_PERSPECTIVE);
        GX_SetCurrentMtx(GX_PNMTX0);
        Mtx modelView;
        const float pr = pitch * static_cast<float>(M_PI) / 180.0F;
        const guVector look{std::cos(pr) * std::cos(yr), std::sin(pr), std::cos(pr) * std::sin(yr)};
        const int baseX = static_cast<int>(std::floor(camX)), baseY = static_cast<int>(std::floor(camY)), baseZ = static_cast<int>(std::floor(camZ));
        const float fx = camX - static_cast<float>(baseX), fy = camY - static_cast<float>(baseY), fz = camZ - static_cast<float>(baseZ);
        guVector right, upward;
        cameraBasis(look, right, upward);
        // The view's half-widths (tangents) and a section's bounding sphere, for frustum culling.
        constexpr float kSphere = 13.86F, kTanY = 0.7002F;  // 8 * sqrt(3); tan(70 / 2 degrees)
        const float tanX = kTanY * static_cast<float>(mode->fbWidth) / static_cast<float>(mode->efbHeight);
        const float slackX = kSphere * std::sqrt(1 + tanX * tanX), slackY = kSphere * std::sqrt(1 + kTanY * kTanY);
        std::size_t drawnVertices = 0;
        // Three passes: opaque, cut-out (leaves, plants: texels under half alpha dropped, the depth test after texturing so they leave no
        // depth behind), translucent (blended, no depth written).
        for (int pass = 0; pass < 3 && placed; ++pass) {
            GX_SetBlendMode(pass == 2 ? GX_BM_BLEND : GX_BM_NONE, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
            GX_SetZMode(GX_TRUE, GX_LEQUAL, pass == 2 ? GX_FALSE : GX_TRUE);
            GX_SetAlphaCompare(pass == 1 ? GX_GEQUAL : GX_ALWAYS, 128, GX_AOP_AND, GX_ALWAYS, 0);
            GX_SetZCompLoc(pass == 1 ? GX_FALSE : GX_TRUE);
            const int firstGroup = pass == 0 ? 0 : (pass == 1 ? kCutoutGroups : kWaterGroup), groups = pass == 2 ? 1 : kDirections;
            for (const SectionDraw* d : reachable) {
                if (!d->data) continue;
                const float ox = static_cast<float>(d->cx * 16 - baseX) - fx, oy = static_cast<float>(falcon::kMinY + d->sy * 16 - baseY) - fy,
                            oz = static_cast<float>(d->cz * 16 - baseZ) - fz;
                // Outside the view: skip (the section's bounding sphere against the four sides of the view).
                const float mx = ox + 8, my = oy + 8, mz = oz + 8;
                const float vx = right.x * mx + right.y * my + right.z * mz, vy = upward.x * mx + upward.y * my + upward.z * mz;
                const float depth = look.x * mx + look.y * my + look.z * mz;
                if (depth < -kSphere || std::fabs(vx) - depth * tanX > slackX || std::fabs(vy) - depth * kTanY > slackY) continue;
                // The directions it shows: a face looking east is seen only from east of it, and so on.
                const bool show[kDirections] = {ox < 0, ox + 16 > 0, oy < 0, oy + 16 > 0, oz < 0, oz + 16 > 0, true};
                bool loaded = false;
                for (int k = 0; k < groups; ++k) {
                    const int g = firstGroup + k;
                    if (!d->size[static_cast<std::size_t>(g)] || (pass < 2 && !show[k])) continue;
                    if (!loaded) {
                        cameraMatrix(modelView, look, ox, oy, oz);
                        GX_LoadPosMtxImm(modelView, GX_PNMTX0);
                        loaded = true;
                    }
                    GX_CallDispList(d->data + d->offset[static_cast<std::size_t>(g)], d->size[static_cast<std::size_t>(g)]);
                    drawnVertices += d->size[static_cast<std::size_t>(g)] / kVertexBytes;  // (near enough)
                }
            }
        }
        GX_DrawDone();
        workMs = millisSince(frameStart);  // the CPU and the GPU's work of the frame, before waiting for the TV
        workSum += workMs;
        GX_SetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GX_SetColorUpdate(GX_TRUE);
        GX_CopyDisp(xfb[fb], GX_TRUE);
        GX_DrawDone();

        ++frames;
        if (millisSince(second) >= 1000.0) {
            fps = frames;
            const double avgWork = workSum / frames;
            frames = 0;
            workSum = 0;
            second = gettime();
            std::size_t total = 0;
            int queued = 0;
            for (const auto& [where, d] : sections) total += d.vertices;
            for (const SectionDraw* d : reachable) queued += !d->meshed;
            std::snprintf(status, sizeof status, "FPS %d  FRAME %.1f MS  DRAWN %uK", fps, avgWork, static_cast<unsigned>(drawnVertices / 1000));
            std::snprintf(status2, sizeof status2, "MISSING %d AHEAD %d QUEUE %d", g_missing.load(), g_missingAhead.load(), queued);
            std::snprintf(status3, sizeof status3, "HEAP %.1f MB  VERTS %uK", heapMB(), static_cast<unsigned>(total / 1000));
            if (automatic) {
                say("%6.1f s  %s  %s  %s\n", millisSince(started) / 1000.0, status, status2, status3);
                if (spawned) say("        player %.2f %.2f %.2f  %s%s%s\n", player.x, player.y, player.z, player.onGround ? "on the ground" : "in the air",
                                 player.horizontalCollision ? ", against a wall" : "", player.inWater ? ", in water" : "");
                // (the walk turns 45 degrees when a second got it less than half a block: a trunk or a cliff it cannot jump)
                if (phase == 2 && std::hypot(player.x - walkedFromX, player.z - walkedFromZ) < 0.5) player.yaw += 45.0F;
                walkedFromX = player.x;
                walkedFromZ = player.z;
            }
        }
        if (g_failed) std::snprintf(status, sizeof status, "ERROR: %s", g_error.c_str());
        char costs[96];
        std::snprintf(costs, sizeof costs, "GEN %.0f LIGHT %.0f MESH %.1f/SEC", g_gens ? g_genMs / g_gens : 0.0, g_lights ? g_lightMs / g_lights : 0.0,
                      g_meshes ? g_meshMs / g_meshes : 0.0);
        int lineY = 16;
        for (const char* line : {static_cast<const char*>(status), static_cast<const char*>(status2), static_cast<const char*>(status3), static_cast<const char*>(costs)}) {
            if (!*line) continue;
            drawText(xfb[fb], mode->fbWidth, 16, lineY, line);
            lineY += 28;
        }

        bool shoot = !automatic && (down & WPAD_BUTTON_1);
        if (automatic && placed) {
            const int all = (2 * kRadius + 1) * (2 * kRadius + 1);
            if (phase == 0 && (g_chunksMeshed >= all || millisSince(phaseStart) > 240000.0)) {
                fillSeconds = millisSince(phaseStart) / 1000.0;
                say("filled %d chunks in %.1f s\n", g_chunksMeshed.load(), fillSeconds);
                phase = 1;
                phaseStart = gettime();
            } else if (phase == 1 && millisSince(phaseStart) > 3000.0) {
                shoot = true;  // standing at the spawn
                say("standing at %.2f %.2f %.2f (%s)\n", player.x, player.y, player.z, player.onGround ? "on the ground" : "in the air");
                phase = 2;
                phaseStart = gettime();
            } else if (phase == 2) {  // shots after 10, 20 and 30 seconds of walking
                const double flown = millisSince(phaseStart);
                if (flown > 10000.0 * (shots - 1)) shoot = true;
                if (flown > 30000.0) phase = 3;
            }
        }
        if (shoot) {
            std::snprintf(shotName, sizeof shotName, "sd:/falcon/shot%d.bmp", ++shots);
            say("%s: %s (%u vertices drawn)\n", shotName, saveShot(xfb[fb], mode->fbWidth, static_cast<int>(xfbHeight), shotName) ? "saved" : "FAILED",
                static_cast<unsigned>(drawnVertices));
        }

        VIDEO_SetNextFramebuffer(xfb[fb]);
        VIDEO_Flush();
        VIDEO_WaitVSync();
        fb ^= 1;
        if (automatic && (phase == 3 || g_failed || millisSince(started) > 400000.0)) break;
    }

    say("generation %.0f ms a chunk (%d), light %.0f ms (%d), visibility %.1f ms a chunk (%d), meshing %.1f ms a section (%d sections, %.1f a ready chunk); heap %.1f MB\n",
        g_gens ? g_genMs / g_gens : 0.0, g_gens, g_lights ? g_lightMs / g_lights : 0.0, g_lights, g_visibilities ? g_visibilityMs / g_visibilities : 0.0, g_visibilities,
        g_meshes ? g_meshMs / g_meshes : 0.0, g_meshes, g_visibilities ? static_cast<double>(g_meshes) / g_visibilities : 0.0, heapMB());
    if (g_failed) say("ERROR: %s\n", g_error.c_str());
    g_quit = true;
    if (thread != LWP_THREAD_NULL) LWP_JoinThread(thread, nullptr);
    if (g_out) std::fclose(g_out);
    if (automatic) {
        fatUnmount("sd");
        SYS_ResetSystem(SYS_POWEROFF, 0, 0);
    }
    return 0;
}
