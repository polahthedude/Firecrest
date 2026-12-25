#include "falcon/world/block_outlines.hpp"
#include "falcon/util/replace_file.hpp"
#include "falcon/util/console.hpp"

#include "falcon/world/block_render.hpp"  // (Face)
#include "falcon/world/light.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>

namespace falcon {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr char kCacheMagic[4] = {'F', 'B', 'O', '1'};

struct Fingerprint {
    std::uint64_t size = 0;
    std::int64_t time = 0;
    std::uint32_t stateCount = 0;
    std::uint32_t blockCount = 0;
    bool operator==(const Fingerprint&) const = default;
};

std::optional<Fingerprint> fingerprintOf(const fs::path& dir, const BlockRegistry& registry) {
    Fingerprint f;
    std::error_code ec;
    const fs::path p = dir / "gameplay-facts.json";
    f.size = fs::file_size(p, ec);
    if (ec) return std::nullopt;
#ifndef FALCON_CONSOLE  // (sizes only there: Dolphin dates every file on its card anew each run; see RecipeBuilder::fingerprintOf)
    f.time = static_cast<std::int64_t>(fs::last_write_time(p, ec).time_since_epoch().count());
    if (ec) return std::nullopt;
#endif
    f.stateCount = static_cast<std::uint32_t>(registry.stateCount());
    f.blockCount = static_cast<std::uint32_t>(registry.blocks().size());
    return f;
}

// The cache is little-endian on every platform, so one a PC wrote reads on the Wii too.
template <typename T>
void swapBytes(T* v, std::size_t n) {
    if constexpr (std::endian::native == std::endian::big) {
        for (std::size_t i = 0; i < n; ++i) {
            auto* b = reinterpret_cast<unsigned char*>(v + i);
            std::reverse(b, b + sizeof(T));
        }
    }
}
template <typename T>
void writePod(std::ostream& out, T v) {
    swapBytes(&v, 1);
    out.write(reinterpret_cast<const char*>(&v), sizeof(T));
}
template <typename T>
bool readPod(std::istream& in, T& v) {
    in.read(reinterpret_cast<char*>(&v), sizeof(T));
    swapBytes(&v, 1);
    return static_cast<bool>(in);
}
template <typename T>
void writeArray(std::ostream& out, const T* v, std::size_t n) {  // (T: plain numbers)
    std::vector<T> copy(v, v + n);
    swapBytes(copy.data(), n);
    out.write(reinterpret_cast<const char*>(copy.data()), static_cast<std::streamsize>(n * sizeof(T)));
}
// The numbers of every edge. Written while the outlines load, before anything reads them.
std::vector<float>& outlineValues() {
    static std::vector<float> values;
    return values;
}
// ponytail: past 256 different numbers (the game has 35) the last one stands in for the rest.
std::uint8_t valueIndex(float v) {
    std::vector<float>& values = outlineValues();
    const auto at = static_cast<std::size_t>(std::find(values.begin(), values.end(), v) - values.begin());
    if (at == values.size() && at < 256) values.push_back(v);
    return static_cast<std::uint8_t>(std::min<std::size_t>(at, 255));
}
template <typename T>
bool readArray(std::istream& in, T* v, std::size_t n) {
    in.read(reinterpret_cast<char*>(v), static_cast<std::streamsize>(n * sizeof(T)));
    swapBytes(v, n);
    return static_cast<bool>(in);
}
bool readFingerprint(std::istream& in, Fingerprint& f) { return readPod(in, f.size) && readPod(in, f.time) && readPod(in, f.stateCount) && readPod(in, f.blockCount); }
void writeFingerprint(std::ostream& out, const Fingerprint& f) {
    writePod(out, f.size);
    writePod(out, f.time);
    writePod(out, f.stateCount);
    writePod(out, f.blockCount);
}
bool sameSource(Fingerprint stored, const Fingerprint& now) {
#ifdef FALCON_CONSOLE
    stored.time = now.time;  // (no times there: a PC's cache of the same file matches)
#endif
    return stored == now;
}

bool readEdges(std::istream& in, std::vector<std::array<std::uint8_t, 6>>& edges) {
    std::array<float, 6> v;
    for (auto& edge : edges) {
        if (!readArray(in, v.data(), 6)) return false;
        for (std::size_t i = 0; i < 6; ++i) edge[i] = valueIndex(v[i]);
    }
    return true;
}

// gameplay-facts.json: {"states":[{"id":0, ..., "outline":[[x0,y0,z0,x1,y1,z1], ...], "outline_edges":[[...], ...], ...}, ...]}.
// Nesting: 1 the root object, 2 the "states" array, 3 one state, 4 its "outline" array, 5 one box. Only the id and those two
// arrays are kept.
class OutlineHandler {
public:
    using number_integer_t = json::number_integer_t;
    using number_unsigned_t = json::number_unsigned_t;
    using number_float_t = json::number_float_t;
    using string_t = json::string_t;
    using binary_t = json::binary_t;

    OutlineHandler(std::vector<OutlineShape>& shapes, std::vector<std::uint16_t>& stateShape) : shapes_(shapes), stateShape_(stateShape) {
        shapes_.emplace_back();  // shape 0: nothing to aim at
        index_.emplace(keyOf(OutlineShape{}), 0);
    }

    bool null() { return true; }
    bool boolean(bool) { return true; }
    bool number_integer(number_integer_t v) { return value(static_cast<double>(v)); }
    bool number_unsigned(number_unsigned_t v) { return value(static_cast<double>(v)); }
    bool number_float(number_float_t v, const string_t&) { return value(v); }
    bool string(string_t&) { return true; }
    bool binary(binary_t&) { return true; }
    bool start_object(std::size_t) {
        if (++depth_ == 3) {
            cur_ = OutlineShape{};
            curId_ = -1;
        }
        return true;
    }
    bool end_object() {
        if (depth_ == 3) endState();
        --depth_;
        return true;
    }
    bool start_array(std::size_t) {
        if (++depth_ == 5) box_.clear();
        return true;
    }
    bool end_array() {
        if (depth_ == 5 && box_.size() == 6) {
            if (key3_ == "outline") {
                cur_.boxes.push_back({box_[0], box_[1], box_[2], box_[3], box_[4], box_[5]});
            } else if (key3_ == "outline_edges") {
                auto& edge = cur_.edges.emplace_back();
                for (std::size_t i = 0; i < 6; ++i) edge[i] = valueIndex(static_cast<float>(box_[i]));
            }
        }
        --depth_;
        return true;
    }
    bool key(string_t& v) {
        if (depth_ == 3) key3_ = v;
        return true;
    }
    bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception& e) {
        error = e.what();
        return false;
    }

    std::string error;
    std::size_t seen = 0;

private:
    static std::string keyOf(const OutlineShape& s) {
        std::string k(reinterpret_cast<const char*>(s.boxes.data()), s.boxes.size() * sizeof(Aabb));
        k.push_back('|');
        k.append(reinterpret_cast<const char*>(s.edges.data()), s.edges.size() * sizeof(s.edges[0]));
        return k;
    }
    void endState() {
        if (curId_ < 0 || static_cast<std::size_t>(curId_) >= stateShape_.size()) return;
        const std::string k = keyOf(cur_);
        auto it = index_.find(k);
        if (it == index_.end()) {
            if (shapes_.size() >= 65535) throw std::runtime_error("more than 65535 distinct outline shapes");
            it = index_.emplace(k, static_cast<std::uint16_t>(shapes_.size())).first;
            shapes_.push_back(std::move(cur_));
        }
        stateShape_[static_cast<std::size_t>(curId_)] = it->second;
        ++seen;
    }
    bool value(double v) {
        if (depth_ == 3 && key3_ == "id") curId_ = static_cast<int>(v);
        else if (depth_ == 5 && (key3_ == "outline" || key3_ == "outline_edges")) box_.push_back(v);
        return true;
    }

    std::vector<OutlineShape>& shapes_;
    std::vector<std::uint16_t>& stateShape_;
    std::unordered_map<std::string, std::uint16_t> index_;
    std::string key3_;
    int depth_ = 0;
    int curId_ = -1;
    OutlineShape cur_;
    std::vector<double> box_;
};

}  // namespace

// Lets the loader fill the private members.
class BlockOutlinesBuilder {
public:
    static std::vector<OutlineShape>& shapes(BlockOutlines& o) { return o.shapes_; }
    static std::vector<std::uint16_t>& stateShape(BlockOutlines& o) { return o.stateShape_; }
    static void markFromGameData(BlockOutlines& o) { o.fromGameData_ = true; }
};

std::vector<std::array<std::uint8_t, 6>> boxEdges(const std::vector<Aabb>& boxes) {
    std::vector<std::array<std::uint8_t, 6>> edges;
    for (const Aabb& b : boxes) {
        const std::uint8_t x[2] = {valueIndex(static_cast<float>(b.minX)), valueIndex(static_cast<float>(b.maxX))};
        const std::uint8_t y[2] = {valueIndex(static_cast<float>(b.minY)), valueIndex(static_cast<float>(b.maxY))};
        const std::uint8_t z[2] = {valueIndex(static_cast<float>(b.minZ)), valueIndex(static_cast<float>(b.maxZ))};
        for (int j = 0; j < 2; ++j) {
            for (int k = 0; k < 2; ++k) {
                edges.push_back({x[0], y[j], z[k], x[1], y[j], z[k]});  // along x
                edges.push_back({x[j], y[0], z[k], x[j], y[1], z[k]});  // along y
                edges.push_back({x[j], y[k], z[0], x[j], y[k], z[1]});  // along z
            }
        }
    }
    return edges;
}

float outlineValue(std::uint8_t index) { return outlineValues()[index]; }

const OutlineShape& BlockOutlines::shape(Block b) const {
    const std::size_t id = stateId(b);
    return shapes_[id < stateShape_.size() ? stateShape_[id] : 0];
}

std::size_t BlockOutlines::memoryBytes() const {
    std::size_t total = stateShape_.capacity() * sizeof(std::uint16_t) + shapes_.capacity() * sizeof(OutlineShape);
    for (const OutlineShape& s : shapes_) total += s.boxes.capacity() * sizeof(Aabb) + s.edges.capacity() * sizeof(s.edges[0]);
    return total;
}

std::shared_ptr<const BlockOutlines> BlockOutlines::makeFromBoxes(const BlockRegistry& registry, const std::vector<Override>& overrides) {
    auto o = std::make_shared<BlockOutlines>();
    auto& shapes = BlockOutlinesBuilder::shapes(*o);
    auto& stateShape = BlockOutlinesBuilder::stateShape(*o);
    shapes.emplace_back();  // 0: empty
    OutlineShape cube;
    cube.boxes.push_back({0, 0, 0, 1, 1, 1});
    cube.edges = boxEdges(cube.boxes);
    shapes.push_back(cube);  // 1: the full cube
    stateShape.assign(registry.stateCount(), 0);
    for (std::size_t i = 0; i < stateShape.size(); ++i) {
        const StateInfo& info = registry.state(static_cast<Block>(i));
        if (!info.has(kStateAir) && !info.has(kStateLiquid)) stateShape[i] = 1;
    }
    for (const Override& ov : overrides) {
        OutlineShape s;
        s.boxes = ov.boxes;
        s.edges = boxEdges(ov.boxes);
        shapes.push_back(std::move(s));
        stateShape[stateId(ov.block)] = static_cast<std::uint16_t>(shapes.size() - 1);
    }
    return o;
}

std::shared_ptr<const BlockOutlines> BlockOutlines::makeMinimal(const BlockRegistry& registry) { return makeFromBoxes(registry, {}); }

std::shared_ptr<const BlockOutlines> BlockOutlines::loadFromGameData(const fs::path& dir, const fs::path& cacheDir, const BlockRegistry& registry,
                                                                     std::string& error) {
    const auto fingerprint = fingerprintOf(dir, registry);
    if (!fingerprint) {
        error = "gameplay-facts.json is not in " + dir.string();
        return nullptr;
    }
    const fs::path cachePath = cacheDir / "outlines.cache";

    // 1. The cache, when it was made from this very file.
    {
        std::ifstream in(cachePath, std::ios::binary);
        char magic[4] = {};
        Fingerprint stored;
        std::uint32_t shapeCount = 0;
        if (in.read(magic, 4) && std::memcmp(magic, kCacheMagic, 4) == 0 && readFingerprint(in, stored) && sameSource(stored, *fingerprint) && readPod(in, shapeCount) &&
            shapeCount >= 1 && shapeCount < 65536) {
            auto o = std::make_shared<BlockOutlines>();
            auto& shapes = BlockOutlinesBuilder::shapes(*o);
            shapes.resize(shapeCount);
            bool ok = true;
            for (OutlineShape& s : shapes) {
                std::uint16_t boxCount = 0, edgeCount = 0;
                ok = ok && readPod(in, boxCount) && readPod(in, edgeCount);
                if (!ok) break;
                s.boxes.resize(boxCount);
                s.edges.resize(edgeCount);
                static_assert(sizeof(Aabb) == 6 * sizeof(double));
                ok = readArray(in, reinterpret_cast<double*>(s.boxes.data()), boxCount * 6u) && readEdges(in, s.edges);
                if (!ok) break;
            }
            if (ok) {
                auto& stateShape = BlockOutlinesBuilder::stateShape(*o);
                stateShape.resize(fingerprint->stateCount);
                ok = readArray(in, stateShape.data(), stateShape.size());
            }
            if (ok) {
                BlockOutlinesBuilder::markFromGameData(*o);
                return o;
            }
        }
    }

    // 2. Stream the 55 MB file once.
    auto o = std::make_shared<BlockOutlines>();
    try {
        auto& shapes = BlockOutlinesBuilder::shapes(*o);
        auto& stateShape = BlockOutlinesBuilder::stateShape(*o);
        stateShape.assign(registry.stateCount(), 0);
        std::ifstream in(dir / "gameplay-facts.json");
        OutlineHandler handler(shapes, stateShape);
        if (!json::sax_parse(in, &handler)) throw std::runtime_error("gameplay-facts.json: " + handler.error);
        if (handler.seen != stateShape.size()) {
            throw std::runtime_error("gameplay-facts.json has " + std::to_string(handler.seen) + " states, expected " + std::to_string(stateShape.size()));
        }
        BlockOutlinesBuilder::markFromGameData(*o);
    } catch (const std::exception& e) {
        error = std::string("reading the block outlines failed: ") + e.what();
        return nullptr;
    }

    // 3. Save the cache (failing to is not an error).
    {
        std::error_code ec;
        fs::create_directories(cacheDir, ec);
        const fs::path tmp = cachePath.string() + ".tmp";
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (out) {
            out.write(kCacheMagic, 4);
            writeFingerprint(out, *fingerprint);
            writePod(out, static_cast<std::uint32_t>(o->shapes_.size()));
            for (const OutlineShape& s : o->shapes_) {
                writePod(out, static_cast<std::uint16_t>(s.boxes.size()));
                writePod(out, static_cast<std::uint16_t>(s.edges.size()));
                writeArray(out, reinterpret_cast<const double*>(s.boxes.data()), s.boxes.size() * 6u);
                for (const auto& edge : s.edges) {
                    for (const std::uint8_t i : edge) writePod(out, outlineValue(i));
                }
            }
            writeArray(out, o->stateShape_.data(), o->stateShape_.size());
            out.close();
            if (out) {
                replaceFile(tmp, cachePath, ec);
                if (ec) fs::remove(tmp, ec);
            }
        }
    }
    return o;
}

// ---------------------------------------------------------------------------------------------------------------

namespace {
std::shared_ptr<const BlockOutlines> g_outlines;
const BlockRegistry* g_outlinesRegistry = nullptr;  // the registry a stand-in table was made for
bool g_outlinesInstalled = false;                   // a table somebody installed on purpose is kept as it is
}  // namespace

// The light engine's face shapes (world/light.hpp), from the outlines: a state's occlusion shape is its shape when it can occlude, and empty
// otherwise (BlockStateBase's cache). ponytail: the outline stands in for getOcclusionShape, which a handful of blocks override; read
// those from the game's data if a light difference ever points at one.
static std::shared_ptr<const LightShapes> makeLightShapes(const BlockRegistry& registry, const BlockOutlines& outlines) {
    auto shapes = std::make_shared<LightShapes>();
    shapes->faces.emplace_back();  // [0]: nothing covered
    std::map<std::array<LightShapes::FaceMask, 6>, std::uint16_t> known{{shapes->faces[0], 0}};
    shapes->stateShape.resize(registry.stateCount(), 0);
    constexpr double kEps = 1e-6;
    for (std::size_t id = 0; id < registry.stateCount(); ++id) {
        const Block b = static_cast<Block>(id);
        const StateInfo& info = registry.state(b);
        std::array<LightShapes::FaceMask, 6> faces{};
        // (LightEngine.isEmptyShape: only a state that can occlude AND uses its shape for light occlusion has faces; any other block's
        // faces count as empty, and an opaque cube stops light by its dampening anyway)
        if (info.has(kStateCanOcclude) && info.has(kStateShapeOcclusion)) {
            for (const Aabb& box : outlines.shape(b).boxes) {
                for (int face = 0; face < kFaceCount; ++face) {
                    // Does the box reach the face's plane, and what does it cover of it (axes u, v of the face)?
                    const int n = face < 2 ? 0 : (face < 4 ? 1 : 2);  // east/west: x, up/down: y, south/north: z
                    const bool positive = face == kEast || face == kUp || face == kSouth;
                    if (positive ? box.max(n) < 1.0 - kEps : box.min(n) > kEps) continue;
                    const int u = n == 0 ? 2 : 0, v = n == 1 ? 2 : 1;
                    const int u0 = std::max(0, static_cast<int>(std::floor(box.min(u) * 16.0 + kEps))), u1 = std::min(16, static_cast<int>(std::ceil(box.max(u) * 16.0 - kEps)));
                    const int v0 = std::max(0, static_cast<int>(std::floor(box.min(v) * 16.0 + kEps))), v1 = std::min(16, static_cast<int>(std::ceil(box.max(v) * 16.0 - kEps)));
                    for (int cv = v0; cv < v1; ++cv) {
                        for (int cu = u0; cu < u1; ++cu) {
                            const int bit = cv * 16 + cu;
                            faces[static_cast<std::size_t>(face)][static_cast<std::size_t>(bit >> 6)] |= std::uint64_t{1} << (bit & 63);
                        }
                    }
                }
            }
        }
        const auto [it, added] = known.try_emplace(faces, static_cast<std::uint16_t>(shapes->faces.size()));
        if (added) shapes->faces.push_back(faces);
        shapes->stateShape[id] = static_cast<std::uint16_t>(it->second | (info.has(kStateShapeOcclusion) ? LightShapes::kUsesShape : 0));
    }
    return shapes;
}

void installBlockOutlines(std::shared_ptr<const BlockOutlines> outlines) {
    g_outlinesInstalled = outlines != nullptr;
    g_outlines = std::move(outlines);
    g_outlinesRegistry = nullptr;
    installLightShapes(g_outlines ? makeLightShapes(blockRegistry(), *g_outlines) : nullptr);
}

bool hasBlockOutlinesFromGameData() { return g_outlines && g_outlines->isFromGameData(); }

const BlockOutlines& blockOutlines() {
    const BlockRegistry& registry = blockRegistry();
    const bool stale = g_outlines && !g_outlinesInstalled && (g_outlinesRegistry != &registry || g_outlines->stateCount() != registry.stateCount());
    if (!g_outlines || stale) {
        g_outlines = BlockOutlines::makeMinimal(registry);
        g_outlinesRegistry = &registry;
        g_outlinesInstalled = false;
    }
    return *g_outlines;
}

}  // namespace falcon
