#include "falcon/world/mesher.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/util/thread_local.hpp"
#include "falcon/util/console.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/priority_pool.hpp"

#include "falcon/world/block_registry.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/light.hpp"
#include "falcon/worldgen/underground.hpp"

#include "falcon/platform/system_info.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <exception>
#include <deque>
#include <future>
#include <mutex>
#include <chrono>
#include <optional>
#include <type_traits>

namespace falcon {

namespace {
// FALCON_PROFILE_WORLDGEN=1: where a chunk's time goes in the pipeline, every 50 chunks (stderr). Phases nest (a run makes its terrain).
enum PipePhase { kPhTerrainStarts, kPhTerrain, kPhRunLoad, kPhRunStarts, kPhRunDecorate, kPhRunStructures, kPhRunAfter, kPhSpillWrite, kPhSpillRead, kPhAssemble, kPhCount };
std::atomic<long long> gPhaseMicros[kPhCount];
std::atomic<long> gPhaseCount[kPhCount];
bool pipeProfileOn() {
    static const bool on = std::getenv("FALCON_PROFILE_WORLDGEN") != nullptr;  // (at the first use: the Wii sets its environment in main)
    return on;
}
struct PhaseTimer {
    PipePhase phase;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    ~PhaseTimer() {
        if (!pipeProfileOn()) return;
        gPhaseMicros[phase] += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start).count();
        ++gPhaseCount[phase];
    }
};
void pipeProfileChunk() {
    static std::atomic<long> chunks{0};
    if (!pipeProfileOn() || ++chunks % 50 != 0) return;
    static const char* names[kPhCount] = {"terrain-starts", "terrain", "run-load", "run-starts", "run-decorate", "run-structures", "run-after", "spill-write", "spill-read", "assemble"};
    std::fprintf(stderr, "[pipeline profile] %ld chunks, ms per chunk:", chunks.load());
    for (int k = 0; k < kPhCount; ++k)
        std::fprintf(stderr, " %s %.1f (x%.2f)", names[k], static_cast<double>(gPhaseMicros[k]) / 1000.0 / static_cast<double>(chunks.load()), static_cast<double>(gPhaseCount[k]) / static_cast<double>(chunks.load()));
    std::fprintf(stderr, "\n");
}
}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// GeneratorStructureContext

GeneratorStructureContext::GeneratorStructureContext(const worldgen::OverworldGenerator& generator) : generator_(generator) {
    minY = generator.router().settings().minY;
    maxY = minY + generator.router().settings().height;
    seaLevel = generator.seaLevel();
}

worldgen::BiomeId GeneratorStructureContext::noiseBiome(int qx, int qy, int qz) { return generator_.biomeSource().noiseBiome(qx, qy, qz); }

float GeneratorStructureContext::finalDensity(int x, int y, int z) { return generator_.router().finalDensity().compute(x, y, z); }

int GeneratorStructureContext::baseHeight(int x, int z, bool oceanFloor) {
    const std::uint8_t* column = columnAt(x, z);
    for (int y = kMaxY - 1; y >= kMinY; --y) {
        const std::uint8_t c = column[y - kMinY];
        if (c == 1 || (!oceanFloor && c == 2)) return y + 1;
    }
    return minY;
}

bool GeneratorStructureContext::baseSolid(int x, int y, int z, bool oceanFloor) {
    if (y < kMinY || y >= kMaxY) return false;
    const std::uint8_t c = columnAt(x, z)[y - kMinY];
    return c == 1 || (!oceanFloor && c == 2);
}

const std::uint8_t* GeneratorStructureContext::columnAt(int x, int z) {
    const auto [it, made] = columns_.try_emplace({x, z});
    if (made) {
        // Only this column, and only its signs: the same values the chunk's volume has there.
        const int height = generator_.router().settings().height, bottom = generator_.router().settings().minY;
        worldgen::DensityVolume v;
        v.sizeX = 1, v.sizeY = height, v.sizeZ = 1, v.minX = x, v.minY = bottom, v.minZ = z;
        std::vector<float> density(static_cast<std::size_t>(height));
        generator_.router().finalDensity().fillVolume(v, density.data(), worldgen::DensityWant{.emptyFrom = bottom, .solidSigns = true});
        it->second.fill(0);
        for (int y = std::max(bottom, kMinY); y < std::min(bottom + height, kMaxY); ++y)
            it->second[static_cast<std::size_t>(y - kMinY)] = density[static_cast<std::size_t>(y - bottom)] > 0.0f ? 1 : (y < generator_.seaLevel() ? 2 : 0);
    }
    return it->second.data();
}

// ---------------------------------------------------------------------------------------------------------------
// The pipeline

namespace {

using Key = std::pair<int, int>;

// Made once per key, by whichever thread asks first; the others wait for it. Forgets the key used longest ago first (a chunk being
// loaded keeps asking for its neighbours' terrain: forgetting the oldest made the Wii make each terrain about 3 times).
template <class T>
class Cache {
public:
    explicit Cache(std::size_t cap) : cap_(cap) {}
    using Gone = std::vector<std::pair<Key, std::shared_future<std::shared_ptr<const T>>>>;
    void setCap(std::size_t cap) { spillAll(lowerCap(cap)); }  // (the least recently used go at once when it shrinks)
    // The same, but what goes is still to be handed to spillOne, and stays in memory until then.
    [[nodiscard]] Gone lowerCap(std::size_t cap) {
        Gone gone;
        const std::lock_guard<std::mutex> lock(mutex_);
        cap_ = cap;
        while (order_.size() > cap_) forgetOldest(gone);
        return gone;
    }
    void spillOne(const Key& key, const std::shared_future<std::shared_ptr<const T>>& future) {
        try {
            if (const std::shared_ptr<const T>& value = future.get()) spill(key, *value);
        } catch (...) {  // (one that failed to be made, or out of memory writing it: it is made again when asked for)
        }
    }
    [[nodiscard]] std::size_t cap() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return cap_;
    }
    // Where what is forgotten can go and come back from instead of being made again (FALCON_LOW_MEM: a file on the card). Set before use.
    std::function<void(const Key&, const T&)> spill;
    std::function<std::shared_ptr<const T>(const Key&)> unspill;
    template <class Make>
    std::shared_ptr<const T> get(const Key& key, Make&& make) { return get(key, make, true); }
    // Only what is here and done; asking does not count as a use.
    std::shared_ptr<const T> peek(const Key& key) {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto it = map_.find(key);
        if (it == map_.end() || it->second.first.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
        try {
            return it->second.first.get();
        } catch (...) {  // (it failed to be made)
            return nullptr;
        }
    }
    // The same, but null (at once) when another thread is making it: a worker makes what nobody has started before it waits.
    template <class Make>
    std::shared_ptr<const T> getUnlessBusy(const Key& key, Make&& make) { return get(key, make, false); }

private:
    template <class Make>
    std::shared_ptr<const T> get(const Key& key, Make& make, bool wait) {
        std::vector<std::pair<Key, std::shared_future<std::shared_ptr<const T>>>> gone;  // (written out after the lock is let go)
        std::shared_future<std::shared_ptr<const T>> result;
        std::optional<std::promise<std::shared_ptr<const T>>> promise;  // (only when this thread makes it: a promise allocates)
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (const auto it = map_.find(key); it != map_.end()) {
                order_.splice(order_.end(), order_, it->second.second);  // (now the last used)
                result = it->second.first;
                if (!wait && result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return nullptr;
            } else {
                result = promise.emplace().get_future().share();
                order_.push_back(key);
                map_.emplace(key, std::make_pair(result, std::prev(order_.end())));
                while (order_.size() > cap_) forgetOldest(gone);
            }
        }
        spillAll(gone);
        if (promise) {
            try {
                std::shared_ptr<const T> back = unspill ? unspill(key) : nullptr;
                promise->set_value(back ? std::move(back) : make());
            } catch (...) {
                promise->set_exception(std::current_exception());
                // Forgotten, so the next ask makes it again (out of memory on the Wii: else every chunk needing it failed for good).
                const std::lock_guard<std::mutex> lock(mutex_);
                if (const auto it = map_.find(key); it != map_.end() && it->second.first.valid() &&
                    it->second.first.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
                    order_.erase(it->second.second);
                    map_.erase(it);
                }
            }
        }
        return result.get();
    }

    void forgetOldest(std::vector<std::pair<Key, std::shared_future<std::shared_ptr<const T>>>>& gone) {
        const auto it = map_.find(order_.front());
        if (spill && it->second.first.valid() && it->second.first.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            gone.emplace_back(it->first, it->second.first);
        map_.erase(it);
        order_.pop_front();
    }
    void spillAll(const std::vector<std::pair<Key, std::shared_future<std::shared_ptr<const T>>>>& gone) {
        for (const auto& [key, future] : gone) spillOne(key, future);
    }

    std::size_t cap_;
    std::mutex mutex_;
    std::list<Key> order_;  // least recently used first
    std::map<Key, std::pair<std::shared_future<std::shared_ptr<const T>>, typename std::list<Key>::iterator>> map_;
};

using Starts = std::vector<std::shared_ptr<const StructureStart>>;
struct Run {  // what the feature run of one 3 x 3 wrote
    // 4 bytes a write (a run keeps ~6,000): x and z from the 3 x 3's corner (cx * 16 - 16), so 0..47, y from the bottom of the world, and which of
    // `blocks`. Writes outside the 3 x 3 or the world are dropped (no chunk reads them).
    struct Write {
        std::uint32_t x : 6, z : 6, y : 9, block : 11;
    };
    static_assert(sizeof(Write) == 4 && kMaxY - kMinY <= 512);
    using Writes = VertexPages<Write>;  // (2 KB pages: in one piece, 30 to 60 KB, a full Wii heap had no place for it and the chunk never came)
    std::vector<Block> blocks;
    void add(auto& to, int x, int y, int z, Block b) {
        if (y < kMinY || y >= kMaxY) return;
        if (last >= blocks.size() || blocks[last] != b) last = static_cast<std::size_t>(std::find(blocks.begin(), blocks.end(), b) - blocks.begin());
        if (last == blocks.size()) {
            if (last == 2048) return;  // ponytail: a run with 2,048 different blocks (they have ~100) loses the rest
            blocks.push_back(b);
        }
        to.push_back({static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), static_cast<std::uint32_t>(y - kMinY), static_cast<std::uint32_t>(last)});
    }
    std::size_t last = 0;  // (a place in `blocks`: the same one again, mostly)
    Writes writes;
    // The run's centre chunk's cells its structures placed, with what the run left there (x and z 0..15). generate() puts them back
    // after the neighbours' runs: those saw plain terrain where the structure stands (a tuff blob from the next chunk went through a
    // stronghold's portal frames), and in the game the structure is there before their ores and its blocks are not ore targets.
    std::vector<Write> owned;
    std::vector<Write> joins;  // of those, the fences, walls, panes and stairs at the chunk's border (DecorationRegion::borderJoins; `block`: unused)
    std::vector<DecorationRegion::Loot> loot;
    std::vector<DecorationRegion::Gateway> gateways;
};

struct Terrain {
    std::shared_ptr<const Chunk> chunk;
    worldgen::ChunkExtras extras;
    std::vector<worldgen::BiomeId> biomes;  // the distinct ones
};

// FALCON_LOW_MEM: a cache's entries it forgets, kept in one file (on the Wii's card) and read back instead of made again: a terrain is
// ~280 ms of generation on the Wii and a run more, while reading one back is a few ms; so the caches can be kept small. In this
// machine's own byte order, for this session only (the file is made anew each time). One file, not one per entry: FAT looks a name up
// by reading the whole folder. ponytail: the file only grows (~30 KB a chunk, ~30 MB an hour of walking); reuse the space if that shows.
class SpillFile {
public:
    bool open(const std::filesystem::path& path) {
        file_ = std::fopen(path.string().c_str(), "w+b");
        return file_ != nullptr;
    }
    ~SpillFile() {
        if (file_ != nullptr) std::fclose(file_);
        for (const auto& [key, bytes] : held_) s_heldBytes -= bytes.size();
    }
    void put(const Key& key, const std::vector<std::uint8_t>& bytes) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (file_ == nullptr || index_.contains(key) || held_.contains(key)) return;
        if (s_heldBytes + bytes.size() <= (keeping ? kInMemory : kInMemory * 2 / 5)) {
            try {
                held_.emplace(key, bytes);
                s_heldBytes += bytes.size();
                ++written_;
                return;
            } catch (const std::bad_alloc&) {  // (then to the card)
            }
        }
        if (std::fseek(file_, end_, SEEK_SET) != 0 || std::fwrite(bytes.data(), 1, bytes.size(), file_) != bytes.size()) return;
        index_.emplace(key, std::make_pair(end_, bytes.size()));
        end_ += static_cast<long>(bytes.size());
        ++written_;
    }
    bool get(const Key& key, std::vector<std::uint8_t>& bytes) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (const auto held = held_.find(key); held != held_.end()) {
            bytes = std::move(held->second);  // (it goes back to the cache, which hands it in again: room for the next trip)
            s_heldBytes -= bytes.size();
            held_.erase(held);
            ++read_;
            return true;
        }
        const auto it = index_.find(key);
        if (it == index_.end()) return false;
        bytes.resize(it->second.second);
        if (std::fseek(file_, it->second.first, SEEK_SET) != 0 || std::fread(bytes.data(), 1, bytes.size(), file_) != bytes.size()) return false;
        ++read_;
        return true;
    }
    [[nodiscard]] std::size_t written() const { return written_; }
    [[nodiscard]] std::size_t read() const { return read_; }
    [[nodiscard]] static std::size_t held() { return s_heldBytes; }
    std::atomic<bool> keeping{false};  // the dimension is being left

private:
    // What all the files together keep in memory first, most of it for a dimension being left, which lets go of ~250 at once on the main thread
    // (a trip on a New 3DS stood still for 36 s; that its card was the cause is likely, not shown).
#ifdef __3DS__
    static constexpr std::size_t kInMemory = 10 << 20;
#else
    static constexpr std::size_t kInMemory = 0;
#endif
    std::map<Key, std::vector<std::uint8_t>> held_;
    static inline std::atomic<std::size_t> s_heldBytes{0};
    std::mutex mutex_;
    std::FILE* file_ = nullptr;
    long end_ = 0;
    std::map<Key, std::pair<long, std::size_t>> index_;
    std::size_t written_ = 0, read_ = 0;
};

struct Bytes {  // plain values in and out of a byte vector
    std::vector<std::uint8_t> v;
    std::size_t at = 0;
    bool bad = false;
    template <class P>
    void put(const P& x) {
        static_assert(std::is_trivially_copyable_v<P>);
        const auto* b = reinterpret_cast<const std::uint8_t*>(&x);
        v.insert(v.end(), b, b + sizeof(P));
    }
    template <class P>
    void putVec(const std::vector<P>& x) {
        put(static_cast<std::uint32_t>(x.size()));
        const auto* b = reinterpret_cast<const std::uint8_t*>(x.data());
        v.insert(v.end(), b, b + x.size() * sizeof(P));
    }
    template <class P>
    void putPages(const VertexPages<P>& x) {  // (read back by getPages; as putVec writes it)
        put(static_cast<std::uint32_t>(x.size()));
        for (std::size_t i = 0; i < x.size(); i += x.kPage) putRaw(&x[i], std::min(x.kPage, x.size() - i) * sizeof(P));
    }
    template <class P>
    void getPages(VertexPages<P>& x) {
        const auto n = get<std::uint32_t>();
        if (bad || at + std::size_t{n} * sizeof(P) > v.size()) {
            bad = true;
            return;
        }
        for (std::uint32_t i = 0; i < n; ++i) x.push_back(get<P>());
    }
    void putRaw(const void* p, std::size_t n) { v.insert(v.end(), static_cast<const std::uint8_t*>(p), static_cast<const std::uint8_t*>(p) + n); }
    void putString(const std::string& x) {
        put(static_cast<std::uint32_t>(x.size()));
        putRaw(x.data(), x.size());
    }
    void getRaw(void* p, std::size_t n) {
        if (bad || at + n > v.size()) {
            bad = true;
            return;
        }
        std::memcpy(p, v.data() + at, n);
        at += n;
    }
    template <class P>
    P get() {
        P x{};
        getRaw(&x, sizeof(P));
        return x;
    }
    template <class P>
    void getVec(std::vector<P>& x) {
        const auto n = get<std::uint32_t>();
        if (bad || at + std::size_t{n} * sizeof(P) > v.size()) {
            bad = true;
            return;
        }
        x.resize(n);
        getRaw(x.data(), n * sizeof(P));
    }
    std::string getString() {
        const auto n = get<std::uint32_t>();
        if (bad || at + n > v.size()) {
            bad = true;
            return {};
        }
        std::string x(reinterpret_cast<const char*>(v.data() + at), n);
        at += n;
        return x;
    }
};

template <class L>
bool putLoot(Bytes& out, const std::vector<L>& loot) {
    out.put(static_cast<std::uint32_t>(loot.size()));
    for (const L& l : loot) {
        if (l.entity) return false;  // (an entity's NBT: not written; the entry is made again instead. Rare: a village's animals)
        out.put(l.x);
        out.put(l.y);
        out.put(l.z);
        out.putString(l.table);
    }
    return true;
}
template <class L>
void getLoot(Bytes& in, std::vector<L>& loot) {
    const auto n = in.get<std::uint32_t>();
    for (std::uint32_t i = 0; i < n && !in.bad; ++i) {
        L l;
        l.x = in.get<std::int32_t>();
        l.y = in.get<std::int32_t>();
        l.z = in.get<std::int32_t>();
        l.table = in.getString();
        loot.push_back(std::move(l));
    }
}
template <class G>
bool putGateways(Bytes& out, const std::vector<G>& gateways) {
    out.put(static_cast<std::uint32_t>(gateways.size()));
    for (const G& g : gateways) {
        out.put(g.x);
        out.put(g.y);
        out.put(g.z);
        for (const std::int32_t e : g.exit) out.put(e);
        out.put(static_cast<std::uint8_t>(g.exact));
    }
    return true;
}
template <class G>
void getGateways(Bytes& in, std::vector<G>& gateways) {
    const auto n = in.get<std::uint32_t>();
    for (std::uint32_t i = 0; i < n && !in.bad; ++i) {
        G g;
        g.x = in.get<std::int32_t>();
        g.y = in.get<std::int32_t>();
        g.z = in.get<std::int32_t>();
        for (std::int32_t& e : g.exit) e = in.get<std::int32_t>();
        g.exact = in.get<std::uint8_t>() != 0;
        gateways.push_back(std::move(g));
    }
}

bool writeTerrain(const Terrain& t, Bytes& out) {
    if (!t.chunk || t.chunk->light) return false;
    for (const SectionPtr& s : t.chunk->sections) {
        if (!s) {
            out.put(std::uint8_t{0});
            continue;
        }
        out.put(static_cast<std::uint8_t>(static_cast<int>(s->packing) + 1));
        out.put(s->uniform);
        if (s->packing == Packing::Uniform) continue;
        out.putVec(s->palette);
        out.putRaw(s->data.get(), packingBytes(s->packing));
    }
    out.put(static_cast<std::uint8_t>(t.chunk->biomes ? 1 : 0));
    if (t.chunk->biomes) out.put(t.chunk->biomes->ids);
    out.put(t.extras.biomes.ids);
    out.put(t.extras.heightmaps);
    out.putVec(t.extras.fluidUpdates);
    if (!putLoot(out, t.extras.loot)) return false;
    if (!putGateways(out, t.extras.gateways)) return false;
    out.putVec(t.biomes);
    return true;
}
std::shared_ptr<const Terrain> readTerrain(Bytes& in) {
    auto t = std::make_shared<Terrain>();
    auto chunk = std::make_shared<Chunk>();
    for (SectionPtr& s : chunk->sections) {
        const auto kind = in.get<std::uint8_t>();
        if (kind == 0) continue;
        const auto packing = static_cast<Packing>(kind - 1);
        const auto uniform = in.get<Block>();
        if (packing == Packing::Uniform) {
            s = uniformSection(uniform);
            continue;
        }
        auto d = std::make_shared<SectionData>();
        d->packing = packing;
        d->uniform = uniform;
        in.getVec(d->palette);
        const std::size_t n = packingBytes(packing);
        d->data = std::make_unique<std::uint8_t[]>(n);
        in.getRaw(d->data.get(), n);
        s = std::move(d);
    }
    if (in.get<std::uint8_t>() != 0) {
        auto grid = std::make_shared<BiomeGrid>();
        grid->ids = in.get<decltype(grid->ids)>();
        chunk->biomes = std::move(grid);
    }
    t->chunk = std::move(chunk);
    t->extras.biomes.ids = in.get<decltype(t->extras.biomes.ids)>();
    t->extras.heightmaps = in.get<worldgen::ChunkHeightmaps>();
    in.getVec(t->extras.fluidUpdates);
    getLoot(in, t->extras.loot);
    getGateways(in, t->extras.gateways);
    in.getVec(t->biomes);
    return in.bad ? nullptr : t;
}

bool writeRun(const Run& r, Bytes& out) {
    out.putVec(r.blocks);
    out.putPages(r.writes);
    out.putVec(r.owned);
    out.putVec(r.joins);
    if (!putLoot(out, r.loot)) return false;
    return putGateways(out, r.gateways);
}
std::shared_ptr<const Run> readRun(Bytes& in) {
    auto r = std::make_shared<Run>();
    in.getVec(r->blocks);
    in.getPages(r->writes);
    in.getVec(r->owned);
    in.getVec(r->joins);
    getLoot(in, r->loot);
    getGateways(in, r->gateways);
    return in.bad ? nullptr : r;
}

// What goes to or comes from a file, in one buffer kept by each thread: made afresh it was up to 200 KB at a time out of the Wii's heap.
Bytes& spillBytes() {
    FALCON_THREAD_LOCAL(bytes, Bytes);
    bytes.v.clear();
    bytes.at = 0;
    bytes.bad = false;
    return bytes;
}

// Hooks a cache up to its file.
template <class T, class Write, class Read>
void spillTo(Cache<T>& cache, SpillFile& file, Write write, Read read) {
    cache.spill = [&file, write](const Key& key, const T& value) {
        PhaseTimer timer{kPhSpillWrite};
        Bytes& out = spillBytes();
        if (write(value, out)) file.put(key, out.v);
    };
    cache.unspill = [&file, read](const Key& key) -> std::shared_ptr<const T> {
        PhaseTimer timer{kPhSpillRead};
        Bytes& in = spillBytes();
        if (!file.get(key, in.v)) return nullptr;
        return read(in);
    };
}

}  // namespace

struct WorldPipeline::Impl {
    worldgen::OverworldGenerator* generator = nullptr;
    const BlockRegistry* registry = nullptr;
    std::int64_t seed = 0;
    std::shared_ptr<const CollisionShapes> shapes;
    std::shared_ptr<const BlockSupport> support;
    std::unique_ptr<BlockTags> tags;
    std::unique_ptr<StructureSystem> structures;
    std::unique_ptr<FeatureSet> features;
    std::shared_ptr<worldgen::Underground> carvers;  // (the generator keeps them too: another pipeline of the same generator puts its own there, and may go first)
    std::function<bool(std::string&)> loadSets;  // (structures and features: made again by wake() after park() let them go)
    int reach = 0;
    bool neighbours = true;  // (see create())
    // FALCON_LOW_MEM: 2048 (the ~30 x 30 chunks round the player that are asked about fit twice); at 16384 it grew as long as one walked.
    static std::size_t startsCap() { return std::getenv("FALCON_LOW_MEM") != nullptr ? 2048 : 16384; }
    Cache<Starts> starts{startsCap()};
    // FALCON_LOW_MEM: 128 (~9 MB with the packed runs; RD 4 heap 64 MB). ponytail: at render distance 6+ that cap re-makes chunks
    // (decoration 30 -> 69 ms a chunk); 256 fixes it for +8 MB. Size it from the render distance if a console needs RD 6.
#ifdef FALCON_CONSOLE
    // 40 was tried (2026-12-23): 1.1 MB less, but three times as many read back from the card (1,847 in a 255 s walk at render distance 6)
    // and chunks 3 % slower. 160 left the heap in holes. ponytail: with FALCON_DRAFTS=0 the spawn area wants ~155: a quarter are read back.
    // 112 since the runs see each other (0.26.0, a ring more of them round the player): with 80 a 120 s walk at render distance 4 read 456 back, with 112 21, for 0.4 MB.
    static std::size_t chunkCap() { return 112; }  // (a console: the Wii's ~63 MB of heap; a terrain is ~16 KB, a run ~35 KB)
    // 256: the terrain round the spawn area is ~225 chunks (a chunk shown needs its neighbours decorated, and each of those the
    // terrain 3 x 3 round it); at 160 a fifth of the terrains were made twice (~280 ms each).
    static std::size_t terrainCap() { return 256; }
#else
    static std::size_t chunkCap() { return std::getenv("FALCON_LOW_MEM") != nullptr ? 128 : 700; }
    static std::size_t terrainCap() { return chunkCap(); }
#endif
    Cache<Terrain> terrain{terrainCap()};
    Cache<Run> runs{chunkCap()};
    SpillFile terrainFile, runFile;  // (the caches' hooks write to them; a cache does not write as it is destroyed)

    // Lets go of a cache's oldest beyond `cap`; on a New 3DS another thread writes them to the card, each let go as it is written (the main thread doing
    // it stood still for 21 s, and all of them kept until the last ended the game out of memory, 2026-12-25).
    // ponytail: one asked for again before it is written is made again.
    std::mutex spillsMutex;
    std::deque<std::function<void()>> spills;
    std::atomic<bool> dropSpills{false};
    std::future<void> spilling;
    bool spillsRunning = false;
    template <class T>
    void shrink(Cache<T>& cache, std::size_t cap, bool leaving) {
#ifdef __3DS__
        auto gone = cache.lowerCap(cap);
        if (gone.empty()) return;
        const std::lock_guard<std::mutex> lock(spillsMutex);
        for (auto& [key, future] : gone) {
            spills.push_back([this, &cache, leaving, key = key, future = std::move(future)] {
                terrainFile.keeping = runFile.keeping = leaving;
                cache.spillOne(key, future);
                terrainFile.keeping = runFile.keeping = false;
            });
        }
        if (std::exchange(spillsRunning, true)) return;
        try { spilling = std::async(std::launch::async, [this] {
            for (;;) {
                std::function<void()> next;
                {
                    const std::lock_guard<std::mutex> l(spillsMutex);
                    if (spills.empty() || dropSpills) {
                        spills.clear();
                        spillsRunning = false;
                        return;
                    }
                    next = std::move(spills.front());
                    spills.pop_front();
                }
                next();
            }
        }); } catch (const std::exception&) {  // (no thread for it: they are made again when asked for)
            spills.clear();
            spillsRunning = false;
        }
#else
        terrainFile.keeping = runFile.keeping = leaving;
        cache.setCap(cap);
        terrainFile.keeping = runFile.keeping = false;
#endif
    }

    std::shared_ptr<const Starts> startsOf(int cx, int cz) {
        return starts.get({cx, cz}, [&] { return makeStarts(cx, cz); });
    }
    std::shared_ptr<const Starts> makeStarts(int cx, int cz) {
        GeneratorStructureContext context(*generator);
        auto made = std::make_shared<const Starts>(structures->createStarts(cx, cz, context));
        return made;
    }
    // What structuresAt answers from, by chunk: natural spawning asks it many times a tick, and startsReaching looks at 289 chunks each time.
    struct Reaching {
        int structure;
        BoundingBox box;
        std::vector<BoundingBox> pieces;  // (those in the chunk's column)
    };
    std::map<std::pair<int, int>, std::vector<Reaching>> columns;
    std::mutex columnsMutex;

    std::vector<Reaching> makeColumn(int cx, int cz) {
        const BoundingBox column{cx * 16, std::numeric_limits<int>::min(), cz * 16, cx * 16 + 15, std::numeric_limits<int>::max(), cz * 16 + 15};
        std::vector<Reaching> reaching;
        for (const auto& start : startsReaching(cx, cz, column)) {
            Reaching& r = reaching.emplace_back(Reaching{start->structure, start->box, {}});
            for (const auto& piece : start->pieces) {
                if (piece->box.intersects(column)) r.pieces.push_back(piece->box);
            }
        }
        return reaching;
    }
    std::vector<std::pair<std::string, bool>> structuresIn(const std::vector<Reaching>& column, int x, int y, int z) const {
        std::vector<std::pair<std::string, bool>> out;
        for (const Reaching& r : column) {
            if (!r.box.isInside(x, y, z)) continue;
            const bool inPiece = std::any_of(r.pieces.begin(), r.pieces.end(), [&](const BoundingBox& b) { return b.isInside(x, y, z); });
            out.emplace_back(structures->structureName(r.structure), inPiece);
        }
        return out;
    }
    // (with columnsMutex held)
    std::vector<Reaching>& keepColumn(int cx, int cz, std::vector<Reaching> made) {
        if (columns.size() >= 512) {  // (more than the chunks mobs spawn in, 17 x 17)
            std::erase_if(columns, [&](const auto& c) { return std::max(std::abs(c.first.first - cx), std::abs(c.first.second - cz)) > 16; });
            if (columns.size() >= 512) columns.clear();
        }
        return columns.insert_or_assign(std::pair{cx, cz}, std::move(made)).first->second;
    }

    // Has another thread make a chunk's column (the starts round it take up to seconds on a console). Main thread only, which never waits here for
    // that thread: on a 3DS one of the same priority runs only once a chunk worker is through with its job, so what it holds, or its end, can be
    // seconds away.
    std::future<void> startsAhead;
    std::atomic<bool> stopAhead{false};
    std::vector<std::pair<int, int>> wanted;  // (columnsMutex)
    bool makingWanted = false;                // (columnsMutex)
    std::unique_ptr<PriorityPool> aside;      // (startsAhead's thread, kept from the first column on)
    void wantColumn(int cx, int cz) {
        {
            const std::unique_lock<std::mutex> l(columnsMutex, std::try_to_lock);
            if (!l) return;  // (asked for again)
            if (wanted.size() < 64 && std::find(wanted.begin(), wanted.end(), std::pair{cx, cz}) == wanted.end()) wanted.emplace_back(cx, cz);
            if (makingWanted || (startsAhead.valid() && startsAhead.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) return;
            makingWanted = true;
        }
        try { if (!aside) aside = std::make_unique<PriorityPool>(1); startsAhead = aside->ask([this] {
            for (;;) {
                std::pair<int, int> at;
                {
                    const std::lock_guard<std::mutex> l(columnsMutex);
                    if (wanted.empty() || stopAhead) {
                        wanted.clear();
                        makingWanted = false;
                        return;
                    }
                    at = wanted.front();
                }
                std::optional<std::vector<Reaching>> made;
                try {
                    for (int z = at.second - reach; z <= at.second + reach; ++z)
                        for (int x = at.first - reach; x <= at.first + reach && !stopAhead; ++x) (void)starts.getUnlessBusy({x, z}, [&] { return makeStarts(x, z); });
                    if (!stopAhead) made = makeColumn(at.first, at.second);
                } catch (const std::exception&) {  // (no room: asked for again later)
                }
                const std::lock_guard<std::mutex> l(columnsMutex);
                try {
                    if (made) keepColumn(at.first, at.second, std::move(*made));
                } catch (const std::bad_alloc&) {
                }
                std::erase(wanted, at);
            }
        }); } catch (const std::exception&) {  // (no thread for it: asked for again later)
            const std::lock_guard<std::mutex> l(columnsMutex);
            makingWanted = false;
        }
    }
    // The starts whose pieces reach `box`.
    Starts startsReaching(int cx, int cz, const BoundingBox& box) {
        // (first the ones nobody is making, then wait for the rest)
        const int side = 2 * reach + 1;
        std::vector<std::shared_ptr<const Starts>> found(static_cast<std::size_t>(side) * static_cast<std::size_t>(side));
        for (int sz = cz - reach; sz <= cz + reach; ++sz) {
            for (int sx = cx - reach; sx <= cx + reach; ++sx) {
                found[static_cast<std::size_t>((sz - cz + reach) * side + (sx - cx + reach))] = starts.getUnlessBusy({sx, sz}, [&] { return makeStarts(sx, sz); });
            }
        }
        Starts out;
        for (int sz = cz - reach; sz <= cz + reach; ++sz) {
            for (int sx = cx - reach; sx <= cx + reach; ++sx) {
                std::shared_ptr<const Starts>& here = found[static_cast<std::size_t>((sz - cz + reach) * side + (sx - cx + reach))];
                if (!here) here = startsOf(sx, sz);
                for (const auto& start : *here) {
                    if (start->box.intersects(box)) out.push_back(start);
                }
            }
        }
        return out;
    }
    // `wait` false: null at once if another thread is making it (see Cache::getUnlessBusy).
    std::shared_ptr<const Terrain> terrainOf(int cx, int cz, bool wait = true);
    std::shared_ptr<const Run> runOf(int cx, int cz, bool wait = true);
};

namespace {
// The starts near the chunk this thread is making the terrain of (read by the density adjustment, which runs inside the generator).
const Starts*& tNear() {
    FALCON_THREAD_LOCAL(value, const Starts*);
    return value;
}
const StructureSystem*& tStructures() {
    FALCON_THREAD_LOCAL(value, const StructureSystem*);
    return value;
}
// A worker's decoration region (one a thread, shared by the chunks' runs and the far terrain's structures; its 1.7 MB of blocks also by the light).
DecorationRegion& workerRegion() {
    FALCON_THREAD_LOCAL(region, std::unique_ptr<DecorationRegion>);
    if (!region) region = std::make_unique<DecorationRegion>();
    region->keepBlocksIn(reinterpret_cast<Block*>(workerScratch(DecorationRegion::kBlocks * sizeof(Block))));
    return *region;
}
}  // namespace

std::shared_ptr<const Terrain> WorldPipeline::Impl::terrainOf(int cx, int cz, bool wait) {
    const auto make = [&] {
        // (the starts first: working them out uses this thread's density scratch, which the generator is about to fill)
        std::optional<PhaseTimer> startsTimer{PhaseTimer{kPhTerrainStarts}};
        const Starts near = startsReaching(cx, cz, {cx * 16 - 12, kMinY, cz * 16 - 12, cx * 16 + 27, kMaxY, cz * 16 + 27});
        startsTimer.reset();
        PhaseTimer timer{kPhTerrain};
        auto t = std::make_shared<Terrain>();
        tNear() = &near;
        tStructures() = structures.get();
        struct Unset {  // (also when generate() throws, out of memory on the Wii: else the next terrain this thread makes, of any
            ~Unset() { tNear() = nullptr; }  // dimension, beardified with this `near` long gone)
        } unset;
        t->chunk = generator->generate(cx, cz, t->extras);
        for (const std::uint8_t id : t->extras.biomes.ids) {
            if (std::find(t->biomes.begin(), t->biomes.end(), id) == t->biomes.end()) t->biomes.push_back(id);
        }
        return std::shared_ptr<const Terrain>(std::move(t));
    };
    return wait ? terrain.get({cx, cz}, make) : terrain.getUnlessBusy({cx, cz}, make);
}

std::shared_ptr<const Run> WorldPipeline::Impl::runOf(int cx, int cz, bool wait) {
    const auto make = [&] {
        // The runs beside it that come first, by turn. (They ask for runs of an earlier turn still, never the other way round: no two wait for each other.)
        std::vector<std::pair<std::array<int, 2>, std::shared_ptr<const Run>>> before;
        if (neighbours) {
            for (int turn = 0; turn < runTurn(cx, cz); ++turn) {
                for (int i = 0; i < 9; ++i) {
                    const int x = cx + i % 3 - 1, z = cz + i / 3 - 1;
                    if (runTurn(x, z) == turn && runSees(cx, cz, x, z)) before.push_back({{x, z}, runOf(x, z, false)});  // (first the ones nobody is making)
                }
            }
            for (auto& [at, run] : before)
                if (!run) run = runOf(at[0], at[1]);
        }
        for (int i = 0; i < 9; ++i) (void)terrainOf(cx + i % 3 - 1, cz + i / 3 - 1, false);
        DecorationRegion* region = &workerRegion();
        std::array<std::shared_ptr<const Terrain>, 9> around;  // (kept alive while the region points into them)
        std::array<const Chunk*, 9> chunks{};
        std::array<const std::int16_t*, 9> floors{}, surfaces{};
        std::vector<worldgen::BiomeId> nearby;
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const std::size_t i = static_cast<std::size_t>((dx + 1) + 3 * (dz + 1));
                around[i] = terrainOf(cx + dx, cz + dz);
                const Terrain& t = *around[i];
                chunks[i] = t.chunk.get();
                floors[i] = t.extras.heightmaps.oceanFloor.data();
                surfaces[i] = t.extras.heightmaps.worldSurface.data();
                for (const worldgen::BiomeId b : t.biomes) {
                    if (std::find(nearby.begin(), nearby.end(), b) == nearby.end()) nearby.push_back(b);
                }
            }
        }
        std::optional<PhaseTimer> phase{PhaseTimer{kPhRunLoad}};
        region->loadSections(cx, cz, chunks, surfaces, floors);
        for (const auto& [at, run] : before)
            for (const Run::Write& w : run->writes)
                region->setBefore(at[0] * 16 - 16 + static_cast<int>(w.x), static_cast<int>(w.y) + kMinY, at[1] * 16 - 16 + static_cast<int>(w.z), run->blocks[w.block]);
        before = {};
        phase.reset(), phase.emplace(PhaseTimer{kPhRunStarts});
        const Starts reaching = startsReaching(cx, cz, {cx * 16, kMinY, cz * 16, cx * 16 + 15, kMaxY - 1, cz * 16 + 15});
        phase.reset(), phase.emplace(PhaseTimer{kPhRunDecorate});
        const auto biomeAt = [this](int x, int y, int z) { return generator->biomeAtNear(x, y, z); };  // (the columns round here are cached)
        const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)> placeFeature = [&](const std::string& name, WorldgenRandom& r, int x, int y, int z) {
            return features->placeNamed(name, *region, r, x, y, z, biomeAt);
        };
        std::vector<std::pair<std::size_t, std::size_t>> structureWrites;  // (ranges of region->writes())
        features->decorate(*region, seed, nearby, biomeAt, [&](int step, WorldgenRandom& random, std::int64_t decorationSeed) {
            if (reaching.empty()) return;
            const std::size_t before = region->writes().size();
            PhaseTimer structuresTimer{kPhRunStructures};
            structures->placeStep(step, *region, random, decorationSeed, reaching, biomeAt, placeFeature);
            if (region->writes().size() > before) structureWrites.emplace_back(before, region->writes().size());
        });
        phase.reset(), phase.emplace(PhaseTimer{kPhRunAfter});
        auto run = std::make_shared<Run>();
        {
            std::vector<std::uint32_t> seen;  // (x, z, y) packed: each cell once
            for (const auto& [from, to] : structureWrites) {
                for (std::size_t k = from; k < to; ++k) {
                    const DecorationRegion::Write& w = region->writes()[k];
                    if (w.x >> 4 != cx || w.z >> 4 != cz) continue;
                    const std::uint32_t key = (static_cast<std::uint32_t>(w.x & 15) << 28) | (static_cast<std::uint32_t>(w.z & 15) << 24) | static_cast<std::uint32_t>(w.y - kMinY);
                    seen.push_back(key);
                }
            }
            std::sort(seen.begin(), seen.end());
            seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
            run->owned.reserve(seen.size());
            for (const std::uint32_t key : seen) {
                const int lx = static_cast<int>(key >> 28), lz = static_cast<int>((key >> 24) & 15), y = static_cast<int>(key & 0xFFFFFF) + kMinY;
                run->add(run->owned, lx, y, lz, region->get(cx * 16 + lx, y, cz * 16 + lz));
            }
        }
        for (const auto& [x, y, z] : region->borderJoins()) {
            if (x >> 4 == cx && z >> 4 == cz && y >= kMinY && y < kMaxY) run->joins.push_back({static_cast<std::uint32_t>(x & 15), static_cast<std::uint32_t>(z & 15), static_cast<std::uint32_t>(y - kMinY), 0});
        }
        run->loot = region->loot();
        run->gateways = region->gateways();
        const int x0 = cx * 16 - 16, z0 = cz * 16 - 16;
        const auto inside = [&](const DecorationRegion::Write& w) { return w.x >= x0 && w.x < x0 + 48 && w.z >= z0 && w.z < z0 + 48; };
        for (const DecorationRegion::Write& w : region->writes()) {
            if (inside(w)) run->add(run->writes, w.x - x0, w.y, w.z - z0, w.block);
        }
        run->blocks.shrink_to_fit();
        return std::shared_ptr<const Run>(std::move(run));
    };
    return wait ? runs.get({cx, cz}, make) : runs.getUnlessBusy({cx, cz}, make);
}

namespace {
// A region of the live world: the 3 x 3 chunks round (cx, cz) as they are now (an unloaded one is air), with heightmaps worked out from
// the blocks. ponytail: OCEAN_FLOOR_WG is "the highest block that is not air or a fluid" here, not the collision shape's rule.
struct LiveRegion {
    std::array<std::vector<Block>, 9> flat;
    std::array<std::array<std::int16_t, 256>, 9> surface{}, floor{};
    bool load(DecorationRegion& region, const BlockRegistry& registry, int cx, int cz, const WorldPipeline::ChunkReader& read) {
        std::array<const Block*, 9> blocks{};
        std::array<const std::int16_t*, 9> surfaces{}, floors{};
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                const std::size_t i = static_cast<std::size_t>((dx + 1) + 3 * (dz + 1));
                const Chunk* c = read(cx + dx, cz + dz);
                if (c == nullptr) {
                    if (dx == 0 && dz == 0) return false;
                    continue;
                }
                flat[i].resize(static_cast<std::size_t>(kWorldHeight) * 256);
                for (int sy = 0; sy < kSectionCount; ++sy) {
                    Block* dst = flat[i].data() + static_cast<std::ptrdiff_t>(sy) * kSectionVolume;
                    if (const SectionPtr& s = c->sections[static_cast<std::size_t>(sy)]) s->decode(dst);
                    else std::fill(dst, dst + kSectionVolume, Block::Air);
                }
                for (int col = 0; col < 256; ++col) {
                    surface[i][static_cast<std::size_t>(col)] = static_cast<std::int16_t>(kMinY);
                    floor[i][static_cast<std::size_t>(col)] = static_cast<std::int16_t>(kMinY);
                    bool haveSurface = false;
                    for (int y = kMaxY - 1; y >= kMinY; --y) {
                        const Block b = flat[i][(static_cast<std::size_t>(y - kMinY) * 16 + static_cast<std::size_t>(col >> 4)) * 16 + static_cast<std::size_t>(col & 15)];
                        if (registry.isAir(b)) continue;
                        if (!haveSurface) {
                            surface[i][static_cast<std::size_t>(col)] = static_cast<std::int16_t>(y + 1);
                            haveSurface = true;
                        }
                        if (!registry.state(b).has(kStateLiquid) && !registry.state(b).has(kStateWater)) {
                            floor[i][static_cast<std::size_t>(col)] = static_cast<std::int16_t>(y + 1);
                            break;
                        }
                    }
                }
                blocks[i] = flat[i].data();
                surfaces[i] = surface[i].data();
                floors[i] = floor[i].data();
            }
        }
        region.load(cx, cz, blocks, surfaces, floors);
        return true;
    }
};
}  // namespace

const StructureSystem& WorldPipeline::structures() const { return *impl_->structures; }

void WorldPipeline::settle() {
    std::string error;
    (void)wake(error);  // (a trip that failed: the dimension left is back)
#ifdef FALCON_CONSOLE  // (FALCON_LOW_MEM on a PC keeps its own caps: 128 already)
    // The spawn area wanted ~225 terrains at once; walking about at render distance 3 wants the band at the edge of what is loaded, which
    // the most recent 128 hold (~2.5 MB less). ponytail: fixed for render distance 3; size it from the render distance if the Wii's changes.
    impl_->shrink(impl_->terrain, 128, false);
#else
    impl_->terrain.setCap(Impl::terrainCap());  // (back from park())
#endif
    impl_->shrink(impl_->runs, Impl::chunkCap(), false);
    if (const char* cap = std::getenv("FALCON_RUN_CAP")) impl_->runs.setCap(static_cast<std::size_t>(std::atoi(cap)));
    if (const char* cap = std::getenv("FALCON_SETTLE_TERRAIN_CAP")) impl_->terrain.setCap(static_cast<std::size_t>(std::atoi(cap)));
}

void WorldPipeline::stopAhead() {
    impl_->stopAhead = true;
    if (impl_->startsAhead.valid()) impl_->startsAhead.get();
    impl_->stopAhead = false;
}

void WorldPipeline::park() {
    stopAhead();
    impl_->shrink(impl_->terrain, 0, true);
    impl_->shrink(impl_->runs, 0, true);
    if (std::getenv("FALCON_LOW_MEM") != nullptr) {  // (and the plans of the starts and caves, ~1.5 MB on the Wii)
        impl_->starts.setCap(0);
        const std::lock_guard<std::mutex> lock(impl_->columnsMutex);
        impl_->columns.clear();
        if (impl_->carvers) impl_->carvers->forgetPlans();
    }
}

void WorldPipeline::finishParking() {
    if (impl_->spilling.valid()) impl_->spilling.wait();
}

void WorldPipeline::release() {
    // FALCON_LOW_MEM: the structures and features of a dimension the player has left (the Overworld's: ~5 MB on the Wii, most of it the
    // village pieces their pools hold); wake() reads them again. ponytail: a few seconds more on the way back.
#ifdef __3DS__
    return;  // (a New 3DS keeps them, with ~40 MB to spare: reading them again was 5 to 15 s of every trip back)
#endif
    if (std::getenv("FALCON_LOW_MEM") == nullptr) return;
    impl_->features.reset();
    impl_->structures.reset();
}

bool WorldPipeline::wake(std::string& error) {
    impl_->starts.setCap(Impl::startsCap());
    if (impl_->terrain.cap() == 0) {  // (back from park(): the caches as for the first load, until settle())
        impl_->terrain.setCap(Impl::terrainCap());
        impl_->runs.setCap(Impl::chunkCap());
    }
    if (impl_->structures) return true;
    return impl_->loadSets(error);
}

std::vector<std::pair<std::string, bool>> WorldPipeline::structuresAt(int x, int y, int z) const {
    Impl& m = *impl_;
    const int cx = x >> 4, cz = z >> 4;
    const std::lock_guard<std::mutex> lock(m.columnsMutex);
    const auto found = m.columns.find({cx, cz});
    return m.structuresIn(found != m.columns.end() ? found->second : m.keepColumn(cx, cz, m.makeColumn(cx, cz)), x, y, z);
}

std::optional<std::vector<std::pair<std::string, bool>>> WorldPipeline::structuresSoonAt(int x, int y, int z) const {
    static const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
    if (!lowMemory) return structuresAt(x, y, z);
    {
        const std::unique_lock<std::mutex> lock(impl_->columnsMutex, std::try_to_lock);
        if (!lock) return std::nullopt;
        if (const auto found = impl_->columns.find({x >> 4, z >> 4}); found != impl_->columns.end()) return impl_->structuresIn(found->second, x, y, z);
    }
    impl_->wantColumn(x >> 4, z >> 4);
    return std::nullopt;
}

std::optional<StructureSystem::Located> WorldPipeline::locate(const std::vector<int>& wanted, int x, int y, int z, int radius,
                                                              const std::function<bool(const StructureSystem::Located&)>& skip) const {
    GeneratorStructureContext context(*impl_->generator);
    return impl_->structures->locate(wanted, x, y, z, context, radius, skip);
}

bool WorldPipeline::placeFeature(const std::string& name, int x, int y, int z, const ChunkReader& read, std::vector<DecorationRegion::Write>& out) const {
    return placeFeatures(x, z, {{name, x, y, z}}, {}, read, out) > 0;
}

int WorldPipeline::placeFeatures(int centerX, int centerZ, const std::vector<Placement>& placements, const std::vector<DecorationRegion::Write>& before, const ChunkReader& read,
                                 std::vector<DecorationRegion::Write>& out) const {
    const Impl& m = *impl_;
    auto region = std::make_unique<DecorationRegion>();
    LiveRegion live;
    if (!live.load(*region, *m.registry, centerX >> 4, centerZ >> 4, read)) return 0;
    region->setWorldSeed(m.seed);
    for (const DecorationRegion::Write& w : before) region->set(w.x, w.y, w.z, w.block);
    WorldgenRandom random;
    random.setSeed(static_cast<std::int64_t>(std::chrono::steady_clock::now().time_since_epoch().count()));  // (the level's own random)
    const auto biomeAt = [&m](int bx, int by, int bz) { return m.generator->biomeAt(bx, by, bz); };
    int placed = 0;
    for (const Placement& p : placements) placed += m.features->placeConfigured(p.feature, *region, random, p.x, p.y, p.z, biomeAt) ? 1 : 0;
    out = region->writes();
    return placed;
}

bool WorldPipeline::placeStructure(int structure, int x, int z, const ChunkReader& read, std::vector<DecorationRegion::Write>& out, std::string& error) const {
    const Impl& m = *impl_;
    GeneratorStructureContext context(*m.generator);
    context.anyBiome = true;
    const auto start = m.structures->generateStart(structure, x >> 4, z >> 4, context);
    if (!start) {
        error = "commands.place.structure.failed";
        return false;
    }
    return placeStarted(*start, start, read, out, error);
}

bool WorldPipeline::placeJigsaw(const std::string& pool, const std::string& target, int depth, const std::array<int, 3>& at, const ChunkReader& read, std::vector<DecorationRegion::Write>& out,
                                std::string& error, bool keepJigsaws) const {
    GeneratorStructureContext context(*impl_->generator);
    const auto start = impl_->structures->jigsawAt(pool, target, depth, at, context, keepJigsaws);
    error = "commands.place.jigsaw.failed";
    return start && placeStarted(*start, nullptr, read, out, error);
}

bool WorldPipeline::placeTemplate(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, float integrity, const ChunkReader& read, std::vector<DecorationRegion::Write>& out,
                                  std::string& error) const {
    const auto start = impl_->structures->templateAt(name, at, rotation, mirror, integrity);
    error = "commands.place.template.invalid";
    return start && placeStarted(*start, nullptr, read, out, error);
}

// The pieces of a start in every chunk they cover, all of which must be loaded. `stepped`: a structure's start, which goes in by its decoration step.
bool WorldPipeline::placeStarted(const StructureStart& start, const std::shared_ptr<const StructureStart>& stepped, const ChunkReader& read, std::vector<DecorationRegion::Write>& out, std::string& error) const {
    const Impl& m = *impl_;
    const int cx0 = start.box.minX >> 4, cz0 = start.box.minZ >> 4, cx1 = start.box.maxX >> 4, cz1 = start.box.maxZ >> 4;
    for (int cz = cz0; cz <= cz1; ++cz) {
        for (int cx = cx0; cx <= cx1; ++cx) {
            if (read(cx, cz) == nullptr) {
                error = "argument.pos.unloaded";
                return false;
            }
        }
    }
    const auto biomeAt = [&m](int bx, int by, int bz) { return m.generator->biomeAt(bx, by, bz); };
    const std::vector<std::shared_ptr<const StructureStart>> starts{stepped};
    for (int cz = cz0; cz <= cz1; ++cz) {
        for (int cx = cx0; cx <= cx1; ++cx) {
            auto region = std::make_unique<DecorationRegion>();
            LiveRegion live;
            if (!live.load(*region, *m.registry, cx, cz, read)) continue;
            region->setWorldSeed(m.seed);
            WorldgenRandom random;
            const std::int64_t decorationSeed = random.setDecorationSeed(m.seed, cx * 16, cz * 16);
            const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)> placeFeature = [&](const std::string& n, WorldgenRandom& r, int px, int py, int pz) {
                return m.features->placeNamed(n, *region, r, px, py, pz, biomeAt);
            };
            for (int step = 0; step < 11 && stepped; ++step) m.structures->placeStep(step, *region, random, decorationSeed, starts, biomeAt, placeFeature);
            if (!stepped) m.structures->placeStart(start, *region, random, biomeAt, placeFeature);
            out.insert(out.end(), region->writes().begin(), region->writes().end());
        }
    }
    return true;
}

void WorldPipeline::lodHeights(int cx, int cz, std::array<std::int16_t, 256>& heights, std::array<std::int16_t, 256>* layerBottom,
                               std::array<std::int16_t, 256>* under) const {
    Impl& m = *impl_;
    const Starts near = m.startsReaching(cx, cz, {cx * 16 - 12, kMinY, cz * 16 - 12, cx * 16 + 27, kMaxY, cz * 16 + 27});  // (as terrainOf asks)
    tNear() = &near;
    tStructures() = m.structures.get();
    struct Unset {
        ~Unset() { tNear() = nullptr; }
    } unset;
    m.generator->surfaceHeights(cx, cz, heights, layerBottom, under, !near.empty());
}

void WorldPipeline::lodStructureBlocks(int cx, int cz, const std::array<std::int16_t, 256>& surface, const std::function<void(int, int, int, Block)>& block) const {
    Impl& m = *impl_;
    const Starts reaching = m.startsReaching(cx, cz, {cx * 16, kMinY, cz * 16, cx * 16 + 15, kMaxY - 1, cz * 16 + 15});
    if (reaching.empty()) return;
    DecorationRegion& region = workerRegion();
    std::array<const std::int16_t*, 9> heights{};
    heights[4] = surface.data();  // ponytail: the neighbours' ground is not known here (the bottom of the world); a piece reads only its own chunk's
    region.load(cx, cz, {}, heights, heights);
    region.setWorldSeed(m.seed);
    WorldgenRandom random;
    const std::int64_t decorationSeed = random.setDecorationSeed(m.seed, cx * 16, cz * 16);
    const auto biomeAt = [&m](int x, int y, int z) { return m.generator->biomeAt(x, y, z); };
    for (int step = 0; step < 11; ++step) m.structures->placeStep(step, region, random, decorationSeed, reaching, biomeAt);
    std::vector<std::uint32_t> seen;  // (x, z, y) packed: each block once, as it ended up
    for (const DecorationRegion::Write& w : region.writes())
        if (w.x >> 4 == cx && w.z >> 4 == cz) seen.push_back(static_cast<std::uint32_t>(w.x & 15) << 28 | static_cast<std::uint32_t>(w.z & 15) << 24 | static_cast<std::uint32_t>(w.y - kMinY));
    std::sort(seen.begin(), seen.end());
    seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
    for (const std::uint32_t key : seen) {
        const int x = cx * 16 + static_cast<int>(key >> 28), z = cz * 16 + static_cast<int>((key >> 24) & 15), y = static_cast<int>(key & 0xFFFFFF) + kMinY;
        if (const Block b = region.get(x, y, z); b != Block::Air) block(x, y, z, b);
    }
}

WorldPipeline::WorldPipeline() : impl_(std::make_unique<Impl>()) {}
std::shared_ptr<const CollisionShapes> WorldPipeline::collisionShapes() const { return impl_->shapes; }
WorldPipeline::~WorldPipeline() { impl_->dropSpills = true; }

std::shared_ptr<WorldPipeline> WorldPipeline::create(worldgen::OverworldGenerator& generator, const BlockRegistry& registry, const std::filesystem::path& dataDir,
                                                     const std::filesystem::path& cacheDir, std::int64_t seed, std::string& error, bool neighbours) {
    std::shared_ptr<WorldPipeline> p(new WorldPipeline());
    Impl& m = *p->impl_;
    m.generator = &generator;
    m.registry = &registry;
    m.seed = seed;
    m.neighbours = neighbours;
    m.shapes = installedCollisionShapes();  // (the session's table, when it is for this registry: a second copy is 0.4 MB)
    if (!m.shapes || m.shapes->stateCount() != registry.stateCount()) m.shapes = CollisionShapes::loadFromGameData(dataDir, cacheDir, registry, error);
    m.support = BlockSupport::loadFromGameData(dataDir, registry, error);
    if (!m.shapes || !m.support) return nullptr;
    m.tags = std::make_unique<BlockTags>(dataDir / "data" / "minecraft" / "tags" / "block", registry);
    m.loadSets = [&m, &generator, &registry, dataDir, seed](std::string& error) {
        const std::vector<worldgen::BiomeId> possible = generator.biomeSource().possibleBiomes();
        m.structures = StructureSystem::load(dataDir, generator.biomes(), registry, *m.tags, *m.shapes, seed, error, &possible);
        if (!m.structures) return false;
        m.structures->setSupport(*m.support);
        FeatureDimension dimension;  // ponytail: the build height from the generation one (the Overworld's -64..319, else the game's 0..255)
        dimension.genMinY = generator.router().settings().fullMinY;
        dimension.genHeight = generator.router().settings().fullHeight;
        dimension.seaLevel = generator.seaLevel();
        dimension.levelMinY = generator.router().settings().minY;
        dimension.levelHeight = dimension.levelMinY == -64 ? 384 : 256;
        m.features = FeatureSet::load(dataDir, generator.biomes(), possible, registry, *m.tags, *m.shapes, *m.support, error, m.structures.get(), dimension);
        if (m.features) for (const std::string& n : m.features->notRunnable()) falcon::log::line("a data pack's feature this build cannot make: %s\n", n.c_str());
        return m.features != nullptr;
    };
    if (!m.loadSets(error)) return nullptr;
    m.reach = m.structures->maxReach();
    m.carvers = std::make_shared<worldgen::Underground>(registry, seed, false);
    m.carvers->attach(generator, m.carvers);
    generator.setDensityAdjust([](float* density, int x, int z, int minY, int height) {
        if (tNear() == nullptr || tNear()->empty()) return worldgen::OverworldGenerator::Heights{};
        const auto [from, to] = tStructures()->beardify(density, x, z, minY, height, *tNear());
        return worldgen::OverworldGenerator::Heights{from, to};
    });
    // FALCON_LOW_MEM: what the caches forget goes to files in the cache folder (FALCON_GEN_SPILL=0: not), so they can be smaller
    // (FALCON_TERRAIN_CAP / FALCON_RUN_CAP: their sizes, for trying them out).
    const char* spillSetting = std::getenv("FALCON_GEN_SPILL");
    if (std::getenv("FALCON_LOW_MEM") != nullptr && !cacheDir.empty() && (spillSetting == nullptr || std::string(spillSetting) != "0")) {
        static std::atomic<int> made{0};  // (a file pair per pipeline: each dimension has one)
        const std::string n = std::to_string(made++);
        std::error_code ec;
        std::filesystem::create_directories(cacheDir, ec);
        if (m.terrainFile.open(cacheDir / ("gen" + n + "_terrain.bin"))) spillTo(m.terrain, m.terrainFile, writeTerrain, readTerrain);
        if (m.runFile.open(cacheDir / ("gen" + n + "_runs.bin"))) spillTo(m.runs, m.runFile, writeRun, readRun);
    }
    if (const char* cap = std::getenv("FALCON_TERRAIN_CAP")) m.terrain.setCap(static_cast<std::size_t>(std::atoi(cap)));
    if (const char* cap = std::getenv("FALCON_RUN_CAP")) m.runs.setCap(static_cast<std::size_t>(std::atoi(cap)));
    return p;
}

std::shared_ptr<const Chunk> WorldPipeline::terrain(int chunkX, int chunkZ) const { return impl_->terrainOf(chunkX, chunkZ)->chunk; }

std::shared_ptr<const ChunkLight> draftLight(const std::array<std::int16_t, 256>& surface) {
    const auto [low, high] = std::minmax_element(surface.begin(), surface.end());
    auto light = std::make_shared<ChunkLight>();
    for (int sy = 0; sy < kSectionCount; ++sy) {
        const int bottom = kMinY + sy * 16;
        const auto s = static_cast<std::size_t>(sy);
        if (bottom >= *high) {
            light->skyFill[s] = 15;
            continue;
        }
        if (bottom + 15 <= *low - 15) continue;  // (dark)
        auto cells = std::make_shared<NibbleArray>();
        for (int i = 0; i < kSectionVolume; ++i) cells->set(i, std::clamp(15 - (surface[static_cast<std::size_t>(i & 255)] - (bottom + (i >> 8))), 0, 15));
        light->sky[s] = std::move(cells);
    }
    return light;
}

std::shared_ptr<Chunk> WorldPipeline::draft(int chunkX, int chunkZ) const {
    const std::shared_ptr<const Terrain> t = impl_->terrain.peek({chunkX, chunkZ});
    if (!t) return nullptr;
    auto chunk = std::make_shared<Chunk>(*t->chunk);
    auto grid = std::make_shared<BiomeGrid>();
    std::copy(t->extras.biomes.ids.begin(), t->extras.biomes.ids.end(), grid->ids.begin());
    chunk->biomes = std::move(grid);
    chunk->light = draftLight(t->extras.heightmaps.worldSurface);
    return chunk;
}

std::shared_ptr<const Chunk> WorldPipeline::featuresAlone(int chunkX, int chunkZ) const {
    auto chunk = std::make_shared<Chunk>(*terrain(chunkX, chunkZ));
    const auto run = impl_->runOf(chunkX, chunkZ);
    for (std::uint32_t sy = 0; sy < static_cast<std::uint32_t>(kSectionCount); ++sy) {
        SectionBuilder builder;
        builder.load(chunk->sections[sy]);
        for (const Run::Write& w : run->writes) {
            if (w.x >> 4 == 1 && w.z >> 4 == 1 && w.y >> 4 == sy) builder.set(static_cast<int>(w.x & 15), static_cast<int>(w.y & 15), static_cast<int>(w.z & 15), run->blocks[w.block]);
        }
        chunk->sections[sy] = builder.build();
    }
    return chunk;
}

std::string WorldPipeline::spillReport() const {
    char text[160];
    std::snprintf(text, sizeof(text), "terrain %zu written, %zu read back; runs %zu written, %zu read back; %zu KB of all kept in memory", impl_->terrainFile.written(), impl_->terrainFile.read(),
                  impl_->runFile.written(), impl_->runFile.read(), SpillFile::held() / 1024);
    return text;
}

void RunMerge::seeing(int chunkX, int chunkZ) {
    for (int a = 0; a < 9; ++a)
        for (int b = 0; b < 9; ++b)
            if (runSees(chunkX + a % 3 - 1, chunkZ + a / 3 - 1, chunkX + b % 3 - 1, chunkZ + b / 3 - 1)) sees_[static_cast<std::size_t>(a + 1)] |= static_cast<std::uint16_t>(1u << (b + 1));
}

bool RunMerge::write(Block there, std::uint8_t& writer, Block block, std::uint8_t run, int x, int y, int z) {
    const auto packed = [](int px, int py, int pz) {
        return (static_cast<std::uint32_t>(px & 0xFFF) << 20) | (static_cast<std::uint32_t>(pz & 0xFFF) << 8) | static_cast<std::uint32_t>((py - kMinY) & 0xFF);
    };
    // (a run that saw the chunk's structures knew what it did there)
    if (run == kStructures && writer < 10 && (sees_[writer] >> 5 & 1) != 0) return false;
    if (run != kStructures && !registry_.isAir(block)) {
        const StateInfo& state = registry_.state(block);
        // (the upper half of a double plant whose lower half was just refused: else it floats over whatever took the lower cell)
        if (refused_ == packed(x, y - 1, z) && refusedBlock_ == static_cast<std::uint32_t>(state.block)) return false;
        if (writer != 0 && writer != run && !(writer < 10 && (sees_[run] >> writer & 1) != 0) && !registry_.isAir(there) && !state.has(kStateLiquid) && !state.has(kStateWater)) {
            // (TreeFeature.validTreePos: a tree's leaves go through air, plants and other leaves, never into a trunk)
            const auto leaves = [&](Block b) { return registry_.type(b).name.ends_with("_leaves"); };
            const auto low = [&](Block b) {
                const VoxelShape s = shapes_.shape(b);
                return s.empty() || s.bounds().maxY <= 0.0625;
            };
            if (leaves(block) && !leaves(there) && !low(there)) return false;
            const VoxelShape shape = shapes_.shape(block);
            if (shape.empty() || shape.bounds().maxY <= 0.0625) {  // (snow and carpets count: 1/16 high)
                refused_ = packed(x, y, z);
                refusedBlock_ = static_cast<std::uint32_t>(state.block);
                return false;
            }
        }
    }
    writer = run;
    return true;
}

// Magma is ticked once when its chunk is made (its hasPostProcess), which starts the bubble columns over the sea bed; here they are put in at once.
static void bubbleColumns(Chunk& chunk, const BlockRegistry& registry) {
    const auto magma = registry.find("magma_block"), water = registry.find("water"), column = registry.find("bubble_column");
    if (!magma || !water || !column) return;
    const Block drag = registry.with(*column, "drag", "true");
    std::array<bool, 256> rising{};  // the columns that go on into the next section
    bool any = false;
    for (int sy = 0; sy < kSectionCount; ++sy) {
        SectionPtr& section = chunk.sections[static_cast<std::size_t>(sy)];
        if (!section) {
            if (any) rising.fill(false), any = false;
            continue;
        }
        const bool has = section->isUniform() ? section->uniform == *magma : section->packing == Packing::Wide || std::find(section->palette.begin(), section->palette.end(), *magma) != section->palette.end();
        if (!has && !any) continue;
        SectionBuilder builder;
        builder.load(section);
        bool changed = false;
        any = false;
        for (int z = 0; z < 16; ++z) {
            for (int x = 0; x < 16; ++x) {
                bool& up = rising[static_cast<std::size_t>(z * 16 + x)];
                for (int y = 0; y < 16; ++y) {
                    const Block b = builder.get(x, y, z);
                    if (up && b == *water) builder.set(x, y, z, drag), changed = true;
                    else up = b == *magma;
                }
                any = any || up;
            }
        }
        if (changed) section = builder.build();
    }
}

// A template that goes on in the next chunk was placed there by that chunk's run, which this one's did not see: what joins across the border looks once
// more, now that both are there (in the game the later chunk's updateShapeAtEdge does it). From the top down: a wall is tall where the one above is.
template <typename Impl>
static void joinAcross(Chunk& chunk, int chunkX, int chunkZ, const Run& own, Impl& m) {
    if (own.joins.empty() || m.support == nullptr) return;
    std::array<std::shared_ptr<const Run>, 9> runs;
    std::array<std::shared_ptr<const Terrain>, 9> terrains;
    const auto placed = [&](int x, int y, int z) -> std::optional<Block> {  // (what the structures of the chunk that holds it put there)
        const int cx = x >> 4, cz = z >> 4;
        auto& run = runs[static_cast<std::size_t>((cx - chunkX + 1) + 3 * (cz - chunkZ + 1))];
        if (!run) run = m.runOf(cx, cz);
        const auto key = [](const Run::Write& w) { return (static_cast<std::uint32_t>(w.x) << 28) | (static_cast<std::uint32_t>(w.z) << 24) | static_cast<std::uint32_t>(w.y); };
        const std::uint32_t wanted = (static_cast<std::uint32_t>(x & 15) << 28) | (static_cast<std::uint32_t>(z & 15) << 24) | static_cast<std::uint32_t>(y - kMinY);
        const auto it = std::lower_bound(run->owned.begin(), run->owned.end(), wanted, [&](const Run::Write& w, std::uint32_t k) { return key(w) < k; });
        if (it == run->owned.end() || key(*it) != wanted) return std::nullopt;
        return run->blocks[it->block];
    };
    const BlockSupport::Reader read = [&](int x, int y, int z) {
        if (y < kMinY || y >= kMaxY) return Block::Air;
        if (x >> 4 == chunkX && z >> 4 == chunkZ) return chunk.at(x & 15, y, z & 15);
        if (const auto b = placed(x, y, z)) return *b;
        auto& t = terrains[static_cast<std::size_t>(((x >> 4) - chunkX + 1) + 3 * ((z >> 4) - chunkZ + 1))];
        if (!t) t = m.terrainOf(x >> 4, z >> 4);
        return t->chunk->at(x & 15, y, z & 15);
    };
    std::vector<Run::Write> joins = own.joins;
    std::sort(joins.begin(), joins.end(), [](const Run::Write& a, const Run::Write& b) { return a.y > b.y; });
    for (const Run::Write& w : joins) {
        const int x = chunkX * 16 + static_cast<int>(w.x), y = static_cast<int>(w.y) + kMinY, z = chunkZ * 16 + static_cast<int>(w.z);
        const bool across = (w.x == 0 && placed(x - 1, y, z)) || (w.x == 15 && placed(x + 1, y, z)) || (w.z == 0 && placed(x, y, z - 1)) || (w.z == 15 && placed(x, y, z + 1));
        const Block before = read(x, y, z);
        if (!across || !m.support->joins(before)) continue;
        const Block now = m.support->withConnections(before, x, y, z, read);
        if (now == before) continue;
        SectionPtr& section = chunk.sections[static_cast<std::size_t>((y - kMinY) >> 4)];
        SectionBuilder builder;
        builder.load(section);
        builder.set(x & 15, (y - kMinY) & 15, z & 15, now);
        section = builder.build();
    }
}

std::shared_ptr<Chunk> WorldPipeline::generate(int chunkX, int chunkZ, worldgen::ChunkExtras& extras) const {
    Impl& m = *impl_;
    for (int i = 0; i < 9; ++i) (void)m.runOf(chunkX + i % 3 - 1, chunkZ + i / 3 - 1, false);  // (first the runs nobody is making, then wait for the rest)
    const auto t = m.terrainOf(chunkX, chunkZ);
    // The writes of the 9 runs that reach it, by run (its turn, then z, then x), then by section.
    struct Edit {
        std::uint8_t xz, run;  // (x | z << 4; the run, 1..9, or RunMerge::kStructures)
        std::int16_t y;
        Block block;
    };
    FALCON_THREAD_LOCAL(edits, std::vector<Edit>);  // (kept for the next chunk: ~200 KB at once)
    edits.clear();
    std::vector<worldgen::ChunkExtras::Loot> loot;
    std::vector<worldgen::ChunkExtras::GatewayExit> gateways;
    for (int turn = 0; turn < (m.neighbours ? 4 : 1); ++turn) {
        for (int i = 0; i < 9; ++i) {
            const int dx = i % 3 - 1, dz = i / 3 - 1;
            if (m.neighbours && runTurn(chunkX + dx, chunkZ + dz) != turn) continue;
            const auto run = m.runOf(chunkX + dx, chunkZ + dz);
            for (const DecorationRegion::Loot& l : run->loot) {
                if (l.x >> 4 != chunkX || l.z >> 4 != chunkZ) continue;
                if (m.neighbours && l.entity == nullptr) std::erase_if(loot, [&](const auto& o) { return o.x == l.x && o.y == l.y && o.z == l.z && o.entity == nullptr; });
                loot.push_back({l.x, l.y, l.z, l.table, l.entity});
            }
            for (const DecorationRegion::Gateway& g : run->gateways) {
                if (g.x >> 4 == chunkX && g.z >> 4 == chunkZ) gateways.push_back({g.x, g.y, g.z, g.exit, g.exact});
            }
            for (const Run::Write& w : run->writes) {
                const int lx = static_cast<int>(w.x) - 16 * (1 - dx), lz = static_cast<int>(w.z) - 16 * (1 - dz);
                if (lx < 0 || lx >= 16 || lz < 0 || lz >= 16) continue;
                edits.push_back({static_cast<std::uint8_t>(lx | (lz << 4)), static_cast<std::uint8_t>((dz + 1) * 3 + dx + 2), static_cast<std::int16_t>(static_cast<int>(w.y) + kMinY), run->blocks[w.block]});
            }
        }
    }
    // (its own structures last; the run held here: in a range-for the pointer runOf() returns is gone before the loop, and with the
    // cache full or parked the run went with it, and its writes were read from freed memory: the game crashed back from the Nether)
    const auto own = m.runOf(chunkX, chunkZ);
    PhaseTimer assembleTimer{kPhAssemble};
    pipeProfileChunk();
    for (const Run::Write& w : own->owned) edits.push_back({static_cast<std::uint8_t>(w.x | (w.z << 4)), RunMerge::kStructures, static_cast<std::int16_t>(static_cast<int>(w.y) + kMinY), own->blocks[w.block]});
    const auto sectionOf = [](int y) { return (y - kMinY) >> 4; };
    std::stable_sort(edits.begin(), edits.end(), [&](const Edit& a, const Edit& b) { return sectionOf(a.y) < sectionOf(b.y); });
    auto chunk = std::make_shared<Chunk>(*t->chunk);
    RunMerge merge(*m.registry, *m.shapes);
    if (m.neighbours) merge.seeing(chunkX, chunkZ);
    FALCON_THREAD_LOCAL(writers, std::vector<std::uint8_t>);  // the run that wrote each cell of the section being built
    for (std::size_t i = 0; i < edits.size();) {
        const int sy = sectionOf(edits[i].y);
        SectionBuilder builder;
        builder.load(chunk->sections[static_cast<std::size_t>(sy)]);
        writers.assign(kSectionVolume, 0);
        for (; i < edits.size() && sectionOf(edits[i].y) == sy; ++i) {
            const Edit& e = edits[i];
            const int x = e.xz & 15, y = (e.y - kMinY) & 15, z = e.xz >> 4;
            if (merge.write(builder.get(x, y, z), writers[static_cast<std::size_t>(SectionData::index(x, y, z))], e.block, e.run, x, e.y, z)) builder.set(x, y, z, e.block);
        }
        chunk->sections[static_cast<std::size_t>(sy)] = builder.build();
    }
    joinAcross(*chunk, chunkX, chunkZ, *own, m);
    bubbleColumns(*chunk, *m.registry);
    extras = t->extras;
    extras.loot = std::move(loot);
    extras.gateways = std::move(gateways);
    return chunk;
}

}  // namespace falcon
