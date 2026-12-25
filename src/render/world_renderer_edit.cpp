#include "falcon/util/thread_local.hpp"
#include "falcon/util/frame_parts.hpp"
#include "falcon/render/world_renderer.hpp"
#include "world_renderer_internal.hpp"

#include "falcon/platform/memory.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_position.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>

// WorldRenderer: changing blocks, the light at a place, and what the generator says about the spawn.

namespace falcon {

void WorldRenderer::meshNow(const SectionKey& key) {
    const FramePart part(FramePart::kMeshNow);
    const ChunkPos pos{key.x, key.z};
    if (key.y < 0 || key.y >= kSectionCount || level_.chunk(pos) == nullptr || !neighborsLit(pos)) return;
    if (meshPool_) {  // (there in a frame or two, as the game's own are)
        meshRequested_.insert(key);
        requestSectionMesh(key, -1.0e7f);
        editAsked_.try_emplace(key, meshGen_[key], std::chrono::steady_clock::now());
        return;
    }
    MeshResult result{key, stampOf(key), {}, 0, 0, 0, ++meshGen_[key]};
    if (level_.chunk(pos)->sections[static_cast<std::size_t>(key.y)]) try {
        const bool lod = leafLodFor(key), plain = plainFor(key);
        SectionMesh mesh = meshSection(snapshot(key.x, key.y, key.z), models_, key.x * 16, kMinY + key.y * 16, key.z * 16, smoothLighting_, cutoutLeaves_, lod, plain);
        result.leafInterior = mesh.leafInterior;
        result.visibility = mesh.visibility;
        result.lodFar = lod, result.plain = plain;
        packMesh(result, std::move(mesh), facingHidden(key, 2));
    } catch (const std::bad_alloc&) {
        requestSectionMesh(key, 0.0f);  // (out of memory, the Wii: made on a worker instead, which retries; here it ended the game)
        return;
    }
    meshRequested_.insert(key);
    uploadMesh(std::move(result));
}

SectionNeighborhood WorldRenderer::snapshot(int chunkX, int sectionIndex, int chunkZ) const {
    SectionNeighborhood around = snapshotNeighborhood(level_, chunkX, sectionIndex, chunkZ);
    if (!drafts_.empty()) {  // (what is not made yet, or has no light yet: from its draft)
        for (int i = 0; i < 9; ++i) {
            const int dx = i % 3 - 1, dz = i / 3 - 1;
            const ChunkPos pos{chunkX + dx, chunkZ + dz};
            const auto at = static_cast<std::size_t>(i);
            if (around.lights[at]) continue;
            const auto draft = drafts_.find(pos);
            if (draft == drafts_.end()) continue;
            around.lights[at] = draft->second.chunk->light;
            if (level_.chunk(pos) != nullptr) continue;
            around.biomes[at] = draft->second.chunk->biomes;
            for (int dy = -1; dy <= 1; ++dy) {
                const int sy = sectionIndex + dy;
                if (sy >= 0 && sy < kSectionCount) around.sections[static_cast<std::size_t>(SectionNeighborhood::slot(dx, dy, dz))] = draft->second.chunk->sections[static_cast<std::size_t>(sy)];
            }
        }
    }
    if (blockExtras_) blockExtras_(chunkX, sectionIndex, chunkZ, around.extras);
    return around;
}

void WorldRenderer::remeshBlock(int x, int y, int z) {
    const SectionKey key{chunkOf(x), chunkOf(z), sectionOf(y)};
    ++editStamps_[key];  // (a mesh still being made has the old quads)
    meshNow(key);
}

bool WorldRenderer::setBlock(int x, int y, int z, Block block) {
    reachTick_ = 0;  // (FALCON_LOW_MEM: an edit can open a way into a cave; see what it reaches on the next frame)
    if (remote_ && !packedChunks_.empty() && y >= kMinY && y < kMaxY) {
        if (const auto it = packedChunks_.find({chunkOf(x), chunkOf(z)}); it != packedChunks_.end()) it->second.edits[(y - kMinY) << 8 | (z & 15) << 4 | (x & 15)] = block;
    }
    const Block before = level_.block(x, y, z);
    if (!level_.setBlock(x, y, z, block)) return false;
    const bool darkens = !sameForLight(before, block);  // (or brightens: the light is another)
    if (edits_) edits_->set(x, y, z, block);
    ++blockEdits_;  // the carried light may now reach round a corner, or stop at a wall
    const int lx = x & 15;
    const int lz = z & 15;
    const int ly = (y - kMinY) & 15;
    const int cx = chunkOf(x);
    const int cz = chunkOf(z);
    const int sy = sectionOf(y);
    // The edited section and, when the block is on a border, the section next to it: their faces change too.
    std::vector<SectionKey> touched = {{cx, cz, sy}};
    if (lx == 0) touched.push_back({cx - 1, cz, sy});
    if (lx == 15) touched.push_back({cx + 1, cz, sy});
    if (lz == 0) touched.push_back({cx, cz - 1, sy});
    if (lz == 15) touched.push_back({cx, cz + 1, sy});
    if (ly == 0) touched.push_back({cx, cz, sy - 1});
    if (ly == 15) touched.push_back({cx, cz, sy + 1});
    for (const SectionKey& k : touched) ++editStamps_[k];  // any mesh still being made from older data is stale
    if (batchDepth_ > 0) {  // (see beginBatch: the meshes and the light wait for the end of the batch)
        for (const SectionKey& k : touched) {
            if (std::find(batchTouched_.begin(), batchTouched_.end(), k) == batchTouched_.end()) batchTouched_.push_back(k);
        }
        if (!darkens) return true;
        if (batchEdits_.size() <= maxBatchEdits()) batchEdits_.push_back({x, y, z});  // (one too many: see endBatch)
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx)
                if (lightReaches(x, z, dx, dz)) batchLight_.insert({cx + dx, cz + dz});
        }
        return true;
    }
    // The light changes too (a torch, a roof, a hole in the ground), before the meshes, which are made with it.
    const bool lit = !darkens || relight({{x, y, z}});
    for (const SectionKey& k : touched) meshNow(k);
    for (int dz = -1; dz <= 1 && !lit; ++dz) {
        for (int dx = -1; dx <= 1; ++dx)
            if (lightReaches(x, z, dx, dz)) requestLight({cx + dx, cz + dz}, true);
    }
    return true;
}

void WorldRenderer::endBatch() {
    if (batchDepth_ > 0 && --batchDepth_ > 0) return;
    batchDepth_ = 0;
    if (batchTouched_.empty()) return;
    const std::vector<SectionKey> touched = std::move(batchTouched_);
    batchTouched_.clear();
    // ponytail: a big change (a /fill, a blast) is lit whole chunks at a time by the workers, not to hold the frame up.
    bool lit = batchEdits_.size() <= maxBatchEdits();
    if (lit && !remote_) {
        // What changed beside a chunk not lit yet (grass at the edge of the world while it loads) is lit by the worker. The rest is lit here: one such
        // change sent the whole tick's to the worker, a redstone machine's beside the player too, behind the chunk being made (0.5 s on the real Wii).
        const auto lighted = [this](const std::array<int, 3>& at) {
            for (int i = 0; i < 9; ++i) {
                if (!lightReaches(at[0], at[2], i % 3 - 1, i / 3 - 1)) continue;
                const Chunk* c = level_.chunk({chunkOf(at[0]) + i % 3 - 1, chunkOf(at[2]) + i / 3 - 1});
                if (c == nullptr || !c->light) return false;
            }
            return true;
        };
        const auto rest = std::stable_partition(batchEdits_.begin(), batchEdits_.end(), lighted);
        batchLight_.clear();
        for (auto it = rest; it != batchEdits_.end(); ++it) {
            for (int i = 0; i < 9; ++i)
                if (lightReaches((*it)[0], (*it)[2], i % 3 - 1, i / 3 - 1)) batchLight_.insert({chunkOf((*it)[0]) + i % 3 - 1, chunkOf((*it)[2]) + i / 3 - 1});
        }
        const bool late = rest != batchEdits_.end();
        batchEdits_.erase(rest, batchEdits_.end());
        lit = relight(batchEdits_);
        if (!lit) {  // (no memory for it here: all of it by the worker)
            for (const auto& at : batchEdits_)
                for (int i = 0; i < 9; ++i)
                    if (lightReaches(at[0], at[2], i % 3 - 1, i / 3 - 1)) batchLight_.insert({chunkOf(at[0]) + i % 3 - 1, chunkOf(at[2]) + i / 3 - 1});
        }
        lit = lit && !late;
    } else {
        lit = lit && relight(batchEdits_);
    }
    batchEdits_.clear();
    for (const SectionKey& k : touched) meshChanged(k);
    if (!lit)
        for (const ChunkPos& c : batchLight_) requestLight(c, true);
    batchLight_.clear();
}

bool WorldRenderer::litAround(const std::array<int, 3>& at) const {
    for (int i = 0; i < 9; ++i) {
        if (!lightReaches(at[0], at[2], i % 3 - 1, i / 3 - 1)) continue;
        const ChunkPos pos{chunkOf(at[0]) + i % 3 - 1, chunkOf(at[2]) + i / 3 - 1};
        const Chunk* c = level_.chunk(pos);
        if (c == nullptr || !c->light || lightRequested_.contains(pos)) return false;
    }
    return true;
}

bool WorldRenderer::relight(const std::vector<std::array<int, 3>>& asked) {
    if (asked.empty()) return true;
    std::vector<std::array<int, 3>> edits = asked;
    if (remote_) {
        // A server's chunks change while they arrive: what cannot be lit yet waits for the light round it, which is not thrown away and worked out
        // from the start for every change (beside a lobby's animated blocks nothing was ever lit, and nothing drawn).
        std::erase_if(edits, [this](const auto& at) { return !litAround(at) && (lateEdits_.insert(at), true); });
        // Many changes, frame after frame (animated blocks): five times a second, together. A few (a door, a torch) at once.
        const auto now = std::chrono::steady_clock::now();
        if (edits.size() > 8 && (edits.size() > 256 || now - litAt_ < std::chrono::milliseconds(200))) {
            lateEdits_.insert(edits.begin(), edits.end());
            lateEditsDue_ = true;
            return true;
        }
        if (edits.empty()) return true;
        litAt_ = now;
    }
    std::vector<std::array<int, 3>> changed;
    const AllocMayFail mayFail;
    try {
        if (!relightBlocks(level_, edits, skylight_, changed)) return false;
    } catch (const std::bad_alloc&) {
        if (!remote_) return false;
        lateEdits_.insert(edits.begin(), edits.end());
        lateEditsDue_ = true;
        pauseRetries();
        return true;
    }
    // A chunk being lit by a worker was asked for with the old blocks: that light is dropped, and it is lit again when the job is back.
    for (const auto& [x, y, z] : edits) {
        for (int i = 0; i < 9; ++i) {
            const ChunkPos pos{chunkOf(x) + i % 3 - 1, chunkOf(z) + i / 3 - 1};
            if (lightRequested_.contains(pos)) relightAgain_.insert(pos), ++lightStamps_[pos];
        }
    }
    const SectionKey at{chunkOf(edits.front()[0]), chunkOf(edits.front()[2]), sectionOf(edits.front()[1])};
    const auto distance = [&](const std::array<int, 3>& s) { return (s[0] - at.x) * (s[0] - at.x) + (s[1] - at.z) * (s[1] - at.z) + (s[2] - at.y) * (s[2] - at.y); };
    std::sort(changed.begin(), changed.end(), [&](const auto& a, const auto& b) { return distance(a) < distance(b); });
    for (const auto& [x, z, y] : changed) {
        const SectionKey key{x, z, y};
        if (!meshRequested_.contains(key)) continue;
        ++editStamps_[key];  // (a mesh still being made has the old light)
        if (std::find(relit_.begin(), relit_.end(), key) == relit_.end()) relit_.push_back(key);
    }
    return true;
}

void WorldRenderer::meshChanged(const SectionKey& key) {
    if (!remote_) return meshNow(key);
    const auto now = std::chrono::steady_clock::now();
    if (changedAt_.size() > 512) std::erase_if(changedAt_, [&](const auto& e) { return now - e.second > std::chrono::seconds(1); });
    const auto [it, first] = changedAt_.try_emplace(key, now);
    const bool quiet = first || now - it->second > std::chrono::seconds(1);  // (a door, a block someone placed: at once)
    it->second = now;
    if (quiet) return meshNow(key);
    if (std::find(changedLater_.begin(), changedLater_.end(), key) == changedLater_.end()) changedLater_.push_back(key);
}

void WorldRenderer::meshChangedInTurn() {
    const auto start = std::chrono::steady_clock::now();
    if (changedLater_.empty() || start < changedNext_ || start < meshRetryAfter_) return;
    std::erase_if(changedNow_, [this](const SectionKey& k) { return !meshPending_.contains(k); });
    // (while the world is still coming in, one every 150 ms: the sections never drawn yet go first)
    const bool busy = (meshPool_ ? meshPool_->waiting() : pool_.waiting()) > 2;
    std::size_t done = 0;
    while (done < changedLater_.size() && changedNow_.size() < 2) {
        const SectionKey key = changedLater_[done++];
        if (!meshRequested_.contains(key) || deferred_.contains(key)) continue;
        meshNow(key);
        if (meshPending_.contains(key)) changedNow_.push_back(key);
        if (busy) {
            changedNext_ = start + std::chrono::milliseconds(150);
            break;
        }
        if (std::chrono::steady_clock::now() - start > std::chrono::milliseconds(4)) break;  // (made here, on the PC)
    }
    changedLater_.erase(changedLater_.begin(), changedLater_.begin() + static_cast<std::ptrdiff_t>(done));
}

// Here and not on the workers, where they waited behind a chunk being made (a third of a second on the Wii): as many as 12 ms allow, at
// least one a frame.
void WorldRenderer::meshRelit() {
    if (lateEditsDue_ && std::chrono::steady_clock::now() >= std::max(meshRetryAfter_, litAt_ + std::chrono::milliseconds(200))) {
        lateEditsDue_ = false;
        std::erase_if(lateEdits_, [this](const auto& at) { return level_.chunk({chunkOf(at[0]), chunkOf(at[2])}) == nullptr; });
        // (256 a turn: the rest are lit in the next ones)
        std::vector<std::array<int, 3>> late;
        for (auto it = lateEdits_.begin(); it != lateEdits_.end() && !lateEditsDue_;) {
            if (!litAround(*it)) {  // (it stays until a light comes: applyLight)
                ++it;
            } else if (late.size() == 256) {
                lateEditsDue_ = true;
            } else {
                late.push_back(*it);
                it = lateEdits_.erase(it);
            }
        }
        relight(late);
    }
    meshChangedInTurn();
    if (relit_.empty() || std::chrono::steady_clock::now() < meshRetryAfter_) return;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
    std::size_t done = 0;
    while (done < relit_.size() && (done == 0 || std::chrono::steady_clock::now() < until)) {
        const SectionKey key = relit_[done++];
        if (meshRequested_.contains(key) && !deferred_.contains(key)) meshChanged(key);  // (a deferred one is meshed when the camera reaches it)
    }
    relit_.erase(relit_.begin(), relit_.begin() + static_cast<std::ptrdiff_t>(done));
}

TerrainGenerator::Spawn WorldRenderer::findSpawn(const worldgen::OverworldGenerator::ChunkMaker& finished) const { return startSpawnSearch(finished).get(); }

std::future<TerrainGenerator::Spawn> WorldRenderer::startSpawnSearch(worldgen::OverworldGenerator::ChunkMaker finished) const {
    auto found = std::make_shared<std::promise<TerrainGenerator::Spawn>>();
    std::future<TerrainGenerator::Spawn> result = found->get_future();
    if (!overworld_) {
        found->set_value(generator_.findSpawn());
        return result;
    }
    // On a worker, which is idle before the first chunk is asked for: the search makes chunks, and the generator's scratch of a
    // thread stays as long as the thread does (2.5 MB the main thread would keep for nothing on the Wii).
    const_cast<PriorityPool&>(pool_).submit(-1.0e9f, [this, found, finished = std::move(finished)] {
        try {
            const worldgen::OverworldGenerator::Spawn s = overworld_->findSpawn(finished);
            found->set_value({s.x, s.y, s.z});
        } catch (...) {
            found->set_exception(std::current_exception());
        }
    });
    return result;
}

// The ground of a loaded column is read from its blocks (leaves not counted): asking the generator works the density out block by block, for the
// mobs' spawning at every tick, and does not know what was built.
int WorldRenderer::surfaceHeight(int x, int z) const {
    if (const Chunk* c = level_.chunk({chunkOf(x), chunkOf(z)})) {
        const BlockRegistry& registry = models_.registry();
        FALCON_THREAD_LOCAL(kinds, std::vector<std::uint8_t>);  // (of each state: 0 not looked at yet, 1 passed through, 2 ground. The mobs' spawning asks for every chunk, every tick)
        FALCON_THREAD_LOCAL(kindsOf, const BlockRegistry*);
        if (kindsOf != &registry) kindsOf = &registry, kinds.clear();
        for (int y = c->top(x & 15, z & 15) - 1; y >= kMinY; --y) {
            if (!c->sections[static_cast<std::size_t>(sectionOf(y))]) {
                y = kMinY + sectionOf(y) * 16;  // (all air: on to the one below)
                continue;
            }
            const Block b = c->at(x & 15, y, z & 15);
            const std::size_t id = stateId(b);
            if (id >= kinds.size()) kinds.resize(registry.stateCount() + id + 1, 0);
            if (kinds[id] == 0) kinds[id] = (registry.state(b).flags & (kStateOpaqueCube | kStateFullCollision)) != 0 && !registry.type(b).name.ends_with("leaves") ? 2 : 1;
            if (kinds[id] == 2) return y;
        }
    }
    return overworld_ ? overworld_->surfaceHeightAt(x, z) : generator_.surfaceHeight(x, z);
}

void WorldRenderer::lightAt(int x, int y, int z, int& sky, int& block) const {
    sky = 15;
    block = 0;
    const Chunk* chunk = level_.chunk({chunkOf(x), chunkOf(z)});
    if (chunk == nullptr || !chunk->light) return;
    sky = chunk->light->skyAt(x & 15, y, z & 15);
    block = chunk->light->blockAt(x & 15, y, z & 15);
}

void WorldRenderer::lightAtWithCarried(int x, int y, int z, int& sky, int& block) const {
    lightAt(x, y, z, sky, block);
    if (heldLightLevel_ <= 0) return;
    const int half = kHeldLightSize / 2;  // the volume's corner is `half` blocks off the block it shines from (see setCarriedLight)
    const int cx = x - (heldLightX_ - half), cy = y - (heldLightY_ - half), cz = z - (heldLightZ_ - half);
    if (cx < 0 || cy < 0 || cz < 0 || cx >= kHeldLightSize || cy >= kHeldLightSize || cz >= kHeldLightSize) return;
    const std::size_t index = static_cast<std::size_t>(cx + kHeldLightSize * (cy + kHeldLightSize * cz));
    if (index < heldLightVolume_.size()) block = std::max(block, static_cast<int>(heldLightVolume_[index]) / 17);
}

}  // namespace falcon
